#include "sfx_cache.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <cstdio>
#include <map>
#include <set>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <bcrypt.h>
#endif

namespace pr {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
struct Pe {
    const std::string& data;
    template<class T> T get(size_t at) const {
        if (at > data.size() || sizeof(T) > data.size() - at) throw std::runtime_error("DLL PE 数据越界");
        T value; std::memcpy(&value, data.data() + at, sizeof value); return value;
    }
    size_t section = 0; unsigned count = 0;
    size_t offset(uint32_t rva) const {
        for (unsigned i=0; i<count; ++i) {
            const auto s = section + i*40;
            const auto base = get<uint32_t>(s+12), size = get<uint32_t>(s+16), raw = get<uint32_t>(s+20);
            if (rva >= base && uint64_t(rva)-base < size) {
                const uint64_t at = uint64_t(raw) + rva - base;
                if (at >= data.size()) break;
                return size_t(at);
            }
        }
        throw std::runtime_error("DLL PE RVA 无效");
    }
    std::string name(uint32_t rva) const {
        const auto at=offset(rva), end=data.find('\0',at);
        if (end==std::string::npos || end-at>260 || end==at) throw std::runtime_error("DLL 依赖名称无效");
        const auto value=data.substr(at,end-at);
        if (value.find_first_of("/\\:")!=std::string::npos || lower(fs::u8path(value).extension().u8string())!=".dll")
            throw std::runtime_error("DLL 依赖路径无效: " + value);
        return lower(value);
    }
};
#ifdef _WIN32
// Use the OS SHA-256 implementation: large dependency sets must also hash quickly in debug builds.
std::string digest(const std::string& bytes) {
    struct Crypto {
        HMODULE module=LoadLibraryExW(L"bcrypt.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        decltype(&BCryptOpenAlgorithmProvider) open=nullptr;
        decltype(&BCryptCreateHash) create=nullptr;
        decltype(&BCryptHashData) data=nullptr;
        decltype(&BCryptFinishHash) finish=nullptr;
        decltype(&BCryptDestroyHash) destroy=nullptr;
        BCRYPT_ALG_HANDLE algorithm=nullptr;
        Crypto() {
            if(!module)throw std::runtime_error("无法加载系统 SHA-256 实现");
            open=reinterpret_cast<decltype(open)>(GetProcAddress(module,"BCryptOpenAlgorithmProvider"));
            create=reinterpret_cast<decltype(create)>(GetProcAddress(module,"BCryptCreateHash"));
            data=reinterpret_cast<decltype(data)>(GetProcAddress(module,"BCryptHashData"));
            finish=reinterpret_cast<decltype(finish)>(GetProcAddress(module,"BCryptFinishHash"));
            destroy=reinterpret_cast<decltype(destroy)>(GetProcAddress(module,"BCryptDestroyHash"));
            if(!open||!create||!data||!finish||!destroy||open(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)
                throw std::runtime_error("无法初始化系统 SHA-256 实现");
        }
    };
    static Crypto api;
    BCRYPT_HASH_HANDLE hash=nullptr;
    if(api.create(api.algorithm,&hash,nullptr,0,nullptr,0,0)<0)throw std::runtime_error("创建 SHA-256 失败");
    unsigned char value[32];
    const auto status=api.data(hash,reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),ULONG(bytes.size()),0);
    const auto finished=api.finish(hash,value,sizeof value,0);api.destroy(hash);
    if(status<0||finished<0)throw std::runtime_error("计算 SHA-256 失败");
    std::string result;
    for(auto v:value){result+="0123456789abcdef"[v>>4];result+="0123456789abcdef"[v&15];}
    return result;
}
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle() { if (h && h!=INVALID_HANDLE_VALUE) CloseHandle(h); }
    Handle()=default; Handle(const Handle&)=delete; Handle& operator=(const Handle&)=delete;
};
void fail(const std::string& action,const fs::path& path) {
    throw std::runtime_error(action+": "+path.u8string()+" (Windows "+std::to_string(GetLastError())+")");
}
std::wstring winPath(const fs::path& path) {
    auto value=fs::absolute(path).lexically_normal().wstring();
    if(value.rfind(L"\\\\?\\",0)==0)return value;
    return value.rfind(L"\\\\",0)==0 ? L"\\\\?\\UNC\\"+value.substr(2) : L"\\\\?\\"+value;
}
fs::path normalizedPath(const fs::path& path) {
    auto value=fs::weakly_canonical(fs::absolute(path)).wstring();
    CharLowerBuffW(value.data(),DWORD(value.size()));
    return fs::path(value);
}
bool within(const fs::path& child,const fs::path& parent) {
    const auto relative=normalizedPath(child).lexically_relative(normalizedPath(parent));
    return !relative.empty() && !relative.is_absolute() && *relative.begin()!=L"..";
}
void checkCancel(const std::function<bool()>& cancelled) {
    if (cancelled && cancelled()) throw std::runtime_error("特效缓存准备已取消");
}
Json stamp(const fs::path& p) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(winPath(p).c_str(),GetFileExInfoStandard,&a) || (a.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)) fail("无法检查特效依赖",p);
    return {{"path",p.u8string()},{"size",(uint64_t(a.nFileSizeHigh)<<32)|a.nFileSizeLow},
        {"time",(uint64_t(a.ftLastWriteTime.dwHighDateTime)<<32)|a.ftLastWriteTime.dwLowDateTime}};
}
std::string read(const fs::path& path,const std::function<bool()>& cancelled={}) {
    Handle file;
    file.h=CreateFileW(winPath(path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file.h==INVALID_HANDLE_VALUE)fail("无法读取特效依赖",path);
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(file.h,&size)||size.QuadPart<0||size.QuadPart>512ll*1024*1024)fail("特效依赖大小无效",path);
    std::string bytes(size_t(size.QuadPart),'\0');
    size_t offset=0;
    while(offset<bytes.size()) {
        checkCancel(cancelled); DWORD got=0;
        if(!ReadFile(file.h,bytes.data()+offset,DWORD(std::min<size_t>(1024*1024,bytes.size()-offset)),&got,nullptr)||!got)fail("读取特效依赖失败",path);
        offset+=got;
    }
    return bytes;
}
void write(const fs::path& path,const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out.write(bytes.data(),std::streamsize(bytes.size()));out.close();
    if(!out)throw std::runtime_error("写入特效缓存失败: "+path.u8string());
}
bool reparse(const fs::path& p) {
    const auto attributes=GetFileAttributesW(winPath(p).c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES && (attributes&FILE_ATTRIBUTE_REPARSE_POINT);
}
void safeRemove(const fs::path& path,const fs::path& parent) {
    // Never traverse a junction/symlink, even inside our owned cache.
    if(!fs::exists(path))return;
    if(normalizedPath(path.parent_path())!=normalizedPath(parent)||reparse(path)||!within(path,parent))
        throw std::runtime_error("拒绝清理非工具缓存目录: "+path.u8string());
    for(const auto& item:fs::recursive_directory_iterator(path))
        if(reparse(item.path()))throw std::runtime_error("缓存包含重解析点: "+item.path().u8string());
    fs::remove_all(fs::path(winPath(path)));
    if(GetFileAttributesW(winPath(path).c_str())!=INVALID_FILE_ATTRIBUTES)throw std::runtime_error("缓存清理未完成: "+path.u8string());
}
struct Lock {
    Handle handle; bool owned=false;
    Lock(const std::string& key,const std::function<bool()>& cancelled) {
        const auto name=fs::u8path("Local\\VkUiSfxCache-"+key).wstring();
        handle.h=CreateMutexW(nullptr,FALSE,name.c_str());
        if(!handle.h)fail("创建缓存互斥锁失败",name);
        const auto started=GetTickCount64();
        for(;;) {
            checkCancel(cancelled);
            const DWORD result=WaitForSingleObject(handle.h,100);
            if(result==WAIT_OBJECT_0||result==WAIT_ABANDONED){owned=true;break;}
            if(result!=WAIT_TIMEOUT||GetTickCount64()-started>120000)throw std::runtime_error("等待特效缓存准备超时");
        }
    }
    ~Lock(){if(owned)ReleaseMutex(handle.h);}
};
bool hashName(const fs::path& p) {
    const auto s=p.filename().u8string();
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==std::string::npos;
}
// Delete only inactive, complete versions carrying our manifest. Retain the two newest.
void cleanup(const fs::path& parent) {
    std::vector<fs::path> versions;
    for(const auto& entry:fs::directory_iterator(parent))
        if(entry.is_directory()&&!reparse(entry.path())&&hashName(entry.path())&&fs::is_regular_file(entry.path()/"manifest.json"))versions.push_back(entry.path());
    std::sort(versions.begin(),versions.end(),[](const auto& a,const auto& b){return fs::last_write_time(a/"manifest.json")>fs::last_write_time(b/"manifest.json");});
    for(size_t i=2;i<versions.size();++i) {
        const auto& p=versions[i];
        try {
            const auto manifest=Json::parse(read(p/"manifest.json"));
            if(manifest.value("owner","")!="vk_ui_editor.sfx.v1")continue;
            Handle exclusive;
            exclusive.h=CreateFileW(winPath(p/"lease").c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(exclusive.h==INVALID_HANDLE_VALUE)continue;
            // The preparation mutex prevents another worker acquiring a lease between close and delete.
            CloseHandle(exclusive.h);exclusive.h=INVALID_HANDLE_VALUE;
            safeRemove(p,parent);
        } catch(const std::exception& e) { std::fprintf(stderr,"[sfx cache cleanup] %s\n",e.what()); }
    }
}
#endif
} // namespace

std::vector<std::string> sfxDllImports(const std::string& bytes) {
    Pe p{bytes};
    if(p.get<uint16_t>(0)!=0x5a4d)throw std::runtime_error("DLL 缺少 MZ 标记");
    const size_t header=p.get<uint32_t>(0x3c);
    if(p.get<uint32_t>(header)!=0x4550 || p.get<uint16_t>(header+4)!=0x8664)throw std::runtime_error("特效依赖必须是 x64 PE DLL");
    const size_t optional=header+24, optionalSize=p.get<uint16_t>(header+20);
    if(optionalSize<112||p.get<uint16_t>(optional)!=0x20b)throw std::runtime_error("DLL PE64 可选头无效");
    p.count=p.get<uint16_t>(header+6);p.section=optional+optionalSize;
    if(!p.count||p.count>96)throw std::runtime_error("DLL PE 节数量无效");
    p.get<uint8_t>(p.section+p.count*40-1);
    const auto dirs=p.get<uint32_t>(optional+108);
    std::set<std::string> imports;
    for(unsigned index:{1u,13u}) {
        if(dirs<=index)continue;
        if(112+(index+1)*8>optionalSize)throw std::runtime_error("DLL PE 数据目录越界");
        const auto rva=p.get<uint32_t>(optional+112+index*8), size=p.get<uint32_t>(optional+116+index*8);
        if(!rva)continue;
        const size_t start=p.offset(rva), stride=index==1?20:32;
        if(size>bytes.size() || start>bytes.size()-size)throw std::runtime_error("DLL 导入表越界");
        bool ended=false;
        for(size_t n=0;n+stride<=size;n+=stride) {
            const auto at=start+n;
            bool zero=true;for(size_t k=0;k<stride;k+=4)zero &= p.get<uint32_t>(at+k)==0;
            if(zero){ended=true;break;}
            if(index==13 && !(p.get<uint32_t>(at)&1))throw std::runtime_error("不支持 DLL 延迟导入 VA 格式");
            imports.insert(p.name(p.get<uint32_t>(at+(index==1?12:4))));
        }
        if(!ended)throw std::runtime_error("DLL 导入表缺少结束标记");
    }
    return {imports.begin(),imports.end()};
}

struct SfxDllCache::Impl {
    fs::path bin;
    Json sources=Json::array();
#ifdef _WIN32
    Handle lease;
#endif
};
SfxDllCache::SfxDllCache():impl_(new Impl){}
SfxDllCache::~SfxDllCache()=default;
const fs::path& SfxDllCache::bin()const{return impl_->bin;}
const Json& SfxDllCache::sources()const{return impl_->sources;}
void SfxDllCache::pinUntilProcessExit() {
#ifdef _WIN32
    // Ownership moves to the OS process, which closes this handle along with the loaded engine modules.
    impl_->lease.h=INVALID_HANDLE_VALUE;
#endif
}

void SfxDllCache::prepare(const fs::path& client,const std::function<bool()>& cancelled,const fs::path& cacheRoot) {
#ifdef _WIN32
    if(!impl_->bin.empty())throw std::runtime_error("缓存租约不能重复初始化");
    const auto root=normalizedPath(client), sourceBin=root/"bin64";
    if(!fs::is_directory(sourceBin))throw std::runtime_error("客户端特效 DLL 目录不存在: "+sourceBin.u8string());
    fs::path cache=cacheRoot;
    if(cache.empty()) {
        wchar_t local[32768];const auto n=GetEnvironmentVariableW(L"LOCALAPPDATA",local,32768);
        if(!n||n>=32768)throw std::runtime_error("无法取得 LOCALAPPDATA 特效缓存目录");
        cache=fs::path(local)/"vk_ui_editor/cache/sfx";
    }
    cache=fs::absolute(cache).lexically_normal();
    if(within(cache,root))throw std::runtime_error("特效缓存不能位于客户端目录内");
    fs::create_directories(cache);
    const auto rootKey=digest(root.u8string());
    Lock lock(digest(normalizedPath(cache).u8string()+rootKey),cancelled);
    const auto parent=cache/rootKey;
    if(reparse(parent))throw std::runtime_error("特效缓存目录不能是重解析点");
    fs::create_directories(parent);
    const auto owner=parent/"owner.txt";
    const auto ownership="vk_ui_editor.sfx.v1\n"+root.u8string();
    if(fs::exists(owner)) {
        if(reparse(owner)||read(owner)!=ownership)throw std::runtime_error("特效缓存目录归属不匹配: "+parent.u8string());
    } else {
        // Also recognize versions made by the first cache build, before owner.txt was introduced.
        for(const auto& entry:fs::directory_iterator(parent)) {
            if(!entry.is_directory()||reparse(entry.path())||!hashName(entry.path()))
                throw std::runtime_error("特效缓存目录包含未知内容: "+entry.path().u8string());
            const auto manifest=Json::parse(read(entry.path()/"manifest.json"));
            if(manifest.value("owner","")!="vk_ui_editor.sfx.v1"||manifest.value("client","")!=root.u8string())
                throw std::runtime_error("特效缓存目录归属不匹配: "+entry.path().u8string());
        }
        write(owner,ownership);
    }
    std::map<std::string,fs::path> available;
    std::set<std::string> ambiguous;
    for(const auto& entry:fs::recursive_directory_iterator(sourceBin)) {
        checkCancel(cancelled);
        if(entry.is_regular_file()&&lower(entry.path().extension().u8string())==".dll") {
            const auto name=lower(entry.path().filename().u8string());
            // Prefer the bin64 root, exactly as the engine's existing search path does.
            if(entry.path().parent_path()==sourceBin){available[name]=entry.path();ambiguous.erase(name);}
            else if(!available.count(name))available[name]=entry.path();
            else if(available[name].parent_path()!=sourceBin)ambiguous.insert(name);
        }
    }
    std::vector<std::string> queue={"kg3denginedx11ex64.dll","kg3dengineadapterx64.dll"};
    // Dynamic client dependencies observed during native warmup / PSS playback.
    // These are optional across client builds, unlike PE imports and the two entry DLLs.
    for(const char* dynamic:{
        "amd_ags_x64.dll",
        "anselsdk64.dll",
        "apex_clothing_x64.dll",
        "apex_clothinggpu_x64.dll",
        "apexframework_x64.dll",
        "gfsdk_aftermath_lib.x64.dll",
        "jemallocx64.dll",
        "jx3resourceconvertx64.dll",
        "kg3d_animationtagx64.dll",
        "kg3d_anselcapturetoolx64.dll",
        "kg3d_apexclothingx64.dll",
        "kg3d_apexframeworkx64.dll",
        "kg3d_flexiblebodyx64.dll",
        "kg3d_iksystemx64.dll",
        "kg3d_materialsystemx64.dll",
        "kg3d_nvblastdestructionx64.dll",
        "kg3d_nvflexbodyx64.dll",
        "kg3d_shaderreflectionx64.dll",
        "kg3d_tressfxx64.dll",
        "kg3d_wwisex64.dll",
        "kg3dsceneresponsex64.dll",
        "kg_movieenginex64.dll",
        "kindexpackx64.dll",
        "msvcp140_1.dll",
        "nvblast_x64.dll",
        "nvblastextassetutils_x64.dll",
        "nvblastextauthoring_x64.dll",
        "nvblastextphysx_x64.dll",
        "nvblastextpxserialization_x64.dll",
        "nvblastextserialization_x64.dll",
        "nvblastextshaders_x64.dll",
        "nvblastextstress_x64.dll",
        "nvblastexttkserialization_x64.dll",
        "nvblastglobals_x64.dll",
        "nvblasttk_x64.dll",
        "nvflexextreleased3d_x64.dll",
        "nvflexreleased3d_x64.dll",
        "nvtoolsext64_1.dll",
        "opencl.dll",
        "physicsenginex64.dll",
        "physx3_x64.dll",
        "physx3characterkinematic_x64.dll",
        "physx3cooking_x64.dll",
        "scenemanagerx64.dll"})
        if(available.count(dynamic))queue.emplace_back(dynamic);
    std::map<std::string,Json> selected;
    std::map<std::string,std::string> contents;
    wchar_t systemBuffer[MAX_PATH];const auto systemLength=GetSystemDirectoryW(systemBuffer,MAX_PATH);
    if(!systemLength||systemLength>=MAX_PATH)throw std::runtime_error("无法取得系统 DLL 目录");
    const fs::path system(systemBuffer);
    while(!queue.empty()) {
        checkCancel(cancelled);const auto name=queue.back();queue.pop_back();
        if(selected.count(name))continue;
        const auto found=available.find(name);
        if(ambiguous.count(name))throw std::runtime_error("客户端特效依赖在多个子目录中重名: "+name);
        if(found==available.end()) {
            if(name.rfind("api-ms-",0)==0||name.rfind("ext-ms-",0)==0||fs::is_regular_file(system/fs::u8path(name)))continue;
            throw std::runtime_error("客户端缺少特效 DLL 依赖: "+name);
        }
        const auto before=stamp(found->second);
        const auto bytes=read(found->second,cancelled);
        if(before!=stamp(found->second))throw std::runtime_error("客户端引擎正在更新，请更新完成后重试: "+found->second.u8string());
        auto entry=before;
        entry["relative"]=found->second.lexically_relative(sourceBin).generic_u8string();
        entry["hash"]=digest(bytes);
        selected[name]=entry;contents[name]=bytes;
        try {for(const auto& dependency:sfxDllImports(bytes))queue.push_back(dependency);}
        catch(const std::exception& e){throw std::runtime_error(found->second.u8string()+": "+e.what());}
    }
    std::string identity="vk_ui_editor.sfx.v1\n";
    Json entries=Json::array();
    for(const auto& item:selected) {
        entries.push_back(item.second);
        identity+=item.second.at("relative").get<std::string>()+"\n"+item.second.at("hash").get<std::string>()+"\n";
    }
    const auto version=parent/digest(identity);
    auto unchanged=[&] {
        for(const auto& entry:entries) {
            const auto actual=stamp(fs::u8path(entry.at("path").get<std::string>()));
            if(actual.at("size")!=entry.at("size")||actual.at("time")!=entry.at("time"))
                throw std::runtime_error("客户端引擎正在更新，请更新完成后重试: "+entry.at("path").get<std::string>());
        }
    };
    unchanged();
    bool valid=false;
    if(fs::exists(version) && !reparse(version)) {
        try {
            const auto manifest=Json::parse(read(version/"manifest.json"));
            valid=manifest.at("owner")=="vk_ui_editor.sfx.v1" && manifest.at("version")==version.filename().u8string();
            for(const auto& e:entries) {
                checkCancel(cancelled);
                const auto p=version/"bin64"/fs::u8path(e.at("relative").get<std::string>());
                valid=valid&&within(p,version)&&!reparse(p)&&digest(read(p,cancelled))==e.at("hash").get<std::string>();
            }
        }catch(...){valid=false;}
        checkCancel(cancelled);
        if(!valid) {
            Handle exclusive;exclusive.h=CreateFileW(winPath(version/"lease").c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
            if(exclusive.h==INVALID_HANDLE_VALUE)throw std::runtime_error("特效缓存损坏且仍被使用，请关闭相关工具后重试: "+version.u8string());
            CloseHandle(exclusive.h);exclusive.h=INVALID_HANDLE_VALUE;
            safeRemove(version,parent);
        }
    }
    if(!valid) {
        const auto stage=parent/(".preparing-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        if(!fs::create_directory(stage))throw std::runtime_error("无法创建独立特效缓存暂存目录");
        try {
            for(const auto& item:selected) {
                checkCancel(cancelled);
                const auto target=stage/"bin64"/fs::u8path(item.second.at("relative").get<std::string>());
                write(target,contents.at(item.first));
                if(digest(read(target,cancelled))!=item.second.at("hash").get<std::string>())throw std::runtime_error("特效 DLL 副本校验失败: "+target.u8string());
            }
            unchanged();
            write(stage/"lease","");
            write(stage/"manifest.json",Json{{"owner","vk_ui_editor.sfx.v1"},{"client",root.u8string()},{"version",version.filename().u8string()},{"files",entries}}.dump(2));
            fs::rename(stage,version);
        }catch(...){safeRemove(stage,parent);throw;}
    }
    checkCancel(cancelled);unchanged();
    impl_->lease.h=CreateFileW(winPath(version/"lease").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(impl_->lease.h==INVALID_HANDLE_VALUE)fail("无法取得特效缓存租约",version);
    impl_->bin=version/"bin64";impl_->sources=entries;
    fs::last_write_time(version/"manifest.json",fs::file_time_type::clock::now());
    cleanup(parent);
#else
    throw std::runtime_error("特效 DLL 缓存仅支持 Windows");
#endif
}

Json SfxDllCache::auditModules(const fs::path& client)const {
    Json modules=Json::array();
#ifdef _WIN32
    Handle snapshot;snapshot.h=CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,GetCurrentProcessId());
    if(snapshot.h==INVALID_HANDLE_VALUE)fail("无法检查特效模块",client);
    MODULEENTRY32W entry{};entry.dwSize=sizeof entry;
    if(!Module32FirstW(snapshot.h,&entry))fail("无法枚举特效模块",client);
    do {
        const fs::path path(entry.szExePath);
        if(lower(path.extension().u8string())!=".dll")continue;
        if(within(path,client))throw std::runtime_error("特效 DLL 仍从客户端原目录加载，已停止工作进程: "+path.u8string());
        if(within(path,impl_->bin))modules.push_back(path.u8string());
    }while(Module32NextW(snapshot.h,&entry));
#endif
    return modules;
}
} // namespace pr
