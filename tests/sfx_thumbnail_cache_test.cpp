#include "gui_imgui/sfx_thumbnail_cache.h"
#include <iostream>
namespace pr { Image::Image(int w,int h,uint8_t r,uint8_t g,uint8_t b,uint8_t a):width(w),height(h),pixels(size_t(w)*h*4){for(size_t i=0;i<pixels.size();i+=4){pixels[i]=r;pixels[i+1]=g;pixels[i+2]=b;pixels[i+3]=a;}} }
static void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
static void ready(const std::shared_ptr<inspector::SfxThumbnailCache::Lookup>& r){auto end=GetTickCount64()+5000;while(!r->ready&&GetTickCount64()<end)Sleep(5);require(r->ready,"lookup timed out");}
static void saved(const std::shared_ptr<inspector::SfxThumbnailCache::Lookup>& r){auto end=GetTickCount64()+5000;while(!r->stored&&GetTickCount64()<end)Sleep(5);require(r->stored,"store timed out");}
static void pss(const std::filesystem::path& p){std::ofstream f(p,std::ios::binary);uint32_t values[]={0x00524150,1,16,0};f.write(reinterpret_cast<char*>(values),sizeof(values));}
int main(){try{
 namespace fs=std::filesystem;const auto base=fs::absolute("tests/out/sfx_thumbnail_cache")/std::to_string(GetCurrentProcessId());fs::create_directories(base/"client/data");fs::create_directories(base/"client/bin64");fs::create_directories(base/"cache");
 const auto root=(base/"client").u8string();pss(base/"client/data/test.pss");
 {std::ofstream f(base/"client/bin64/KG3DEngineDX11EX64.dll");f<<"engine";}{std::ofstream f(base/"client/bin64/KG3DEngineAdapterX64.dll");f<<"adapter";}
 pr::Image pixels(512,512,100,140,200,128),blank(512,512);
 {
  inspector::SfxThumbnailCache cache(base/"cache");auto first=cache.load(root,"data/test.pss");ready(first);require(!first->hit,"first load hit");
  require(!cache.store(first,blank),"blank frame cached");require(cache.store(first,pixels),"visible frame refused");saved(first);
  auto second=cache.load(root,"data/test.pss");ready(second);require(second->hit&&second->image.width==256&&second->image.pixels[0]==100,"cached pixels missing");
  auto stale=cache.load(root,"data/test.pss");ready(stale);{std::ofstream f(base/"client/data/texture.dds");f<<"changed";}
  const auto until=GetTickCount64()+2000;while(cache.valid(stale)&&GetTickCount64()<until)Sleep(10);require(!cache.valid(stale),"resource update did not invalidate cached picture");
  auto after=cache.load(root,"data/test.pss");ready(after);require(!after->hit,"same-session resource update reused stale thumbnail");require(cache.store(after,pixels),"updated thumbnail refused");saved(after);
 }
 {
  inspector::SfxThumbnailCache cache(base/"cache");auto history=cache.load(root,"data/test.pss");ready(history);require(history->hit,"historical preview missing after reopening cache");
  {std::ofstream f(base/"client/bin64/KG3DEngineDX11EX64.dll",std::ios::app);f<<"new";}
  auto changed=cache.load(root,"data/test.pss");ready(changed);require(!changed->hit,"updated engine accepted old thumbnail");
  {std::ofstream f(base/"client/data/test.pss",std::ios::app);f<<"new";}
  auto newSource=cache.load(root,"data/test.pss");ready(newSource);require(!newSource->hit,"updated PSS accepted old thumbnail");
  auto cancelled=cache.load(root,"data/test.pss");cancelled->cancelled=true;ready(cancelled);require(!cancelled->hit,"cancelled thumbnail published");
 }
 for(int i=0;i<68;++i)pss(base/"client/data"/("capacity-"+std::to_string(i)+".pss"));
 {
  inspector::SfxThumbnailCache cache(base/"cache");
  for(int i=0;i<68;++i){auto item=cache.load(root,"data/capacity-"+std::to_string(i)+".pss");ready(item);require(cache.store(item,pixels),"capacity store refused");saved(item);}
 }
 size_t count=0;uintmax_t bytes=0;fs::path newest;
 for(const auto& file:fs::directory_iterator(base/"cache"))if(file.path().extension()==".thumb"){
  ++count;bytes+=file.file_size();std::ifstream input(file.path());std::string line;std::getline(input,line);
  if(nlohmann::json::parse(line).at("key").get<std::string>().find("capacity-67.pss")!=std::string::npos)newest=file.path();
 }
 require(count<=64&&bytes<20*1024*1024,"thumbnail disk cache exceeded limit");require(!newest.empty(),"newest thumbnail was evicted");
 {std::ofstream broken(newest,std::ios::binary|std::ios::trunc);broken<<"invalid";}
 {inspector::SfxThumbnailCache cache(base/"cache");auto broken=cache.load(root,"data/capacity-67.pss");ready(broken);require(!broken->hit,"corrupt cache accepted");}
 std::cout<<"PASS async thumbnail pixels, blank exclusion, dependency notification, historical reuse, engine/PSS invalidation, cancellation, bounded disk cache, corruption fallback\n";
}catch(const std::exception&e){std::cerr<<"FAIL "<<e.what()<<"\n";return 1;}}
