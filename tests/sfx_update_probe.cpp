#include "sfx_preview.h"
#include "sfx_render.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>

namespace pr {
Image::Image(int w,int h,uint8_t r,uint8_t g,uint8_t b,uint8_t a):width(w),height(h),pixels(size_t(w)*h*4) {
    for(size_t i=0;i<pixels.size();i+=4){pixels[i]=r;pixels[i+1]=g;pixels[i+2]=b;pixels[i+3]=a;}
}
double estimateSfxDuration(const std::string&,const std::string&){return 3;}
std::vector<double> sfxReferenceBounds(const std::string&,const std::string&){return {};}
}
static void check(bool ok,const std::string& message){if(!ok)throw std::runtime_error(message);}
static pr::SfxFrameResult wait(pr::SfxPreview& service,int seconds=150) {
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(seconds);
    pr::SfxFrameResult result;
    while(std::chrono::steady_clock::now()<end){if(service.poll(result))return result;std::this_thread::sleep_for(std::chrono::milliseconds(10));}
    throw std::runtime_error("SFX result timed out");
}
int wmain(int argc,wchar_t** argv) {
    if(argc==3&&std::wstring(argv[1])==L"--sfx-worker")return pr::runSfxPreviewWorker(std::filesystem::path(argv[2]).u8string());
    try {
        namespace fs=std::filesystem;
        check(argc==2,"pass the generated update-test client directory");
        const auto root=fs::weakly_canonical(fs::path(argv[1]));
        const auto allowed=fs::weakly_canonical(fs::temp_directory_path()/"VkUiSfxUpdate");
        const auto relative=root.lexically_relative(allowed);
        check(!relative.empty()&&!relative.is_absolute()&&*relative.begin()!=L".."&&fs::is_regular_file(root/"update-test-only"),"refusing to modify a non-test client");
        pr::SfxPreview service;pr::SfxFrameRequest r;
        r.clientRoot=root.u8string();r.operation="warmup";r.pssPath="data/public/TagEditor/Default.pss";
        r.width=r.height=512;r.anchorX=r.anchorY=256;r.time=.9;r.workspace=1;r.node=1;
        service.request(r);auto first=wait(service);check(first.error.empty(),"warmup: "+first.error);
        std::cout<<"warmup complete\n"<<std::flush;
        const auto oldCache=first.timings.at("cacheBin").get<std::string>();
        check(!first.timings.at("cachedModules").empty(),"module audit empty");
        r.operation="render";service.request(r);auto frame=wait(service);check(frame.error.empty()&&!frame.image.empty(),"first render: "+frame.error);
        // Deliberately keep the worker alive and idle, so an updater would encounter any original locks.
        const auto dll=root/"bin64/KG3DEngineAdapterX64.dll",backup=root/"adapter-original.dll";
        fs::rename(dll,backup);fs::copy_file(backup,dll);
        {std::ofstream out(dll,std::ios::binary|std::ios::app);out.put('\0');}
        const auto changed=wait(service,6);
        check(changed.sourceChanged&&changed.workerStopped&&!service.engineReady(),"idle DLL replacement did not stop native worker");
        r.operation="warmup";service.retry(r);const auto restarted=wait(service);
        check(restarted.error.empty(),restarted.error);
        check(service.launches()==2&&restarted.timings.at("cacheBin").get<std::string>()!=oldCache,"replay did not use a new version");
        r.operation="render";service.request(r);frame=wait(service);check(frame.error.empty()&&!frame.image.empty(),frame.error);
        fs::remove(dll); // Missing intermediate updater state must also invalidate the worker.
        const auto missing=wait(service,6);check(missing.sourceChanged&&missing.workerStopped,"missing DLL did not invalidate native worker");
        service.stop();fs::rename(backup,dll);
        std::cout<<"PASS native source replacement, idle shutdown, explicit reload, new cache version, source deletion\n";
    }catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n";return 1;}
}
