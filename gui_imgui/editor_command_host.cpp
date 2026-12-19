#include "app_version.h"
#include "editor_context.h"
#include "editor_command_host.h"
#include "editor_capabilities.h"
#include "editor_ai_controller.h"
#include "editor_edit_actions.h"
#include "editor_workspace.h"
#include "editor_workspace_load.h"
#include "editor_directory_refresh.h"
#include "editor_selection.h"
#include "editor_tree_panel.h"
#include "editor_reference.h"
#include "editor_preview.h"
#include "editor_playback.h"
#include "editor_search.h"
#include "editor_index_jobs.h"
#include "editor_export.h"
#include "editor_layout.h"
#include "editor_theme.h"
#include "editor_persistence.h"
#include "editor_measurement.h"
#include "node_query.h"
#include "node_visual_facts.h"
#include "state_snapshot.h"
#include "editor_platform.h"
#include "atlas_jobs.h"
#include "atlas_tools.h"
#include "font_preview.h"
#include "glyph_raster.h"
#include <regex>

namespace editor {
namespace {
ordered_json fail(const std::string& code,const std::string& message) { return {{"ok",false},{"error",{{"code",code},{"message",message}}}}; }
struct HostError:std::runtime_error { std::string code;HostError(std::string c,std::string m):std::runtime_error(m),code(std::move(c)){} };
void requireHost(bool ok,const std::string& message,const std::string& code="operation_failed") {if(!ok)throw HostError(code,message);}
struct HostJob {
    std::string id,turn,kind; uint64_t workspace=0;
    std::atomic<bool> done{false},cancel{false}; bool cancellable=false,notified=false;
    std::mutex mutex; ordered_json result; std::string stage;int current=0,total=0;
};
struct PathGrant {fs::path path;bool recursive=false;};
std::string pathKey(const fs::path& path) {return workspacePathKey(path.u8string());}
bool within(const fs::path& root,const fs::path& child) {
    const auto a=pathKey(root),b=pathKey(child);
    return a==b || (b.size()>a.size()&&b.compare(0,a.size(),a)==0&&(b[a.size()]=='/'||b[a.size()]=='\\'));
}
fs::path canonicalPath(const fs::path& path) {
    std::error_code error;auto result=fs::weakly_canonical(fs::absolute(path),error);
    requireHost(!error,"无法解析路径："+path.u8string(),"invalid_path");return result.lexically_normal();
}
}
struct CommandHostState {
    struct QueryFacts {
        prefab_ai::query::Cache index;
        uint64_t frame=UINT64_MAX, generation=UINT64_MAX, resourceRevision=0;
        std::string resourceContext;
        std::map<int,ordered_json> geometry;
        std::map<std::string,ordered_json> resources;
    };
    std::map<uint64_t,QueryFacts> queries;
    std::string turn,prompt;std::vector<PathGrant> grants;
    std::map<std::string,std::shared_ptr<HostJob>> jobs;uint64_t nextJob=1;
    ordered_json pending;std::set<std::string> confirmed;
    bool closeRequested=false;
};
namespace {
std::string fingerprint(const ordered_json& args) {auto out=args;out.erase("requestId");return out.dump();}
void grantPath(CommandHostState& state,const std::string& raw,bool recursive) {if(!raw.empty())state.grants.push_back({canonicalPath(u8path(raw)),recursive});}
void readUserPaths(CommandHostState& state,const std::string& prompt) {
    // Only host-observed user text grants paths; command arguments never do.
    static const std::regex paths(R"PATH(([A-Za-z]:[\\/]|\\\\)[^\r\n\"'`<>|]+)PATH");
    for(auto it=std::sregex_iterator(prompt.begin(),prompt.end(),paths);it!=std::sregex_iterator();++it) {
        auto raw=it->str();while(!raw.empty()&&(raw.back()==' '||raw.back()=='\''||raw.back()==';'))raw.pop_back();
        try {std::error_code ec;grantPath(state,raw,fs::is_directory(u8path(raw),ec)||(!raw.empty()&&(raw.back()=='/'||raw.back()=='\\')));}catch(...){}
    }
}
bool requested(const CommandHostState& state,std::initializer_list<const char*> words) {
    auto text=state.prompt;for(auto& c:text)c=char(std::tolower((unsigned char)c));
    for(const auto word:words)for(const auto prefix:{"不","不要","不允许","禁止","无需","不用","不需要","do not ","don't "})if(text.find(std::string(prefix)+word)!=std::string::npos)return false;
    for(const auto word:words)if(text.find(word)!=std::string::npos)return true;return false;
}
WorkspaceState& hostView(Application& app,const ordered_json& args) {
    if(args.contains("workspaceId")) {auto* view=workspaceById(app,args.at("workspaceId").get<uint64_t>());requireHost(view,"分页不存在","unknown_workspace");
        if(args.contains("documentId"))requireHost(view->editDocument&&view->editDocument->identity()==args.at("documentId"),"分页与目标文档不匹配","wrong_document");return *view;}
    if(args.contains("documentId"))for(const auto& view:app.session.workspaces)if(view->editDocument&&view->editDocument->identity()==args["documentId"])return *view;
    if(args.contains("documentId"))throw HostError("document_closed","目标文档已经关闭");
    auto* view=workspaceById(app,app.ai.targetWorkspace);if(!view)view=workspaceById(app,app.session.activeId);
    requireHost(view,"没有可用工作区","unknown_workspace");return *view;
}
int objectId(WorkspaceState& view,const ordered_json& ref,bool temporary=false) {
    const int id=ref.at("id").get<int>();const auto token=ref.at("token").get<uint64_t>();
    requireHost(token && (temporary?nodeSelectionToken(view,id):view.editDocument->objectToken(id))==token,"对象令牌过期，请重新读取节点树","stale_object");
    requireHost((temporary&&isTempReference(view,id))||view.editDocument->validObject(id),"对象已删除","invalid_reference");return id;
}
std::vector<int> nodeIds(WorkspaceState& view,const ordered_json& refs,bool temporary=false) {
    std::vector<int> ids;for(const auto& ref:refs){const int id=objectId(view,ref,temporary);requireHost(id<0||isNode(view.editDocument->doc.arr[id]),"引用不是节点","invalid_reference");ids.push_back(id);}return ids;
}
ordered_json rootRefs(WorkspaceState& view,const std::vector<int>& roots) {
    auto out=ordered_json::array();for(int id:roots)out.push_back({{"id",id},{"token",view.editDocument->objectToken(id)}});return out;
}
void guardPath(Application& app,const std::string& raw) {
    requireHost(!raw.empty()&&commandPathAllowed(app,raw),"路径未在本轮授权范围内："+raw+"。请向用户确认此路径，不能通过命令参数自行授权。","path_denied");
}
void guardAtlasDestination(const std::string& path) {
    requireHost(!atlas::isHdAtlasDestination(u8path(path)), atlas::kHdAtlasUnsupported, "unsupported_project");
}
ordered_json question(Application& app,const ordered_json& args,const std::string& text,ordered_json options=ordered_json::array({"允许本次操作","取消"})) {
    app.ai.commandHost->pending=args;
    return {{"ok",false},{"error",{{"code","user_input_required"},{"message",text}}},{"question",text},{"options",options}};
}
std::shared_ptr<HostJob> newJob(Application& app,const std::string& kind,uint64_t workspace=0) {
    auto& state=*app.ai.commandHost;requireHost(state.jobs.size()<256,"后台任务记录已满");auto job=std::make_shared<HostJob>();
    job->id=state.turn+":job:"+std::to_string(state.nextJob++);job->turn=state.turn;job->kind=kind;job->workspace=workspace;state.jobs[job->id]=job;return job;
}
ordered_json jobStarted(const std::shared_ptr<HostJob>& job) {return {{"ok",true},{"jobId",job->id},{"status","running"},{"loading",true},{"cancellable",job->cancellable}};}
ordered_json openWorkspaceJob(Application& app, WorkspaceState& source, const std::string& kind,
                              const std::string& root, bool activate) {
    uint64_t id = app.session.nextId;
    for (const auto& queued : app.session.requests)
        if (queued.kind == "new" || queued.kind == "new-prefab" || queued.kind == "new-directory") ++id;
    requestWorkspace(app, kind, source.workspaceId, "", root, activate, true, app.ai.turnId);
    return jobStarted(newJob(app, "workspace", id));
}
void launchJob(Application& app,const std::shared_ptr<HostJob>& job,std::function<ordered_json()> work) {
    app.jobs.launch([job,work=std::move(work)] {
        ordered_json result;try{result=work();}catch(const std::exception& e){result=fail("job_failed",e.what());}
        {std::lock_guard<std::mutex> lock(job->mutex);job->result=std::move(result);}job->done=true;
    });
}
bool saveForCommand(Application& app,WorkspaceState& view,const ordered_json& p) {
    PrefabSaveChoice choice;choice.path=p.value("path","");choice.overwrite=p.value("overwrite",false);
    if(view.editDocument->isUntitled())requireHost(!choice.path.empty(),"未命名预制需要明确保存路径","invalid_arguments");
    if(!choice.path.empty())guardPath(app,choice.path);else guardPath(app,view.currentAbs);
    requireHost(view.editDocument->isUntitled()||choice.path.empty()||samePrefabPath(choice.path,view.currentAbs),"现有预制的保存不能改为其它路径；可使用另存节点功能","invalid_arguments");
    return saveEditedPrefab(app,view,&choice);
}
ordered_json viewState(const WorkspaceState& v) {
    ordered_json result={{"workspaceId",v.workspaceId},{"documentId",v.editDocument?v.editDocument->identity():""},{"zoom",v.canvas.zoom},{"panX",v.canvas.pan.x},{"panY",v.canvas.pan.y},
        {"canvasWidth",v.canvas.previewCanvasWidth},{"canvasHeight",v.canvas.previewCanvasHeight},{"ruler",v.canvas.showRuler},{"spacing",v.canvas.showSpacing},{"moveTool",v.canvas.moveToolEnabled},
        {"wireframe",v.canvas.showWireframe},{"names",v.canvas.showNames},{"lua",v.preview.injectLua},{"text",!v.preview.noText},{"background",v.preview.showBackground},{"sprites",v.preview.sprites},
        {"cocosCanvas",v.preview.cocosCanvas},{"centerContent",v.preview.centerContentByBounds},{"listVisible",!v.panels.listPanelCollapsed},{"nodeVisible",!v.panels.nodePanelCollapsed},
        {"inspectorVisible",v.panels.showInspector},{"inspectorDocked",v.panels.inspectorDocked},{"logVisible",v.panels.logVisible},{"listWidth",v.panels.leftW},{"nodeWidth",v.panels.rightW},
        {"inspectorWidth",v.panels.inspectorWidthBase},{"logHeight",v.panels.logHeightBase},{"directoryView",v.search.directoryView},{"horizontal",v.canvas.guides->horizontal},{"vertical",v.canvas.guides->vertical},{"guidesVisible",v.canvas.guides->visible}};
    result["selectedNodes"]=ordered_json::array();for(const auto& entry:v.selection.selectedNodes)result["selectedNodes"].push_back({{"id",entry.first},{"token",entry.second}});
    result["hiddenNodes"]=v.selection.hiddenNodes;result["forcedVisibleNodes"]=v.selection.forcedVisibleNodes;
    result["nodeQuery"]=v.panels.nodeSearchBuf;result["expandedDirectories"]=v.search.expandedDirectories;
    result["treeScroll"]=v.panels.treeScrollY;result["treeScrollX"]=v.automation.treeScrollX;result["inspectorScroll"]=v.panels.inspectorScrollY;result["listScroll"]=v.search.resultsScrollY;
    result["query"]=v.search.executedQuery;result["structure"]=v.search.selStructure;result["function"]=v.search.selFunction;
    return result;
}
ordered_json queryNodes(Application& app,WorkspaceState& view,const ordered_json& args) {
    const auto& p=args.at("parameters");
    prefab_ai::query::Request request;
    try{request=prefab_ai::query::parse(p);}catch(const std::exception& e){throw HostError("invalid_arguments",e.what());}
    if(p.contains("root"))nodeIds(view,ordered_json::array({p["root"]}),true);
    if(request.needsLayout)requireHost(refreshPreviewForFacts(app,view,request.needsSources),"最新查询布局无法生成","layout_unavailable");
    auto& cache=app.ai.commandHost->queries[view.workspaceId];
    if(cache.frame!=view.preview.frameSerial||cache.index.document!=view.editDocument.get()) {cache.geometry.clear();cache.frame=view.preview.frameSerial;}
    const auto context=documentContextPath(view);
    if(cache.generation!=pr::AssetIndex::cacheGeneration()||cache.resourceContext!=context||
       cache.resourceRevision!=view.loading.resourceRevision) {
        cache.resources.clear();cache.generation=pr::AssetIndex::cacheGeneration();cache.resourceContext=context;
        cache.resourceRevision=view.loading.resourceRevision;
    }
    prefab_ai::query::Environment environment{*view.editDocument,view.reference.references};
    environment.measureResponse=[&](const ordered_json& result){
        // Do not use prepareQueryResponse's bounded error as a size estimate.
        // The unbounded prospective envelope is needed to decide whether a row fits.
        auto response=app.ai.commands.prepareQueryResponse(args,result);
        return response.value("ok",false)?response["responseBytes"].get<size_t>():p.value("maxResponseBytes",size_t(16384))+1;
    };
    environment.renderedRevision=view.preview.renderedRevision;environment.frameSerial=view.preview.frameSerial;
    environment.bounds=[&](int id){return nodeBoundsFacts(view,id,p.value("bounds",ordered_json::object()));};
    environment.textMetrics=[&](int id){return nodeTextMetrics(view,id);};
    environment.spatialShape=[&](int id,const ordered_json& spec,bool pixels){return nodeSpatialShape(view,id,spec,pixels);};
    environment.layoutSources=[&](int id)->ordered_json {
        if(!view.preview.previewTree)return {{"available",false},{"reason","node_not_in_preview"}};
        return prefab_ai::describeLayoutSources(view.preview.layoutSources,*view.editDocument,view.reference.references,
            *view.preview.previewTree,id,view.canvas.previewCanvasHeight);
    };
    environment.layout=[&](int id)->ordered_json {
        auto cached=cache.geometry.find(id);if(cached!=cache.geometry.end())return cached->second;
        auto& tree=view.preview.previewTree;
        if(!tree||!tree->byIdx.count(id))return {{"available",false},{"reason","node_not_in_preview"}};
        auto* n=tree->byIdx.at(id);auto result=pr::buildNodeGeometryState(n,view.canvas.previewCanvasWidth,view.canvas.previewCanvasHeight);
        result["available"]=true;result["size"]=result["contentSize"];
        result["bounds"]={{"left",n->absLeft},{"top",view.canvas.previewCanvasHeight-n->absBottom-n->absHeight},{"width",n->absWidth},{"height",n->absHeight}};
        result["coordinateSpace"]={{"position","parent-local-y-up"},{"world","canvas-center-y-up"},{"bounds","canvas-top-left-y-down"}};
        result["geometryEvidence"]={{"id",id},{"token",nodeSelectionToken(view,id)},{"position",result["position"]},{"size",result["size"]},
            {"worldBounds",{{"left",n->absLeft},{"bottom",n->absBottom},{"width",n->absWidth},{"height",n->absHeight}}}};
        cache.geometry[id]=result;return result;
    };
    environment.resource=[&](const std::string& uuid)->ordered_json {
        auto cached=cache.resources.find(uuid);if(cached!=cache.resources.end())return cached->second;
        auto index=pr::AssetIndex::forPrefab(context);const auto* sprite=index->resolveSpriteFrame(uuid);
        const auto path=index->resolvePath(uuid);auto result=ordered_json{{"available",sprite||!path.empty()},{"assetPath",path}};
        if(sprite){result["frame"]=sprite->sprite;result["texturePath"]=pr::spriteTexturePath(*index,*sprite);}
        if(!result["available"].get<bool>())result["reason"]="uuid_unresolved";
        cache.resources[uuid]=result;return result;
    };
    try{return prefab_ai::query::run(request,environment,cache.index);}
    catch(const prefab_ai::spatial::Error& e){auto result=fail(e.code,e.what());result["error"]["details"]=e.details;return result;}
    catch(const std::exception& e){throw HostError("invalid_arguments",e.what());}
}

ordered_json executeHost(Application& app,const ordered_json& args) {
    auto& state=*app.ai.commandHost;const auto command=args.at("command").get<std::string>();const auto& p=args.at("parameters");
    auto& view=hostView(app,args);auto& doc=*view.editDocument;auto result=ordered_json{{"ok",true}};
    // This guard is synchronous and only entered after host turn/revision/schema
    // validation. Human input remains locked outside this stack frame.
    struct Scope {Application& app;Scope(Application& a):app(a){++app.ai.commandDepth;}~Scope(){--app.ai.commandDepth;}} scope(app);
    for(auto key:{"path","output"})if(p.contains(key)&&!p[key].get<std::string>().empty())guardPath(app,p[key]);
    if(p.contains("inputs"))for(const auto& path:p["inputs"])guardPath(app,path);
    // The external MCP uses the same Windows user's authority. An explicit
    // tool call supplies intent that the built-in chat normally gets from its prompt.
    const bool external = app.ai.active && app.ai.active == app.ai.external.conversation.get();
    const bool confirmed = external || state.confirmed.count(fingerprint(args));
    const bool saveCommand=command=="document.save"||command=="document.save_node"||command=="export.ccreator";
    const bool atlasWrite=command=="atlas.create"||command=="atlas.import"||command=="atlas.rename"||
        command=="atlas.delete"||command=="atlas.pack"||command=="atlas.ktx"||command=="atlas.refresh";
    if(atlasWrite) {
        if (command != "atlas.refresh") guardAtlasDestination(atlasProjectRoot(view));
        guardAtlasDestination(p.value("path", ""));
        guardAtlasDestination(p.value("output", ""));
    }
    if(saveCommand&&!confirmed&&!requested(state,{"保存","另存","生成","save","generate"}))return question(app,args,"本次任务尚未要求保存。是否执行 "+command+"？");
    if(command=="atlas.delete"&&!confirmed) {
        const auto name=u8path(p.at("path").get<std::string>()).filename().u8string();
        if(!requested(state,{"删除","回收站","清理","delete","remove"})||state.prompt.find(name)==std::string::npos)
            return question(app,args,"是否将以下对象移入回收站？\n"+p.at("path").get<std::string>());
    }
    if(p.value("overwrite",false)&&!confirmed&&!requested(state,{"覆盖","替换","overwrite","replace"}))return question(app,args,"是否允许本次操作覆盖已有文件？\n"+p.dump());
    if(command=="node.query")return queryNodes(app,view,args);
    if(command=="node.copy"||command=="node.cut") {
        const auto ids=nodeIds(view,p["nodes"]);std::vector<inspector::NodeSnapshot> copies;
        auto error=command=="node.cut"?doc.canRemoveNodes(ids):std::string();requireHost(error.empty(),error);
        error=doc.copyNodes(ids,copies);requireHost(error.empty(),error);
        error=app.session.nodeClipboard.storeBatch(copies);requireHost(error.empty(),error);
        if(command=="node.cut"){auto removed=doc.removeNodes(ids);requireHost(removed.error.empty(),removed.error);}
        result["count"]=copies.size();
    } else if(command=="node.clipboard") {
        auto& clipboard=app.session.nodeClipboard;const auto error=p.value("clear",false)?clipboard.clear():clipboard.refresh();requireHost(error.empty(),error);
        result["entries"]=ordered_json::array();for(const auto& item:clipboard.entries())result["entries"].push_back({{"id",item.entryId},{"name",item.nodeName},{"source",item.sourcePath},{"nodePath",item.sourceNodePath}});
        result["latestCount"]=clipboard.latestBatch().size();
    } else if(command=="node.paste") {
        auto& clipboard=app.session.nodeClipboard;auto error=clipboard.refresh();requireHost(error.empty(),error);
        auto copies=clipboard.latestBatch();
        if(p.contains("entries")){copies.clear();for(const auto& key:p["entries"]){auto it=std::find_if(clipboard.entries().begin(),clipboard.entries().end(),[&](const auto& e){return e.entryId==key;});requireHost(it!=clipboard.entries().end(),"复制历史已失效");copies.push_back(*it);}}
        requireHost(!copies.empty(),"没有可粘贴的节点");inspector::NodePasteResult pasted;
        error=doc.applyAtomic([&](auto& staged){pasted=staged.pasteNodes(objectId(view,p["parent"]),copies);return pasted.error;});requireHost(error.empty(),error);result["roots"]=rootRefs(view,pasted.roots);
    } else if(command=="node.duplicate"||command=="node.delete"||command=="node.move"||command=="node.step") {
        const auto ids=nodeIds(view,p["nodes"]);std::vector<int> roots;
        const auto error=doc.applyAtomic([&](auto& staged)->std::string {
            if(command=="node.duplicate"){auto r=staged.duplicateNodes(ids);roots=r.roots;return r.error;}
            if(command=="node.delete")return staged.removeNodes(ids).error;
            if(command=="node.step")return staged.stepNodes(ids,p.at("step").get<int>()).error;
            const auto place=p.at("placement").get<std::string>();return staged.moveNodes(ids,objectId(view,p["target"]),place=="before"?inspector::NodeMovePlacement::Before:place=="after"?inspector::NodeMovePlacement::After:inspector::NodeMovePlacement::AsChild).error;
        });requireHost(error.empty(),error);result["roots"]=rootRefs(view,roots);
    } else if(command=="node.select") {
        const auto ids=nodeIds(view,p["nodes"],true);clearSelection(view);for(int id:ids)view.selection.selectedNodes[id]=nodeSelectionToken(view,id);
        view.selection.selectedNodeId=ids.back();selectPrimaryNode(view,ids.back(),p.value("reveal",true));
    } else if(command=="node.visibility") {
        for(int id:nodeIds(view,p["nodes"],true)) {
            if(auto* ref=tempReference(view,id))ref->visible=p["visible"].get<bool>();
            else {view.selection.hiddenNodes.erase(id);view.selection.forcedVisibleNodes.erase(id);if(p["visible"].get<bool>())view.selection.forcedVisibleNodes.insert(id);else view.selection.hiddenNodes.insert(id);}
        }view.preview.previewInvalidated=true;
    } else if(command=="node.tree") {
        if(p.contains("query")){std::snprintf(view.panels.nodeSearchBuf,sizeof(view.panels.nodeSearchBuf),"%s",p["query"].get<std::string>().c_str());refreshNodeSearch(view);}
        if(p.contains("expanded")) {if(p.value("all",false)){for(int id=0;id<int(doc.doc.arr.size());++id)if(doc.validObject(id)&&isNode(doc.doc.arr[id]))view.panels.treeNodeOpen[doc.objectToken(id)]=p["expanded"].get<bool>();}
            else if(p.contains("nodes"))for(int id:nodeIds(view,p["nodes"],true))view.panels.treeNodeOpen[nodeSelectionToken(view,id)]=p["expanded"].get<bool>();}
    } else if(command=="component.copy") {
        inspector::ComponentSnapshot copy;auto error=doc.copyComponent(objectId(view,p["node"]),objectId(view,p["component"]),copy);requireHost(error.empty(),error);result["entryId"]=app.session.componentClipboard.store(std::move(copy));
    } else if(command=="component.clipboard") {
        auto& clipboard=app.session.componentClipboard;if(p.value("clear",false))clipboard.clear();result["entries"]=ordered_json::array();
        if(p.contains("remove"))for(const auto& id:p["remove"])clipboard.erase(id.get<uint64_t>());
        for(const auto& item:clipboard.entries())result["entries"].push_back({{"id",item.entryId},{"type",item.type},{"source",item.sourcePath},{"nodePath",item.sourceNodePath}});
    } else if(command=="component.paste") {
        const auto& all=app.session.componentClipboard.entries();std::vector<inspector::ComponentSnapshot> entries=all;
        if(p.contains("entries")){entries.clear();for(const auto& id:p["entries"]){auto found=std::find_if(all.begin(),all.end(),[&](const auto& e){return e.entryId==id;});requireHost(found!=all.end(),"组件复制列表已失效");entries.push_back(*found);}}
        requireHost(!entries.empty(),"没有可粘贴的组件");inspector::ComponentPasteResult pasted;
        const auto error=doc.applyAtomic([&](auto& staged){pasted=staged.pasteComponents(objectId(view,p["node"]),entries);for(const auto& item:pasted.items)if(!item.error.empty())return item.error;return pasted.error;});requireHost(error.empty(),error);
        result["items"]=ordered_json::array();for(const auto& item:pasted.items)result["items"].push_back({{"entryId",item.entryId},{"type",item.type},{"id",item.targetId},{"overwritten",item.overwritten},{"clearedReferences",item.clearedReferences},{"error",item.error}});
    } else if(command=="component.remove") {
        const int node=objectId(view,p["node"]),component=objectId(view,p["component"]);const auto removed=p.value("inspect",false)?doc.inspectRemoveComponent(node,component):doc.removeComponent(node,component);
        requireHost(removed.error.empty(),removed.error);result["components"]=removed.components;
    } else if(command=="document.save") {requireHost(saveForCommand(app,view,p),view.panels.inspectorUi.error.empty()?view.editing.saveError:view.panels.inspectorUi.error);result["path"]=view.currentAbs;
    } else if(command=="document.save_node") {
        const auto path=p.at("path").get<std::string>();for(const auto& v:app.session.workspaces)requireHost(!samePrefabPath(v->currentAbs,path),"目标预制已在工具中打开");
        const auto error=doc.saveNodeAsPrefab(objectId(view,p["node"]),u8path(path),p.value("overwrite",false));requireHost(error.empty(),error);requestPrefabDirectoryRefresh(app,path);result["path"]=path;
    } else if(command=="document.undo"||command=="document.redo") {requireHost(performHistoryAction(app,view,command=="document.redo"),"没有可用的撤销/重做记录");
    } else if(command=="document.open") {auto request=ordered_json{{"path",p.at("path")},{"turnId",app.ai.turnId}};return app.ai.commands.call("prefab_open_document",request);
    } else if(command=="workspace.list") {result=app.ai.commands.call("prefab_list_documents",{{"turnId",app.ai.turnId}});result["recentModified"]=recentModifiedJson(app);
        for(const auto& v:app.session.workspaces)if(v->workspaceReady&&v->editDocument->hasDocument()&&commandPathAllowed(app,documentContextPath(*v)))app.ai.commands.attachDocument(v->editDocument,{},v->prefabRoot);
    } else if(command=="document.new"||command=="workspace.new") {
        if (command == "document.new" && !external && view.workspaceId == app.ai.targetWorkspace &&
            view.editDocument == app.ai.target && !doc.hasDocument()) {
            // Keep the originating tab and its conversation. Reference tabs remain background documents.
            auto job = newJob(app, "workspace", view.workspaceId);
            try {
                createPrefabInBlankWorkspace(app, view);
            } catch (...) {
                state.jobs.erase(job->id);
                throw;
            }
            app.ai.targetName = view.currentName;
            app.ai.progress.document(doc.identity(), view.currentName, "");
            app.ai.commands.attachDocument(view.editDocument, aiSelectedNodes(view), view.prefabRoot);
            return jobStarted(job);
        }
        return openWorkspaceJob(app, view, command=="document.new"?"new-prefab":"new", view.prefabRoot, false);
    } else if(command=="workspace.activate") {requireHost(workspaceById(app,p["id"].get<uint64_t>()),"分页不存在");requestWorkspace(app,"activate",p["id"].get<uint64_t>());
    } else if(command=="workspace.close") {
        auto* target=workspaceById(app,p["id"].get<uint64_t>());requireHost(target,"分页不存在");
        if(target->editDocument->dirty()&&!hasOtherDocumentViews(app,*target)) {
            const auto choice=p.value("unsaved","");if(choice.empty())return question(app,args,"此分页存在未保存内容，请明确选择保存、放弃或取消后重新调用。\n"+target->currentName,ordered_json::array({"保存","放弃","取消"}));
            if(choice=="cancel")return fail("cancelled","已取消关闭分页");
            if(choice=="save")requireHost(saveForCommand(app,*target,p),target->editing.saveError);else target->editDocument->discard();
        }
        if(target->workspaceId==app.ai.targetWorkspace) {for(const auto& other:app.session.workspaces)if(other.get()!=target){app.ai.targetWorkspace=other->workspaceId;break;}}
        requestWorkspace(app,"close",target->workspaceId);
    } else if(command=="workspace.reorder") {
        std::set<uint64_t> ids;for(const auto& id:p["ids"])requireHost(workspaceById(app,id.get<uint64_t>())&&ids.insert(id.get<uint64_t>()).second,"分页序号无效或重复");
        requireHost(ids.size()==app.session.workspaces.size(),"必须提供全部分页顺序");app.session.pendingOrder=p["ids"].get<std::vector<uint64_t>>();app.session.forceTabOrder=true;
    } else if(command=="workspace.directory") {
        const auto root=pr::resolvePrefabDirectory(p.at("path").get<std::string>());
        requireHost(fs::is_directory(u8path(root)),"目录不存在");
        if(!otherProjectPrefabRoot(view,root).empty()) return openWorkspaceJob(app, view, "new-directory", root, true);
        setWorkspacePrefabRoot(view, root); ++view.search.directoryGeneration;
        view.search.indexPath.clear();view.search.indexExplicit=false;view.search.indexLoaded=false;configureWorkspaceIndex(view);refreshList(view);saveOpenedDirectory(app,view);
    } else if(command=="search.query"||command=="search.similar") {
        if(command=="search.query"){std::snprintf(view.search.searchBuf,sizeof(view.search.searchBuf),"%s",p.at("query").get<std::string>().c_str());view.search.selStructure=p.value("structure","");view.search.selFunction=p.value("function","");}
        requireHost(prepareCommandSearch(view,command=="search.similar"),view.logging.log.empty()?"搜索失败，请检查索引":view.logging.log.back(),"search_failed");
        result["count"]=view.search.results.size();result["status"]=view.search.resultInfo;
    } else if(command=="search.results") {
        result["items"]=ordered_json::array();const auto offset=p.value("offset",size_t(0)),limit=p.value("limit",size_t(100));
        for(size_t i=offset;i<view.search.results.size()&&i<offset+limit;++i){const auto& r=view.search.results[i];result["items"].push_back({{"name",r.name},{"path",r.path},{"description",r.desc},{"score",r.score}});app.ai.searchedPrefabPaths.insert(workspacePathKey(r.path));}
        result["total"]=view.search.results.size();result["dynamic"]=ordered_json::array();for(const auto& row:view.search.dynRows)result["dynamic"].push_back({{"name",row.name},{"path",row.path},{"host",row.host},{"conditional",row.conditional}});
    } else if(command=="search.dynamic_open") {
        const auto index=p.at("index").get<size_t>();requireHost(index<view.search.dynRows.size(),"动态 Widget 编号无效");const auto path=view.search.dynRows[index].path;guardPath(app,path);app.ai.searchedPrefabPaths.insert(workspacePathKey(path));return app.ai.commands.call("prefab_open_document",{{"turnId",app.ai.turnId},{"path",path}});
    } else if(command=="search.rebuild") {
        requireHost(pr::hdProjectRoot(view.search.indexPath).empty(),"HD 索引需要写入本机缓存目录","unsupported_project");
        requireHost(!app.jobs.rebuild->running,"索引正在重建");startRebuildIndex(app,view);auto job=newJob(app,"index",view.workspaceId);return jobStarted(job);
    } else if(command=="view.get")result["state"]=viewState(view);
    else if(command=="view.set") {
        auto& c=view.canvas;auto& v=view.preview;auto& panels=view.panels;
        const bool moveTool = p.value("moveTool", c.moveToolEnabled);
        if (moveTool != c.moveToolEnabled || (!moveTool && (p.contains("cocosCanvas") || p.contains("centerContent"))))
            c.movePlacementReady = false;
        c.zoom=p.value("zoom",c.zoom);c.pan.x=p.value("panX",c.pan.x);c.pan.y=p.value("panY",c.pan.y);c.fitPending=p.value("fit",c.fitPending);
        c.previewCanvasWidth=p.value("canvasWidth",c.previewCanvasWidth);c.previewCanvasHeight=p.value("canvasHeight",c.previewCanvasHeight);c.previewCanvasWidthDraft=c.previewCanvasWidth;c.previewCanvasHeightDraft=c.previewCanvasHeight;
        c.showRuler=p.value("ruler",c.showRuler);c.showSpacing=p.value("spacing",c.showSpacing);c.moveToolEnabled=moveTool;c.showWireframe=p.value("wireframe",c.showWireframe);c.showNames=p.value("names",c.showNames);
        v.injectLua=p.value("lua",v.injectLua);v.dynamicOverlay=v.injectLua;v.noText=!p.value("text",!v.noText);v.showBackground=p.value("background",v.showBackground);v.sprites=p.value("sprites",v.sprites);v.cocosCanvas=p.value("cocosCanvas",v.cocosCanvas);v.centerContentByBounds=p.value("centerContent",v.centerContentByBounds);
        if(p.contains("listVisible"))setListPanelVisible(app,view,p["listVisible"]);if(p.contains("nodeVisible"))setNodePanelVisible(app,view,p["nodeVisible"]);
        if(p.contains("inspectorVisible"))setInspectorVisible(app,view,p["inspectorVisible"]);if(p.contains("inspectorDocked"))setInspectorDocked(app,view,p["inspectorDocked"]);if(p.contains("logVisible"))setLogVisible(app,view,p["logVisible"]);
        if(p.contains("listWidth"))setPanelPreferredWidth(app,view,WidthPanel::List,std::max(160.f*app.theme.scale,p["listWidth"].get<float>()));
        if(p.contains("nodeWidth"))setPanelPreferredWidth(app,view,WidthPanel::Node,std::max(200.f*app.theme.scale,p["nodeWidth"].get<float>()));
        if(p.contains("inspectorWidth"))setPanelPreferredWidth(app,view,WidthPanel::Inspector,std::max(240.f,p["inspectorWidth"].get<float>())*app.theme.scale);
        panels.logHeightBase=std::max(24.f,p.value("logHeight",panels.logHeightBase));view.search.directoryView=p.value("directoryView",view.search.directoryView);
        if(p.contains("treeScroll")){panels.treeScrollY=p["treeScroll"].get<float>();panels.restoreTreeScroll=true;}if(p.contains("listScroll")){view.search.resultsScrollY=p["listScroll"].get<float>();view.search.restoreResultsScroll=true;}
        if(p.contains("treeScrollX")){view.automation.treeScrollX=p["treeScrollX"].get<float>();panels.restoreTreeScroll=true;}
        if(p.contains("inspectorScroll")){panels.inspectorScrollY=p["inspectorScroll"].get<float>();panels.restoreInspectorScroll=true;}
        if(p.contains("expandedDirectories"))view.search.expandedDirectories=p["expandedDirectories"].get<std::set<std::string>>();
        if(p.contains("uiScale"))applyUiScale(app,p["uiScale"].get<float>());
        if(p.contains("language"))app.session.inspectorLanguage=p["language"]=="zh"?inspector::InspectorLanguage::Chinese:inspector::InspectorLanguage::English;
        if(p.value("revealFile",false))requestCurrentPrefabReveal(view);v.previewInvalidated=true;saveGuiState(app,view);result["state"]=viewState(view);
    } else if(command=="guides.set") {
        if(p.contains("horizontal"))view.canvas.guides->horizontal=p["horizontal"].get<std::vector<float>>();if(p.contains("vertical"))view.canvas.guides->vertical=p["vertical"].get<std::vector<float>>();view.canvas.guides->visible=p.value("visible",view.canvas.guides->visible);saveGuiState(app,view);
    } else if(command=="measure.get") {
        if(p.empty())result["measurement"]=buildMeasurementReport(view);
        else {
            requireHost(refreshPreviewForFacts(app,view),"最新测距预览渲染失败","measurement_unavailable");
            auto pair=[&](const ordered_json& params) {
                const auto ids=nodeIds(view,ordered_json::array({params.at("a"),params.at("b")}),true);
                requireHost(ids[0]!=ids[1],"a、b 必须指定两个不同节点","invalid_arguments");
                for(const char* key:{"aBounds","bBounds"})if(params.contains(key)) {
                    const auto& s=params[key];requireHost(s.value("kind","control")!="control"||s.value("clip","unclipped")!="clipped",
                        "控件框只支持 unclipped 几何口径","invalid_arguments");
                }
                auto semantic=semanticMeasurement(view,ids[0],ids[1],params);
                if(params.contains("aBounds")||params.contains("bBounds")||p.contains("pairs"))
                    return ordered_json{{"active",true},{"source","explicit"},{"semantic",semantic}};
                auto legacy=buildMeasurementReport(view,ids[0],ids[1]);
                requireHost(legacy.value("active",false),"指定节点没有可用的测距几何边界","measurement_unavailable");
                legacy["semantic"]=std::move(semantic);return legacy;
            };
            if(p.contains("pairs")) {
                result["measurements"]=ordered_json::array();size_t index=0;
                for(const auto& params:p["pairs"]) {
                    ordered_json item;
                    try{item={{"ok",true},{"measurement",pair(params)}};}
                    catch(const HostError& e){item=fail(e.code,e.what());}
                    catch(const std::exception& e){item=fail("invalid_arguments",e.what());}
                    item["index"]=index++;result["measurements"].push_back(std::move(item));
                }
            } else result["measurement"]=pair(p);
        }
        result["frameSerial"]=view.preview.frameSerial;result["renderedRevision"]=view.preview.renderedRevision;
        if(result.contains("measurement")) {
            auto& m=result["measurement"];m["frameSerial"]=view.preview.frameSerial;m["revision"]=doc.revision;
            for(const char* key:{"selected","hovered"})if(m.contains(key)&&!m[key].value("dynamic",false))
                m[key]["token"]=nodeSelectionToken(view,m[key]["id"]);
        }
    }
    else if(command=="reference.create") {requireHost(createTempReferenceFromFile(view,objectId(view,p["parent"],true),p["path"]),view.logging.status);result["object"]={{"id",view.selection.selectedNodeId},{"token",nodeSelectionToken(view,view.selection.selectedNodeId)}};
    } else if(command=="reference.move") {
        const int id=objectId(view,p["object"],true),target=objectId(view,p["target"],true);requireHost(isTempReference(view,id),"对象不是临时参考图");
        const auto place=p["placement"].get<std::string>();const auto placement=place=="before"?inspector::NodeMovePlacement::Before:place=="after"?inspector::NodeMovePlacement::After:inspector::NodeMovePlacement::AsChild;
        const auto error=view.reference.references.canMove(doc,id,target,placement);requireHost(error.empty(),error);moveTempReference(view,id,target,placement);
    } else if(command=="reference.update"||command=="reference.remove") {
        const int id=objectId(view,p["object"],true);auto* node=tempReference(view,id);requireHost(node,"对象不是临时参考图");
        if(command=="reference.remove")removeTempReference(view,id);
        else {node->x=p.value("x",node->x);node->y=p.value("y",node->y);node->width=p.value("width",node->width);node->height=p.value("height",node->height);node->opacity=p.value("opacity",node->opacity);node->visible=p.value("visible",node->visible);if(p.contains("step"))stepTempReference(view,id,p["step"].get<int>());view.preview.previewInvalidated=true;}
    } else if(command=="animation.list") {
        result["clips"]=ordered_json::array();for(const auto& clip:view.playback.animationClips)result["clips"].push_back({{"ref",clip.ref},{"name",clip.name},{"available",clip.available},{"error",clip.error}});
        result["playing"]=view.playback.animationPlaying;result["active"]=view.playback.animationRef;
    } else if(command=="animation.control") {
        auto* clip=findAnimationClip(view,p["clip"]);requireHost(clip&&clip->available,"动画不存在或不可用");const auto action=p["action"].get<std::string>();
        if(action=="stop")stopAnimationClip(view,p["clip"]);else {playAnimationClip(view,p["clip"]);if(action=="seek"){view.playback.animationPlaying=false;view.playback.animationNodeTimes[view.playback.animationNode]=p.value("time",0.f);view.preview.previewInvalidated=true;}}
    } else if(command=="sfx.control") {
        const int id=objectId(view,p["node"]);bool found=false;for(int cid:compIds(doc.doc.arr,id))found|=doc.doc.arr[cid].value("__type__","")=="cc.SFX";requireHost(found,"节点没有 SFX 组件");singleNodeSelection(view,id);
        if (view.playback.sfxSelectedId != id) {
            view.preview.previewInvalidated = true;
            requireHost(refreshCurrentPreview(app, view), "无法准备选中的特效");
            view.playback.sfxLastSelected = id;
        }
        const auto action = p["action"].get<std::string>();
        view.playback.sfxPlaying = action == "play";
        view.playback.sfxRequested = action != "stop";
        view.playback.sfxRetry = action == "retry";
        if (action == "stop") view.playback.sfxNodeTimes[id] = 0;
        if (action == "seek") view.playback.sfxNodeTimes[id] = p.value("time", 0.f);
        view.playback.sfxRequestDirty = true;
    } else if(command=="log.read"||command=="log.copy") {
        const auto tail=p.value("tail",size_t(64000));const auto& text=view.logging.logText;
        if(command=="log.copy")ImGui::SetClipboardText(text.c_str());else result["text"]=text.substr(text.size()>tail?text.size()-tail:0);
    } else if(command=="clipboard.write")ImGui::SetClipboardText(p.at("text").get<std::string>().c_str());
    else if(command=="application.info") {result["version"]=VK_EDITOR_VERSION;result["executableModifiedTime"]=exeModifiedTime();result["executableDirectory"]=exeDir();result["project"]=atlasProjectRoot(view);result["uiScale"]=app.theme.scale;result["pathGrants"]=ordered_json::array();for(const auto& grant:state.grants)result["pathGrants"].push_back({{"path",grant.path.u8string()},{"recursive",grant.recursive}});
    } else if(command=="application.reveal")openPrefabDirectory(view,u8path(p.at("path").get<std::string>()));
    else if(command=="application.close") {if(!confirmed&&!requested(state,{"关闭工具","退出工具","关闭程序","退出程序"}))return question(app,args,"是否在本次任务结束后关闭工具？未保存内容仍需处理。");state.closeRequested=true;}
    else if(command=="asset.search") {
        const auto path=documentContextPath(view);result["data"]=view.panels.inspectorUi.searchAssets(path,p);
        if(p.value("type","")=="cc.Prefab")for(const auto& item:result["data"].value("items",ordered_json::array()))if(item.contains("path"))app.ai.searchedPrefabPaths.insert(workspacePathKey(item["path"]));
    } else if(command=="asset.preview"||command=="asset.nine_slice") {
        const auto prefab=documentContextPath(view);const auto index=pr::AssetIndex::forPrefab(prefab);const auto uuid=p.value("uuid","");
        requireHost(!uuid.empty()||(command=="asset.preview"&&!p.value("path","").empty()),"请提供资源 uuid 或图片 path","invalid_arguments");
        if(command=="asset.nine_slice") {
            const auto* sprite=index->resolveSpriteFrame(uuid);requireHost(sprite,"图片资源不存在");guardPath(app,sprite->plist+".meta");
            inspector::Inspector editor;result=editor.editNineSlice(prefab,p);if(result.value("changed",false))invalidateResourcePreviews(app,view,true);
        } else {
            pr::Image image;std::string error;
            if(!p.value("path","").empty())requireHost(pr::decodeImage(p["path"],image,error),error);
            else if(const auto* frame=index->resolveSpriteFrame(uuid)) {pr::AtlasCache atlas(*index);requireHost(atlas.getSpriteImage(*frame,image),"无法解码图片资源");}
            else {inspector::FontPreviewSettings settings;settings.text=p.value("text","");settings.automatic=settings.text.empty();settings.size=p.value("size",32.f);settings.light=p.value("light",false);pr::GlyphEngine engine;inspector::FontPreviewMetadata metadata;requireHost(inspector::renderFontPreview(prefab,uuid,settings,engine,image,metadata,error),error);result["font"]={{"family",metadata.family},{"missing",metadata.missing}};}
            result["data"]=aiCommandImage(app,image);
        }
    } else if(command=="export.screenshot") {
        std::string error;requireHost(savePreviewPng(app,view,p["path"],error),error);result["path"]=p["path"];
    } else if(command=="export.node"||command=="export.slices") {
        pr::SliceExportOptions options;options.prefabPath=documentContextPath(view);options.document=doc.snapshot();options.outputDir=p.at("path").get<std::string>();options.textRasterBackend="freetype";
        const int node=command=="export.node"?objectId(view,p["node"]):-1;const auto mode=p.value("mode","raw");auto job=newJob(app,"export",view.workspaceId);
        launchJob(app,job,[options,node,mode]{return node<0?pr::exportPrefabSlices(options):pr::exportPrefabNodeSlices(options,std::to_string(node),mode);});return jobStarted(job);
    } else if(command=="export.ccreator") {
        requireHost(saveForCommand(app,view,p),view.editing.saveError);const auto path=view.currentAbs,hash=pr::sha256Hex(doc.sourceBytes);auto job=newJob(app,"ccreator",view.workspaceId);
        launchJob(app,job,[path,hash]{return ccreator::generate(path,hash);});return jobStarted(job);
    } else if(command=="atlas.list") {
        const auto path=p.value("path",(u8path(atlasProjectRoot(view))/"UIAtlas2").u8string());guardPath(app,path);requireHost(fs::is_directory(u8path(path)),"图集目录不存在");result["items"]=ordered_json::array();
        std::vector<fs::directory_entry> entries;
        if(p.value("recursive",false)){for(const auto& e:fs::recursive_directory_iterator(u8path(path)))entries.push_back(e);}else for(const auto& e:fs::directory_iterator(u8path(path)))entries.push_back(e);
        std::sort(entries.begin(),entries.end(),[](const auto& a,const auto& b){return a.path().u8string()<b.path().u8string();});
        const auto offset=p.value("offset",size_t(0)),limit=p.value("limit",size_t(2000));
        for(size_t i=offset;i<entries.size()&&i-offset<limit;++i)result["items"].push_back({{"path",entries[i].path().u8string()},{"directory",entries[i].is_directory()}});
        result["offset"]=offset;result["total"]=entries.size();result["hasMore"]=offset<entries.size()&&entries.size()-offset>limit;
    } else if(command=="atlas.configuration") {result=atlas::configuration(p.value("pack",true),{},atlasProjectRoot(view));
    } else if(command=="atlas.inspect") {
        atlas::Request request;request.projectRoot=atlasProjectRoot(view);request.pack=p.value("pack",true);request.inputs=p["inputs"].get<std::vector<std::string>>();request.output=p["output"];request.name=p.value("name","");request.recursive=p.value("recursive",false);result=atlas::inspect(request);
    } else if(command=="atlas.pack"||command=="atlas.ktx"||command=="atlas.refresh") {
        requireHost(!atlas::editorBusy(),"已有图集任务正在运行","resource_busy");
        const auto project=atlasProjectRoot(view);guardPath(app,project);
        atlas::Request request;request.projectRoot=project;request.pack=command!="atlas.ktx";request.inputs=p.value("inputs",std::vector<std::string>{});request.output=p.value("output","");request.name=p.value("name","");request.recursive=p.value("recursive",false);request.overwrite=p.value("overwrite",false);
        if(command!="atlas.refresh") {
            const auto preview=atlas::inspect(request);if(!preview.value("ok",false))return fail("preflight_failed",preview.value("error","图集任务预检失败"));
            for(const auto& target:preview.value("writes",ordered_json::array())) {
                guardPath(app,target.get<std::string>());
                guardAtlasDestination(target.get<std::string>());
            }
        } else {
            const auto config=atlas::configuration(true,{},project);
            if(!config.value("ok",false))return fail("preflight_failed",config.value("error","图集工具配置无效"));
            if(!config.value("index_output",std::string()).empty()) {
                guardPath(app,config["index_output"].get<std::string>());
                if (!view.hdProject) guardAtlasDestination(config["index_output"].get<std::string>());
            }
        }
        auto job=newJob(app,"atlas",view.workspaceId);job->cancellable=true;
        atlas::setExternalBusy(true);
        const bool indexOnly = p.value("indexOnly", false);
        launchJob(app, job, [job, request, project, command, indexOnly] {
            auto progress = [job](const std::string& stage, int done, int total) {
                std::lock_guard<std::mutex> lock(job->mutex);
                job->stage = stage; job->current = done; job->total = total;
            };
            return command == "atlas.refresh" ? atlas::refreshAll(project, job->cancel, progress, indexOnly)
                                              : atlas::run(request, job->cancel, progress);
        });
        return jobStarted(job);
    } else if(command=="atlas.import" && atlas::isTextureDirectory(atlasProjectRoot(view),p.value("path",""))) {
        requireHost(!atlas::editorBusy(),"已有资源任务正在运行","resource_busy");
        const auto request=atlas::textureImportRequest(atlasProjectRoot(view),p.at("path"),p.at("inputs").get<std::vector<std::string>>(),p.value("overwrite",false));
        const auto preview=atlas::inspect(request);
        if(!preview.value("ok",false))return fail("preflight_failed",preview.value("error","Texture 导入预检失败"));
        if(!request.overwrite&&!preview["existing"].empty())return fail("overwrite_required","目标 PNG、KTX 或 META 已存在，请确认覆盖后设置 overwrite=true");
        for(const auto& target:preview["writes"]) {
            guardPath(app,target.get<std::string>());
            guardAtlasDestination(target.get<std::string>());
        }
        auto job=newJob(app,"atlas",view.workspaceId);job->cancellable=true;
        atlas::setExternalBusy(true);
        launchJob(app,job,[job,request]{return atlas::run(request,job->cancel,[job](const std::string& stage,int done,int total){std::lock_guard<std::mutex> lock(job->mutex);job->stage=stage;job->current=done;job->total=total;});});
        return jobStarted(job);
    } else if(command.rfind("atlas.",0)==0) {result=atlas::executeEditorCommand(command,p,atlasProjectRoot(view));if(result.value("ok",false)&&command!="atlas.configure")invalidateResourcePreviews(app,view,true);}
    else return fail("unknown_command","宿主未实现命令："+command);
    return result;
}
}

bool commandPathAllowed(Application& app,const std::string& raw) {
    if(!app.ai.commandHost||app.ai.commandHost->turn!=app.ai.turnId)return false;
    try {
        const auto path = canonicalPath(u8path(raw));
        if (app.ai.active && app.ai.active == app.ai.external.conversation.get()) return true;
        for (const auto& grant : app.ai.commandHost->grants)
            if (grant.recursive ? within(grant.path, path) : pathKey(grant.path) == pathKey(path)) return true;
    } catch (...) {}
    return false;
}
bool commandHostActive(const Application& app) {return app.ai.commandHost&&app.ai.commandHost->turn==app.ai.turnId;}
bool commandJobsPending(const Application& app) {
    if(!commandHostActive(app))return false;
    for(const auto& entry:app.ai.commandHost->jobs)if(entry.second->turn==app.ai.turnId&&!entry.second->done)return true;
    return false;
}
bool commandExplicitPathAllowed(Application& app,const std::string& raw) {
    if(!commandHostActive(app))return false;
    try{const auto path=canonicalPath(u8path(raw));for(const auto& grant:app.ai.commandHost->grants)if(!grant.recursive&&pathKey(grant.path)==pathKey(path))return true;}catch(...){}return false;
}
void connectCommandHost(Application& app,WorkspaceState& view,const std::string& prompt) {
    if(!app.ai.commandHost)app.ai.commandHost=std::make_shared<CommandHostState>();auto& state=*app.ai.commandHost;
    state.turn=app.ai.turnId;state.prompt=prompt;state.grants.clear();state.pending=ordered_json();state.confirmed.clear();state.closeRequested=false;state.queries.clear();
    for(auto it=state.jobs.begin();it!=state.jobs.end();)if(it->second->done)it=state.jobs.erase(it);else ++it;
    for(const auto& path:{app.ai.cwd,atlasProjectRoot(view),outputDir(),nodePngOutputDir()})try{grantPath(state,path,true);}catch(...){}
    const auto project=u8path(atlasProjectRoot(view));for(const auto& child:{"UIAtlas","UIAtlas2","Texture","Resource","assets"})try{const auto path=project/child;if(fs::is_directory(path))grantPath(state,path.u8string(),true);}catch(...){}
    try{const auto path=atlas::textureRoot(atlasProjectRoot(view));if(!path.empty()&&fs::is_directory(u8path(path)))grantPath(state,path,true);}catch(...){}
    for(const bool pack:{true,false})try {
        const auto config=atlas::configuration(pack,{},atlasProjectRoot(view));if(config.value("ok",false)){
            for(const auto& root:config["allowed_roots"])grantPath(state,root.get<std::string>(),true);
            if(config.contains("index_output"))grantPath(state,config["index_output"].get<std::string>(),false);
        }
    }catch(...){}
    if(!requested(state,{"不要访问","禁止访问","不允许访问","do not access"}))readUserPaths(state,prompt);
    app.ai.commands.executeCommandCallback=[&app](const ordered_json& args){try{return executeHost(app,args);}catch(const HostError& e){if(e.code=="path_denied")return question(app,args,std::string(e.what())+"\n是否授权本次命令中列明的路径？\n"+args.at("parameters").dump());return fail(e.code,e.what());}catch(const std::exception& e){return fail("operation_failed",e.what());}};
    app.ai.commands.taskCallback=[&app](const ordered_json& request)->ordered_json {
        const auto tool=request.at("tool").get<std::string>();const auto& args=request.at("arguments");auto& state=*app.ai.commandHost;
        pollCommandHost(app);
        if(tool=="prefab_finish_task") {for(const auto& entry:state.jobs)if(entry.second->turn==state.turn&&!entry.second->done)return fail("jobs_pending","后台任务尚未完成，请先等待任务结果");return {{"ok",true},{"taskFinished",true}};}
        const auto id=args.value("jobId","");const auto found=state.jobs.find(id);if(found==state.jobs.end()||found->second->turn!=state.turn)return fail("unknown_job","任务不属于当前轮次");
        const auto job=found->second;
        if(tool=="prefab_cancel_job"&&!job->done){if(!job->cancellable)return fail("not_cancellable","此任务当前阶段不支持取消；请等待实际结果");job->cancel=true;}
        std::lock_guard<std::mutex> lock(job->mutex);
        ordered_json result={{"ok",true},{"jobId",id},{"loading",!job->done},{"status",job->done?"completed":job->cancel?"cancelling":"running"},{"cancellable",job->cancellable},{"stage",job->stage},{"current",job->current},{"total",job->total}};
        if(job->done){result["result"]=job->result;result["status"]=job->result.value("ok",false)?"succeeded":"failed";result["ok"]=job->result.value("ok",false);if(!result["ok"].get<bool>())result["error"]={{"code","job_failed"},{"message",job->result.value("error",ordered_json()).is_string()?job->result["error"].get<std::string>():job->result.dump()}};}
        return result;
    };
}
void pollCommandHost(Application& app) {
    if(!app.ai.commandHost)return;auto& state=*app.ai.commandHost;
    if(app.ai.commands.workspaceTask()) {
        std::vector<std::string> closed;
        for(const auto& binding:app.ai.commands.documentBindings()) {
            bool open=false;for(const auto& view:app.session.workspaces)if(view->editDocument==binding.second.document)open=true;
            if(!open)closed.push_back(binding.first);
        }
        for(const auto& id:closed)app.ai.commands.detachDocument(id);
    }
    for(const auto& entry:state.jobs) {
        auto job=entry.second;
        if(!job->done&&job->kind=="workspace") {
            if(auto* view=workspaceById(app,job->workspace))if(view->workspaceReady){
                if(view->editDocument->hasDocument() && job->turn==app.ai.turnId && view->editDocument!=app.ai.target)
                    app.ai.commands.attachDocument(view->editDocument,{},view->prefabRoot);
                std::lock_guard<std::mutex> lock(job->mutex);job->result={{"ok",true},{"workspaceId",view->workspaceId},{"documentId",view->editDocument->hasDocument()?ordered_json(view->editDocument->identity()):ordered_json()},{"revision",view->editDocument->revision}};job->done=true;
            }
        }
        if(!job->done&&job->kind=="index"&&!app.jobs.rebuild->running) {
            std::lock_guard<std::mutex> lock(job->mutex);std::lock_guard<std::mutex> source(app.jobs.rebuild->m);job->result={{"ok",bool(app.jobs.rebuild->ok)},{"message",app.jobs.rebuild->msg},{"path",app.jobs.rebuild->output}};job->done=true;
        }
        if(job->done&&!job->notified){job->notified=true;
            if(job->kind=="atlas"){atlas::setExternalBusy(false);if(auto* view=workspaceById(app,job->workspace))invalidateResourcePreviews(app,*view,true);}
            if(job->turn==app.ai.turnId&&app.ai.active) {
                std::lock_guard<std::mutex> lock(job->mutex);const bool ok=job->result.value("ok",false);
                std::string message=std::string("后台任务")+(ok?"已完成":"失败");
                for(const auto key:{"message","path","binary_path","output_dir"})if(job->result.contains(key)&&job->result[key].is_string())message+="\n"+job->result[key].get<std::string>();
                if(!ok&&job->result.contains("error"))message+="\n"+(job->result["error"].is_string()?job->result["error"].get<std::string>():job->result["error"].dump());
                if(job->result.contains("outputs")&&job->result["outputs"].is_array()) {size_t count=0;for(const auto& output:job->result["outputs"])if(output.is_string()&&count++<8)message+="\n"+output.get<std::string>();if(count>8)message+="\n共 "+std::to_string(count)+" 个输出文件";}
                aiMessage(app,*app.ai.active,ok?"状态":"错误",message);
            }
        }
    }
    if(state.closeRequested&&!app.ai.active){state.closeRequested=false;app.platform.closeRequested=true;}
}
void stopCommandHost(Application& app) {if(app.ai.commandHost){app.ai.commandHost->closeRequested=false;for(const auto& entry:app.ai.commandHost->jobs)if(entry.second->turn==app.ai.turnId&&entry.second->cancellable&&!entry.second->done)entry.second->cancel=true;}}
void commandHostAnswer(Application& app,const std::string& answer) {
    if(!commandHostActive(app))return;auto& state=*app.ai.commandHost;
    const bool denied=answer.find("取消")!=std::string::npos||answer.find("不允许")!=std::string::npos||answer.find("不要")!=std::string::npos||answer=="no";
    if(!denied){state.prompt+="\n"+answer;readUserPaths(state,answer);}
    const bool allowed=answer=="允许本次操作"||answer=="允许"||answer=="确认"||answer=="同意"||answer=="yes";
    if(!state.pending.is_null()&&allowed) {
        state.confirmed.insert(fingerprint(state.pending));const auto& p=state.pending.at("parameters");
        for(const auto key:{"path","output"})if(p.contains(key)&&!p[key].get<std::string>().empty()) {const auto raw=p[key].get<std::string>();std::error_code ec;grantPath(state,raw,fs::is_directory(u8path(raw),ec)||state.pending["command"]=="export.slices"||state.pending["command"]=="export.node");}
        if(p.contains("inputs"))for(const auto& value:p["inputs"]){const auto raw=value.get<std::string>();std::error_code ec;grantPath(state,raw,fs::is_directory(u8path(raw),ec));}
    }
    state.pending=ordered_json();
}
}
