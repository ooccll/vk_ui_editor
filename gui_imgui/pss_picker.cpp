#include "pss_picker.h"
#include "ui_widgets.h"
#include "sfx_thumbnail_cache.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <set>
#include <thread>

namespace inspector {
namespace {
namespace fs = std::filesystem;
double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::string slash(std::string value) { std::replace(value.begin(), value.end(), '\\', '/'); return value; }
std::string folded(std::string value) {
    value = slash(std::move(value));
    for (char& c : value) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    return value;
}
std::string storedPath(std::string value) { std::replace(value.begin(),value.end(),'/','\\'); return value; }
std::map<std::string,std::vector<std::string>>& recentEffects() {
    static std::map<std::string,std::vector<std::string>> recent; return recent;
}
bool within(const fs::path& path, const fs::path& root) {
    auto p = folded(path.generic_u8string()), r = folded(root.generic_u8string());
    return p.size() > r.size() && p.compare(0,r.size(),r) == 0 && p[r.size()] == '/';
}
struct Entry { std::string path, name, search; };
struct Directory { std::string name, path; std::map<std::string,Directory> children; };
struct Catalog {
    explicit Catalog(const std::string& base) : basePath(base),
        tree{base == "data/source/other" ? "特效目录" : "HD特效", ""} {}
    const std::string basePath;
    std::atomic<bool> ready{false}, cancelled{false};
    std::vector<Entry> files;
    Directory tree;
    std::string error;
    std::thread thread;
    ~Catalog() { cancelled = true; if(thread.joinable())thread.join(); }
    bool validFile(const std::string& root, const std::string& path) const {
        if (path.empty()) return false;
        std::error_code ec;
        const auto base = fs::weakly_canonical(fs::u8path(root)/fs::u8path(basePath),ec);
        if (ec) return false;
        const auto file = fs::weakly_canonical(fs::u8path(root)/fs::u8path(slash(path)),ec);
        return !ec && within(file,base) && folded(file.extension().u8string()) == ".pss" && fs::is_regular_file(file,ec) && !ec;
    }
};
struct Catalogs {
    std::map<std::string,std::shared_ptr<Catalog>> roots;
    // Keep cancelled scans alive until completed; refresh never waits for disk IO in the UI.
    std::vector<std::shared_ptr<Catalog>> retired;
    ~Catalogs() {
        for (auto& p: roots) p.second->cancelled=true;
        for (auto& p: retired) p->cancelled=true;
    }
};
std::shared_ptr<Catalog> catalogFor(const std::string& root, const std::string& basePath, bool refresh) {
    static Catalogs cache;
    cache.retired.erase(std::remove_if(cache.retired.begin(),cache.retired.end(),[](const auto& c){return c->ready.load();}),cache.retired.end());
    auto& c = cache.roots[folded(root + "/" + basePath)];
    if (c && !refresh) return c;
    if(c) {c->cancelled=true;cache.retired.push_back(c);}
    c=std::make_shared<Catalog>(basePath);
    Catalog* scan=c.get();
    scan->thread=std::thread([scan,root] {
        try {
            const auto& basePath = scan->basePath;
            const auto base=fs::u8path(root)/fs::u8path(basePath);
            std::error_code ec;
            if(!fs::is_directory(base,ec)) scan->error="特效目录不存在或无法读取："+base.u8string();
            else {
                const auto canonical=fs::weakly_canonical(base,ec);
                fs::recursive_directory_iterator it(base,ec),end;
                while(!ec && it!=end && !scan->cancelled) {
                    const auto path=it->path();
                    if(it->is_symlink(ec)) it.disable_recursion_pending();
                    if(!ec && it->is_regular_file(ec) && folded(path.extension().u8string())==".pss") {
                        std::error_code pathError;
                        auto resolved=fs::weakly_canonical(path,pathError);
                        if(!pathError && within(resolved,canonical)) {
                            const auto rel=path.lexically_relative(base).generic_u8string();
                            scan->files.push_back({basePath+"/"+rel,path.filename().u8string(),folded(basePath+"/"+rel)});
                            Directory* dir=&scan->tree;
                            std::string accumulated;
                            for(const auto& part:fs::u8path(rel).parent_path()) {
                                auto name=part.u8string(); if(!accumulated.empty())accumulated+='/'; accumulated+=name;
                                auto& child=dir->children[name];child.name=name;child.path=accumulated;dir=&child;
                            }
                        }
                    }
                    it.increment(ec);
                }
                if(ec)scan->error="部分目录无法读取："+ec.message();
                std::sort(scan->files.begin(),scan->files.end(),[](const auto& a,const auto& b){return a.search<b.search;});
            }
        } catch(const std::exception& e) {scan->error=e.what();}
        scan->ready=true;
    });
    return c;
}
}

struct PssPicker::Impl {
    bool open=false, popupRequested=false, closedPopup=false, choiceReady=false;
    bool preparePending=false, prepared=false, playing=false, inFlight=false, renderPending=false, imageChanged=false;
    bool catalogLocated=false, scrollSelection=false;
    bool cachedPreview=false, liveFrame=false, thumbnailQueued=false, thumbnailConsumed=false, preloadsQueued=false;
    std::shared_ptr<SfxThumbnailCache::Lookup> thumbnail;
    uint64_t target=0,generation=0,workspace=0;
    int node=-1;
    std::string root,current,pending,choice,filter,error,status;
    char search[256]{};
    std::string filteredKey;
    std::vector<size_t> filtered;
    std::shared_ptr<Catalog> catalog;
    std::shared_ptr<pr::SfxPreview> service;
    pr::Image image;
    ImTextureID texture=0;
    std::vector<double> bounds;
    double time=0,duration=1,scale=1,fitScale=1,prepareAt=0,lastTick=0;
    double centreX=0,centreY=0;

