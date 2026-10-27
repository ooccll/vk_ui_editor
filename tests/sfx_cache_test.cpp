#include "sfx_cache.h"
#define NOMINMAX
#include <windows.h>
#include <atomic>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>

namespace fs=std::filesystem;
static int checks=0;
static void check(bool ok,const char* message){++checks;if(!ok)throw std::runtime_error(message);}
static void write(const fs::path& p,const std::string& bytes){fs::create_directories(p.parent_path());std::ofstream f(p,std::ios::binary);f<<bytes;}
// Minimal x64 PE containing both import kinds. It is parsed, never executed.
static std::string pe(std::string normal="",std::string delayed="",char version=0) {
    std::string s(2048,'\0');
    auto u16=[&](size_t at,uint16_t v){std::memcpy(s.data()+at,&v,2);};
    auto u32=[&](size_t at,uint32_t v){std::memcpy(s.data()+at,&v,4);};
    u16(0,0x5a4d);u32(0x3c,0x80);u32(0x80,0x4550);u16(0x84,0x8664);u16(0x86,1);u16(0x94,240);
    u16(0x98,0x20b);u32(0x98+108,16);
    u32(0x188+8,1536);u32(0x188+12,0x1000);u32(0x188+16,1536);u32(0x188+20,512);
    if(!normal.empty()){u32(0x98+120,0x1000);u32(0x98+124,40);u32(512+12,0x1200);s.replace(1024,normal.size(),normal);}
    if(!delayed.empty()){u32(0x98+216,0x1080);u32(0x98+220,64);u32(640,1);u32(644,0x1280);s.replace(1152,delayed.size(),delayed);}
    s.back()=version;return s;
}
static void fixture(const fs::path& root) {
    write(root/"bin64/KG3DEngineDX11EX64.dll",pe("ordinary.dll","delay.dll"));
    write(root/"bin64/KG3DEngineAdapterX64.dll",pe());
    write(root/"bin64/ordinary.dll",pe("recursive.dll"));
    write(root/"bin64/recursive.dll",pe());write(root/"bin64/delay.dll",pe());
    write(root/"bin64/PhysicsEngineX64.dll",pe("dynamic-child.dll"));
    write(root/"bin64/dynamic-child.dll",pe());
    write(root/"bin64/unrelated.dll",pe());
}
template<class F> static std::string failure(F&& fn) {
    try{fn();}catch(const std::exception& e){return e.what();}
    throw std::runtime_error("expected failure");
}
int wmain(int argc,wchar_t** argv) {
    try {
        if(argc>1) {
            pr::SfxDllCache cache;cache.prepare(fs::path(argv[1]));
            std::cout<<nlohmann::json{{"cache",cache.bin().u8string()},{"sources",cache.sources()}}.dump(2)<<"\n";return 0;
        }
        const auto base=fs::absolute("tests/out/sfx_cache")/std::to_string(GetCurrentProcessId());
        const auto client=base/fs::u8path("中文客户端"),cacheRoot=base/"cache";
        fixture(client);
        check(pr::sfxDllImports(pe("a.dll","b.dll"))==std::vector<std::string>({"a.dll","b.dll"}),"ordinary/delay imports");
        check(!failure([&]{pr::sfxDllImports("invalid");}).empty(),"reject invalid PE");
        auto malformed=pe("x.dll");malformed.resize(600);
        check(!failure([&]{pr::sfxDllImports(malformed);}).empty(),"reject truncated imports");
        auto active=std::make_unique<pr::SfxDllCache>();active->prepare(client,{},cacheRoot);
        const auto old=active->bin();
        check(active->sources().size()==7,"recursive, delay and dynamic dependencies");
        check(!fs::exists(old/"unrelated.dll"),"unrelated DLL copied");
        check(fs::exists(old/"dynamic-child.dll"),"dynamic transitive dependency missing");
        check(fs::exists(old.parent_path()/"manifest.json"),"manifest missing");
        write(old/"delay.dll","corrupt active version");
        check(failure([&]{pr::SfxDllCache x;x.prepare(client,{},cacheRoot);}).find("仍被使用")!=std::string::npos,
              "active corrupt cache was overwritten");
        write(old/"delay.dll",pe());
        std::atomic<int> good{0};std::thread a([&]{pr::SfxDllCache x;x.prepare(client,{},cacheRoot);if(x.bin()==old)++good;});
        std::thread b([&]{pr::SfxDllCache x;x.prepare(client,{},cacheRoot);if(x.bin()==old)++good;});a.join();b.join();
        check(good==2,"concurrent cache reuse");
        fixture(base/"other-client");pr::SfxDllCache other;other.prepare(base/"other-client",{},cacheRoot);
        check(other.bin()!=old,"client identity isolation");
        // Sources are not held open, even when the version has an active lease.
        fs::rename(client/"bin64/delay.dll",client/"bin64/replaced.dll");
        write(client/"bin64/delay.dll",pe("","",1));fs::remove(client/"bin64/replaced.dll");
        for(int version=2;version<6;++version) {
            write(client/"bin64/delay.dll",pe("","",char(version)));
            pr::SfxDllCache current;current.prepare(client,{},cacheRoot);
            check(current.bin()!=old,"updated DLL reused old cache");
            check(fs::exists(old),"active version removed");
        }
        active.reset();
        {pr::SfxDllCache current;current.prepare(client,{},cacheRoot);}
        check(!fs::exists(old),"unleased old version was not collected");
        fs::path currentBin;
        {pr::SfxDllCache current;current.prepare(client,{},cacheRoot);currentBin=current.bin();}
        write(currentBin/"delay.dll","corrupt");
        {pr::SfxDllCache current;current.prepare(client,{},cacheRoot);check(fs::file_size(current.bin()/"delay.dll")==2048,"corrupt cache not rebuilt");}
        write(client/"bin64/delay.dll",pe("","",41));
        bool changed=false;
        const auto msg=failure([&]{pr::SfxDllCache x;x.prepare(client,[&]{
            if(!changed)for(const auto& entry:fs::directory_iterator(currentBin.parent_path().parent_path()))
                if(entry.path().filename().u8string().rfind(".preparing-",0)==0) {
                    write(client/"bin64/delay.dll",pe("","",42));changed=true;break;
                }
            return false;
        },cacheRoot);});
        check(changed && msg.find("更新")!=std::string::npos,"source changed during preparation was accepted");
        for(const auto& entry:fs::directory_iterator(currentBin.parent_path().parent_path()))
            check(entry.path().filename().u8string().rfind(".preparing-",0)!=0,"failed staging directory leaked");
        fs::remove(client/"bin64/recursive.dll");
        check(failure([&]{pr::SfxDllCache x;x.prepare(client,{},cacheRoot);}).find("recursive.dll")!=std::string::npos,"missing dependency silently fell back");
        check(!failure([&]{pr::SfxDllCache x;x.prepare(client,[]{return true;},cacheRoot);}).empty(),"cancel ignored");
        std::cout<<"PASS SFX cache: "<<checks<<" checks\n";
    }catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n";return 1;}
}