    void clearImage() {image=pr::Image();texture=0;imageChanged=true;cachedPreview=false;liveFrame=false;}
    void compositeImage() {
        // ImGui expects straight alpha. Native (and cached) pixels are premultiplied/additive.
        for(size_t i=0;i<image.pixels.size();i+=4) {
            const int alpha=image.pixels[i+3];const int background[3]={28,29,34};
            for(int c=0;c<3;++c)image.pixels[i+c]=uint8_t(std::min(255,int(image.pixels[i+c])+(background[c]*(255-alpha)+127)/255));
            image.pixels[i+3]=255;
        }
        imageChanged=true;
    }
    void preloadRecent() {
        if(!service)return;
        std::vector<pr::SfxFrameRequest> candidates;
        auto found=recentEffects().find(folded(root));
        if(found!=recentEffects().end())for(const auto& path:found->second) {
            if(folded(path)==folded(pending) || folded(path)==folded(current))continue;
            auto r=request("prepare");r.pssPath=path;r.time=0;
            r.scaleX=r.scaleY=1;r.anchorX=r.anchorY=256;
            candidates.push_back(std::move(r));if(candidates.size()==2)break;
        }
        service->preload(candidates);
    }
    void remember() {
        auto& roots=recentEffects();const auto key=folded(root);
        if(!roots.count(key) && roots.size()>=8)roots.erase(roots.begin());
        auto& recent=roots[key];
        recent.erase(std::remove_if(recent.begin(),recent.end(),[&](const auto& path){return folded(path)==folded(pending);}),recent.end());
        recent.insert(recent.begin(),pending);if(recent.size()>8)recent.resize(8);
        preloadRecent();
    }
    void cancel() {
        if(service)service->cancel(workspace,++generation,target);
        inFlight=false;preloadsQueued=false;
    }
    void select(const std::string& path) {
        if(folded(path)==folded(pending))return;
        if(thumbnail)thumbnail->cancelled=true;
        cancel();pending=path;error.clear();bounds.clear();time=0;duration=1;
        scale=fitScale=1;centreX=centreY=0;prepared=false;playing=false;renderPending=false;
        preparePending=!path.empty();prepareAt=seconds()+.15;status="等待准备";clearImage();
        thumbnailQueued=thumbnailConsumed=false;
        thumbnail=path.empty()?nullptr:sfxThumbnailCache().load(root,path);
    }
    void fit() {
        centreX=centreY=0;fitScale=1;
        if(bounds.size()==4) {
            centreX=(bounds[0]+bounds[2])*.5;centreY=(bounds[1]+bounds[3])*.5;
            fitScale=std::clamp(440.0/std::max(bounds[2]-bounds[0],bounds[3]-bounds[1]),.001,1000.0);
        }
        scale=fitScale;
    }
    pr::SfxFrameRequest request(const char* operation) {
        pr::SfxFrameRequest r;
        r.operation=operation;r.clientRoot=root;r.pssPath=pending;r.workspace=workspace;r.node=node;
        r.target=target;r.generation=generation;r.width=r.height=512;r.time=time;
        r.scaleX=r.scaleY=scale;r.anchorX=256-centreX*scale;r.anchorY=256-centreY*scale;
        return r;
    }
    void send(const char* operation,bool retry=false) {
        if(!service)return;
        auto r=request(operation);if(retry)service->retry(r);else service->request(r);
        inFlight=true;preloadsQueued=false;status=r.operation=="prepare"?"素材准备中…":"渲染中…";
    }
    void close() {if(!open)return;if(thumbnail)thumbnail->cancelled=true;cancel();if(service)service->preload({});open=false;closedPopup=true;playing=preparePending=renderPending=false;clearImage();}
    void confirm() {
        if(!catalog->validFile(root,pending)) {error="文件不存在或不在特效目录内，请刷新后重新选择";return;}
        choice=folded(current)==folded(pending)?current:storedPath(pending);choiceReady=true;close();
    }
};

PssPicker::PssPicker():impl_(new Impl){}
PssPicker::~PssPicker(){close();}
void PssPicker::open(const std::string& root,const std::string& current,uint64_t workspace,int node,std::shared_ptr<pr::SfxPreview> service,bool dxProject) {
    close();impl_=std::make_unique<Impl>();auto& p=*impl_;
    static std::atomic<uint64_t> next{0};p.target=++next;p.workspace=workspace;p.node=node;p.root=root;
    p.current=current;p.service=std::move(service);
    p.catalog=catalogFor(root, dxProject ? "data/source/other" : "data/source/other/HD特效", false);
    p.open=p.popupRequested=true;
    p.lastTick=seconds();
    // The current path is already known. Do not hide its cached/live preview behind
    // an unrelated recursive scan of tens of thousands of catalog entries.
    if(p.catalog->validFile(root,current))p.select(current);
    p.preloadRecent();
}
void PssPicker::close(){impl_->close();}
bool PssPicker::isOpen()const{return impl_->open;}
void PssPicker::tick() {
    auto& p=*impl_;if(!p.open)return;
    const double now=seconds();const double delta=std::min(.1,now-p.lastTick);p.lastTick=now;
    if(p.thumbnail && p.thumbnail->ready.load()) {
        if(p.cachedPreview && !sfxThumbnailCache().valid(p.thumbnail))p.clearImage();
        if(!p.thumbnailConsumed) {
            p.thumbnailConsumed=true;
            if(!p.liveFrame && p.error.empty() && p.thumbnail->hit && sfxThumbnailCache().valid(p.thumbnail)) {
                p.image=std::move(p.thumbnail->image);p.compositeImage();p.cachedPreview=true;
            }
        }
    }
    if(p.inFlight && p.service && p.error.empty()) p.status=p.service->statusText();
    if(p.catalog->ready && !p.catalogLocated) {
        p.catalogLocated=true;
        for(const auto& file:p.catalog->files) if(folded(file.path)==folded(p.current)) {
            p.filter=fs::u8path(file.path.substr(p.catalog->basePath.size()+1)).parent_path().generic_u8string();
            p.select(file.path);p.scrollSelection=true;break;
        }
    }
    if(p.catalog->ready && p.pending.empty() && !p.inFlight && !p.preloadsQueued) {
        p.preloadRecent();p.preloadsQueued=true;
    }
    if(p.preparePending && now>=p.prepareAt && !p.inFlight) {
        p.preparePending=false;
        if(!p.catalog->validFile(p.root,p.pending)) {p.error="文件不存在或不在特效目录内";return;}
        if(p.service && p.service->state()==pr::SfxPreviewState::failed) {p.error="特效引擎不可用，点击重试";return;}
        p.send("prepare");return;
    }
    if(p.prepared && p.error.empty()) {
        if(p.playing) {
            p.time+=delta;
            if(p.time>=p.duration){p.time=std::fmod(p.time,p.duration);p.cancel();}
            p.renderPending=true;
        }
        if(p.renderPending && !p.inFlight) {p.renderPending=false;p.send("render");}
        else if(!p.playing && !p.inFlight && !p.preloadsQueued) {p.preloadRecent();p.preloadsQueued=true;}
    }
}
bool PssPicker::receive(const pr::SfxFrameResult& result,const std::shared_ptr<pr::SfxPreview>& service) {
    auto& p=*impl_;
    if (p.open && service == p.service && (result.sourceChanged || result.workerStopped)) {
        ++p.generation; p.error = result.error; p.status = "预览已停止";
        p.playing = p.inFlight = p.preparePending = p.prepared = p.renderPending = false;
        p.clearImage(); return true;
    }
    if(!p.open || service!=p.service || result.request.target!=p.target || result.request.workspace!=p.workspace ||
        result.request.node!=p.node || result.request.generation!=p.generation || result.request.pssPath!=p.pending)return false;
    if(result.request.operation=="cancel")return true;
    p.inFlight=false;p.error=result.error;
    if(!p.error.empty()){p.playing=false;p.status="预览失败";return true;}
    p.duration=std::clamp(result.duration,.1,3600.0);
    if(result.request.operation=="prepare") {
        p.bounds=result.referenceBounds;p.fit();p.prepared=p.playing=p.renderPending=true;p.time=0;p.remember();
    } else {
        if(!p.thumbnailQueued && result.request.time>=.15 && std::abs(result.request.scaleX-p.fitScale)<1e-8 &&
            std::abs(result.request.scaleY-p.fitScale)<1e-8)
            p.thumbnailQueued=sfxThumbnailCache().store(p.thumbnail,result.image);
        p.image=result.image;
        p.compositeImage();p.cachedPreview=false;p.liveFrame=true;
    }
    p.status="就绪";return true;
}
bool PssPicker::takeChoice(std::string& path){auto& p=*impl_;if(!p.choiceReady)return false;p.choiceReady=false;path=p.choice;return true;}
bool PssPicker::takeImage(pr::Image& image){auto& p=*impl_;if(!p.imageChanged)return false;p.imageChanged=false;image=std::move(p.image);return true;}
void PssPicker::setTexture(ImTextureID texture){impl_->texture=texture;}
nlohmann::json PssPicker::state()const {
    const auto& p=*impl_;
    return {{"open",p.open},{"current",p.current},{"pending",p.pending},{"filter",p.filter},{"search",p.search},
        {"ready",p.catalog && p.catalog->ready.load()},{"count",p.catalog && p.catalog->ready?p.catalog->files.size():0},
        {"filtered",p.filtered.size()},{"target",p.target},{"generation",p.generation},{"playing",p.playing},
        {"prepared",p.prepared},{"hasFrame",p.texture!=0 && p.liveFrame},{"hasPreviewImage",p.texture!=0},
        {"time",p.time},{"scale",p.scale},{"error",p.error},{"status",p.status},
        {"cachedPreview",p.cachedPreview},{"liveFrame",p.liveFrame},
        {"thumbnailReady",p.thumbnail && p.thumbnail->ready.load()},
        {"thumbnailHit",p.thumbnail && p.thumbnail->ready.load() && p.thumbnail->hit},
        {"thumbnailStored",p.thumbnail && p.thumbnail->stored.load()},
        {"catalogError",p.catalog && p.catalog->ready?p.catalog->error:""},{"canConfirm",p.open && p.catalog->validFile(p.root,p.pending)}};
}

void PssPicker::draw(float uiScale,std::map<std::string,ImVec4>& controls) {
    auto& p=*impl_;const char* title="选择特效";
    auto record=[&](const std::string& key){const auto a=ImGui::GetItemRectMin(),b=ImGui::GetItemRectMax();controls["pss:"+key]={a.x,a.y,b.x,b.y};};
    if(p.popupRequested){ImGui::OpenPopup(title);p.popupRequested=false;}
    if(p.closedPopup) {
        if(ImGui::BeginPopupModal(title)){ImGui::CloseCurrentPopup();ImGui::EndPopup();}p.closedPopup=false;return;
    }
    if(!p.open)return;
    const auto avail=ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(std::min(1120*uiScale,avail.x-24),std::min(760*uiScale,avail.y-24)),ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(720*uiScale,avail.x-24),std::min(440*uiScale,avail.y-24)),avail);
    bool visible=true;
    if(!ImGui::BeginPopupModal(title,&visible,ImGuiWindowFlags_NoSavedSettings)) {if(!visible)p.close();return;}
    ImGui::SetNextItemWidth(std::max(100.f,ImGui::GetContentRegionAvail().x-100*uiScale));
    ImGui::InputTextWithHint("##pss-search","搜索特效名称或相对路径",p.search,sizeof(p.search));record("search");
    ImGui::SameLine();if(ImGui::Button("刷新")) {
        p.catalog=catalogFor(p.root,p.catalog->basePath,true);p.catalogLocated=true;p.filteredKey.clear();
        if(!p.pending.empty() && !p.catalog->validFile(p.root,p.pending)) {
            p.cancel();p.clearImage();p.playing=p.preparePending=false;p.error="待选文件已失效，请重新选择";
        }
    }record("refresh");
    const bool ready=p.catalog->ready.load();
    if(!ready)ImGui::TextDisabled("扫描特效目录中…");
    else {ImGui::TextDisabled("%zu 个特效",p.catalog->files.size());if(!p.catalog->error.empty())ImGui::TextWrapped("%s",p.catalog->error.c_str());}
    const float bodyHeight=std::max(140*uiScale,ImGui::GetContentRegionAvail().y-108*uiScale);
    if(ImGui::BeginTable("##pss-columns",3,ImGuiTableFlags_Resizable|ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("目录",ImGuiTableColumnFlags_WidthStretch,.22f);
        ImGui::TableSetupColumn("特效",ImGuiTableColumnFlags_WidthStretch,.32f);
        ImGui::TableSetupColumn("预览",ImGuiTableColumnFlags_WidthStretch,.46f);
        ImGui::TableNextRow();ImGui::TableSetColumnIndex(0);
    ImGui::BeginChild("##pss-dirs",ImVec2(0,bodyHeight));
        if(ready) {
            std::function<void(const Directory&)> tree=[&](const Directory& d){
                ImGuiTreeNodeFlags flags=ImGuiTreeNodeFlags_OpenOnArrow|ImGuiTreeNodeFlags_SpanAvailWidth;
                if(d.children.empty())flags|=ImGuiTreeNodeFlags_Leaf;
                if(p.filter==d.path)flags|=ImGuiTreeNodeFlags_Selected;
                if(d.path.empty() || p.filter==d.path || p.filter.rfind(d.path+"/",0)==0) ImGui::SetNextItemOpen(true,ImGuiCond_Once);
                const bool expanded=ImGui::TreeNodeEx((d.name+"###dir-"+d.path).c_str(),flags);record("dir:"+d.path);
                if(p.scrollSelection && p.filter==d.path)ImGui::SetScrollHereY(.5f);
                if(ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {p.filter=d.path;p.scrollSelection=false;}
                if(expanded){for(const auto& child:d.children)tree(child.second);ImGui::TreePop();}
            };tree(p.catalog->tree);
        }
        ImGui::EndChild();ImGui::TableSetColumnIndex(1);
        ImGui::BeginChild("##pss-files",ImVec2(0,bodyHeight));
        if(ready) {
            auto key=p.filter+"\n"+p.search;
            if(key!=p.filteredKey || p.filteredKey.empty()) {
                p.filteredKey=key;p.filtered.clear();const auto query=folded(p.search);
                for(size_t i=0;i<p.catalog->files.size();++i) {
                    const auto& file=p.catalog->files[i];const auto rel=file.path.substr(p.catalog->basePath.size()+1);
                    if(!p.filter.empty() && rel.rfind(p.filter+"/",0)!=0)continue;
                    if(query.empty() || file.search.find(query)!=std::string::npos)p.filtered.push_back(i);
                }
            }
            if(p.filtered.empty())ImGui::TextDisabled("没有匹配的特效");
            const float rowHeight=ImGui::GetTextLineHeightWithSpacing();
            if(p.scrollSelection) {
                for(size_t i=0;i<p.filtered.size();++i)if(folded(p.catalog->files[p.filtered[i]].path)==folded(p.pending)) {
                    ImGui::SetScrollY(float(i)*rowHeight);break;
                }
                p.scrollSelection=false;
            }
            ImGuiListClipper clipper;clipper.Begin(int(p.filtered.size()),rowHeight);
            while(clipper.Step())for(int i=clipper.DisplayStart;i<clipper.DisplayEnd;++i) {
                const auto& file=p.catalog->files[p.filtered[i]];
                ImGui::PushID(file.path.c_str());
                if(ImGui::Selectable(file.name.c_str(),folded(p.pending)==folded(file.path),ImGuiSelectableFlags_AllowDoubleClick|ImGuiSelectableFlags_NoAutoClosePopups)) {
                    p.select(file.path);if(ImGui::IsMouseDoubleClicked(0))p.confirm();
                }
                record("file:"+file.path);record("row:"+std::to_string(i));
                if(ImGui::IsItemHovered())ImGui::SetTooltip("%s",file.path.c_str());
                ImGui::PopID();
            }
        }
        ImGui::EndChild();ImGui::TableSetColumnIndex(2);
        ImGui::BeginChild("##pss-preview",ImVec2(0,bodyHeight),ImGuiChildFlags_None,ImGuiWindowFlags_NoScrollWithMouse);
        const bool previewReady = p.prepared && p.error.empty();
        ImGui::BeginDisabled(!previewReady);
        if(ImGui::Button("播放")){p.cancel();p.time=0;p.playing=p.renderPending=true;}record("play");
        ImGui::EndDisabled();
        if (previewReady) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            float t = float(p.time);
            const bool changed = ImGui::SliderFloat("##pss-time", &t, 0, float(p.duration), "t=%.2fs");
            if (changed || ImGui::IsItemActivated()) {
                p.cancel();p.time=t;p.playing=false;p.renderPending=t>0;
                if(t==0)p.clearImage();
            }
            record("time");
        } else if (p.error.empty() && !p.pending.empty() && (p.preparePending || p.inFlight)) {
            ImGui::SameLine();
            ImGui::TextDisabled("资源加载中……");
            record("loading");
        }
        ImGui::BeginDisabled(!previewReady);
        if(ImGui::Button("适配")){p.fit();p.cancel();p.renderPending=p.prepared;}record("fit");
        ImGui::EndDisabled();
        ImGui::SameLine();ImGui::TextDisabled("%.0f%%",p.scale*100);
        if(!p.error.empty()) {
            ImGui::TextWrapped("%s",p.error.c_str());
            if(ImGui::Button("重试")){p.error.clear();p.prepared=false;p.time=0;p.send("prepare",true);}record("retry");
        }
        const auto area=ImGui::GetContentRegionAvail();const float side=std::max(1.f,std::min(area.x,area.y));
        const auto pos=ImGui::GetCursorScreenPos();const ImVec2 top(pos.x+(area.x-side)*.5f,pos.y+(area.y-side)*.5f);
        ImGui::SetCursorScreenPos(top);ImGui::InvisibleButton("##pss-image",ImVec2(side,side));record("image");
        auto dl=ImGui::GetWindowDrawList();dl->AddRectFilled(top,ImVec2(top.x+side,top.y+side),IM_COL32(28,29,34,255));
        if(p.texture)dl->AddImage(p.texture,top,ImVec2(top.x+side,top.y+side));
        if(ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel!=0 && previewReady) {
            p.scale=std::clamp(p.scale*std::pow(1.2,ImGui::GetIO().MouseWheel),.001,1000.0);
            p.cancel();p.renderPending=true;
        }
        ImGui::EndChild();ImGui::EndTable();
    }
    ImGui::Separator();
    ImGui::TextWrapped("当前：%s",p.current.empty()?"（空）":p.current.c_str());
    ImGui::TextWrapped("待选：%s",p.pending.empty()?"（未选择）":storedPath(p.pending).c_str());
    const ui::DialogButton buttons[] = {
        {"确定", "confirm", ui::kPrimaryButton, p.catalog->validFile(p.root,p.pending)},
        {"取消", "cancel"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { record(key); }, buttons, {0, ui::DialogEnterPolicy::RespectInput, 1});
    if (clicked == 0) p.confirm();
    if (clicked == 1 || !visible) p.close();
    if(!p.open){ImGui::CloseCurrentPopup();p.closedPopup=false;}
    ImGui::EndPopup();
}
}
