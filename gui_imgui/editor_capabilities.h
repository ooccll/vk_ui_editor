#pragma once
#include "measurement_schema.h"
#include "prefab_cli.h"
#include "node_query.h"

namespace prefab_ai {
// The same descriptors drive discovery and host-side argument validation. No test
// actions, arbitrary scripts or model-supplied command names are dispatched.
inline ordered_json commandObject(ordered_json fields = ordered_json::object(), ordered_json required = ordered_json::array()) {
    return {{"type", "object"}, {"properties", std::move(fields)}, {"required", std::move(required)}, {"additionalProperties", false}};
}
inline const ordered_json& editorCapabilities() {
    static const ordered_json definitions = [] {
        ordered_json out = ordered_json::array();
        const ordered_json text={{"type","string"}}, boolean={{"type","boolean"}}, number={{"type","number"},{"minimum",-1e9},{"maximum",1e9}}, integer={{"type","integer"}};
        const auto ref=commandObject({{"id",{{"type","integer"},{"minimum",-2147483648LL},{"maximum",2147483647}}},{"token",{{"type","integer"},{"minimum",1}}}}, {"id","token"});
        const ordered_json refs={{"type","array"},{"items",ref},{"minItems",1},{"maxItems",256}};
        const ordered_json strings={{"type","array"},{"items",text},{"maxItems",4096}};
        auto choices=[&](std::initializer_list<const char*> values) { auto s=text; s["enum"]=ordered_json::array(); for(auto v:values)s["enum"].push_back(v); return s; };
        auto add=[&](const char* id,const char* category,const char* title,const char* effect,const char* scope,ordered_json fields=ordered_json::object(),ordered_json required=ordered_json::array(),bool core=false) {
            out.push_back({{"command",id},{"category",category},{"title",title},{"effect",effect},{"scope",scope},{"core",core},
                {"inputSchema",commandObject(std::move(fields),std::move(required))},
                {"preconditions",std::string(scope)=="document" ? "Top-level documentId is required, including reads/views, outside parameters; omission only with exactly one valid unfinished bound document. Top-level expectedRevision is also required when effect is neither read nor view; never inferred. Use stable id/token for objects." : "Active workspace/turn; file paths must be in the granted scope"},
                {"result","ok, current document/revision or jobId; errors never indicate success"}});
        };
        add("node.copy_to","nodes","将另一预制的节点完整复制到目标父节点","edit","document",{{"sourceDocumentId",text},{"sourceRevision",integer},{"nodes",refs},{"parent",ref}}, {"sourceDocumentId","sourceRevision","nodes","parent"},true);
        for(auto id:{"copy","cut","duplicate","delete"}) add((std::string("node.")+id).c_str(),"nodes",id,id==std::string("copy")?"clipboard":"edit","document",{{"nodes",refs}},{"nodes"});
        add("node.create","nodes","创建子节点","edit","document",{{"parent",ref},{"name",text}},{"parent"},true);
        add("node.move","nodes","批量移动节点","edit","document",{{"nodes",refs},{"target",ref},{"placement",choices({"before","after","child"})}},{"nodes","target","placement"});
        add("node.step","nodes","节点上移或下移","edit","document",{{"nodes",refs},{"step",{{"type","integer"},{"enum",{-1,1}}}}},{"nodes","step"});
        add("node.paste","nodes","粘贴最近一批或指定历史节点","edit","document",{{"parent",ref},{"entries",strings}},{"parent"});
        add("node.clipboard","nodes","读取或清空节点复制历史","clipboard","workspace",{{"clear",boolean}});
        add("node.select","nodes","选择并定位节点","view","document",{{"nodes",refs},{"reveal",boolean}},{"nodes"});
        add("node.visibility","nodes","设置节点预览显隐","view","document",{{"nodes",refs},{"visible",boolean}},{"nodes","visible"});
        add("node.tree","nodes","搜索、展开或收起节点树","view","document",{{"query",text},{"nodes",refs},{"expanded",boolean},{"all",boolean}});
        const auto reviewChecks=choices({"position","edges","center","spacing"});
        const auto reviewGroup=commandObject({{"key",text},{"nodes",refs},{"checks",{{"type","array"},{"items",reviewChecks},{"minItems",1},{"maxItems",4}}}}, {"key","nodes","checks"});
        add("reference.review.register","reference","修改前登记参考图和复核分组；失败仍待登记并禁止修改，成功返回各组 layoutNodes","read","document",
            {{"reference",ref},{"scope",ref},{"groups",{{"type","array"},{"items",reviewGroup},{"minItems",1},{"maxItems",64}}}}, {"reference","scope","groups"});
        const auto rect=commandObject({{"left",integer},{"top",integer},{"width",{{"type","integer"},{"minimum",1},{"maximum",2048}}},{"height",{{"type","integer"},{"minimum",1},{"maximum",2048}}}}, {"left","top","width","height"});
        add("reference.review.capture","reference","取得同坐标同尺度界面与参考局部图；超限拆分，不缩小","read","document",
            {{"reviewId",text},{"group",text},{"targets",refs},{"rect",rect},{"zoom",{{"type","integer"},{"minimum",1},{"maximum",4}}}}, {"reviewId","group"});
        const ordered_json delta={{"type",ordered_json::array({"number","null"})}};
        const auto deviation=commandObject({{"x",delta},{"y",delta},{"spacing",delta}}, {"x","y","spacing"});
        const auto assessment=commandObject({{"check",reviewChecks},{"verdict",choices({"matched","deviation","unknown"})},{"deviation",deviation},{"basis",text}}, {"check","verdict","deviation","basis"});
        add("reference.review.submit","reference","引用最新局部图逐项判断；已知非零偏差不能通过，未知数值使用null","read","document",
            {{"reviewId",text},{"group",text},{"evidenceIds",{{"type","array"},{"items",text},{"minItems",1},{"maxItems",64}}},
             {"assessments",{{"type","array"},{"items",assessment},{"minItems",1},{"maxItems",4}}}}, {"reviewId","group","evidenceIds","assessments"});
        add("node.query","nodes","组合筛选内存节点并按需批量读取事实与指定属性","read","document");
        out.back()["inputSchema"]=query::schema();
        out.back()["preconditions"]="Read current unsaved memory. Prefer identity discovery, then restricted root/select with detail=compact for task facts. detail defaults to full for compatibility; compact preserves identity, effective position/size/scale/rotation/anchor/bounds/coordinateSpace, axis controller references/parameters/units, property paths/values/types/constraints; omits world matrices, repeated hints and tooltips. Other include groups remain intact. For normal batches omit maxResponseBytes and follow pages; never increase it to fit more nodes. A larger budget is for a narrowed single_node overflow only. Inspect one query page per output, not concatenated large results. maxResponseBytes defaults to16384 (4096..65536), covering escaped MCP text, metadata and verification; nodes are never split. Follow returnedCount/hasMore/nextOffset/pageLimitedBy (none/limit/maxResponseBytes), compare revision/frameSerial across pages and restart after changes. Single-node/metadata excess returns query_response_too_large with field sizes. Compact evidence/verification are summaries; full pending details via prefab_get_context. root scopes an inclusive subtree; select.all AND select.any (if nonempty). include defaults to identity only: layout/components/text/resource/positionControl/layoutSources/bounds/textMetrics. bounds opts into pixel facts; optional bounds.kinds selects control/image/textInk/textVisual/visual, bounds.clips selects unclipped/clipped. Control remains geometric. textMetrics returns actual layout line counts, local font sizes, overflow and pixel clipping. Neither is verification evidence by itself. positionControl includes x/y/width/height configuration controllers without rendering. layoutSources opts into a fresh static-layout capture, with declared/effective/writes/finalSource, current editable source parameters and separate final preview values. Animation/Lua runtime influence is not traced. Size controllers are advisory, not new edit restrictions. properties=[{component?:type,keys:[property keys or aliases]}]. Results are preorder, paged by offset/limit (50, max 200). Compare revision/frameSerial across pages; use new requestId for fresh reads. activeInHierarchy is static activation, not runtime visibility. Returned id/token and property paths can be used directly for editing. Spatial filtering: spatial.reference is rect={left,top,width,height} or node=id/token with optional bounds; candidateBounds selects kind/clip independently of projection. mode=bbox|pixels, pixels requires an explicit candidate pixel kind. Supply relations (inside/contains/intersects/outside, OR) and/or metrics (field,min/max,absolute, AND). Metrics use AABB and candidate-minus-reference orientation; distance=hypot(gap.x,gap.y). orderBy=tree|distance; reference excluded unless includeReference. Pixel candidates default maxCandidates=200, max 1000; budget excess is an error before probes. Check complete and unavailable diagnostics; empty shapes are not contained. Filtering/sorting precede paging. Spatial facts alone are not verification evidence.";
        add("component.copy","components","复制组件","clipboard","document",{{"node",ref},{"component",ref}},{"node","component"});
        add("component.paste","components","粘贴组件并处理引用","edit","document",{{"node",ref},{"entries",{{"type","array"},{"items",integer}}}},{"node"});
        add("component.clipboard","components","读取、删除条目或清空组件复制列表","clipboard","workspace",{{"clear",boolean},{"remove",{{"type","array"},{"items",integer},{"maxItems",256}}}});
        add("component.remove","components","检查或删除组件及依赖组件","edit","document",{{"node",ref},{"component",ref},{"inspect",boolean}},{"node","component"});
        add("property.apply","components","批量修改属性、数组、资源引用和组件","edit","document",{{"operations",{{"type","array"},{"minItems",1},{"maxItems",256},{"items",{{"type","object"}}}}}},{"operations"},true);
        add("document.new","documents","新建空预制","edit","workspace");
        add("document.open","documents","打开预制（使用搜索返回的真实路径）","read","workspace",{{"path",text}},{"path"});
        add("document.save","documents","保存或首次另存预制","file","document",{{"path",text},{"overwrite",boolean}});
        add("document.save_node","documents","另存节点为预制","file","document",{{"node",ref},{"path",text},{"overwrite",boolean}},{"node","path"});
        for(auto id:{"undo","redo"})add((std::string("document.")+id).c_str(),"documents",id,"edit","document");
        add("workspace.list","workspace","读取分页、目录和最近修改","read","workspace");
        add("workspace.new","workspace","新建空白分页","view","workspace");
        add("workspace.activate","workspace","激活分页","view","workspace",{{"id",integer}},{"id"});
        add("workspace.close","workspace","关闭分页；有未保存内容时明确选择保存或放弃","view","workspace",{{"id",integer},{"unsaved",choices({"save","discard","cancel"})},{"path",text}},{"id"});
        add("workspace.reorder","workspace","设置分页顺序","view","workspace",{{"ids",{{"type","array"},{"items",integer},{"minItems",1}}}},{"ids"});
        add("workspace.directory","workspace","切换预制列表根目录","view","workspace",{{"path",text}},{"path"});
        add("search.query","search","按文件名、文字、精灵及结构功能搜索","view","workspace",{{"query",text},{"structure",text},{"function",text}},{"query"});
        add("search.similar","search","查找当前预制的相似界面","view","document");
        add("search.results","search","读取搜索结果和动态 Widget","read","workspace",{{"offset",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",1000}}}});
        add("search.dynamic_open","search","打开动态 Widget","read","document",{{"index",integer}},{"index"});
        add("search.rebuild","search","后台重建索引","file","workspace");
        add("view.get","view","读取画布、显示、布局、选择和辅助线","read","workspace");
        add("view.set","view","设置画布与界面偏好","view","workspace",{{"zoom",{{"type","number"},{"minimum",0.0001},{"maximum",20}}},{"panX",number},{"panY",number},{"fit",boolean},
            {"canvasWidth",{{"type","integer"},{"minimum",1},{"maximum",100000}}},{"canvasHeight",{{"type","integer"},{"minimum",1},{"maximum",100000}}},
            {"ruler",boolean},{"spacing",boolean},{"moveTool",boolean},{"wireframe",boolean},{"names",boolean},{"lua",boolean},{"text",boolean},{"background",boolean},{"sprites",boolean},{"cocosCanvas",boolean},{"centerContent",boolean},
            {"listVisible",boolean},{"nodeVisible",boolean},{"inspectorVisible",boolean},{"inspectorDocked",boolean},{"logVisible",boolean},{"directoryView",boolean},{"listWidth",number},{"nodeWidth",number},{"inspectorWidth",number},{"logHeight",number},
            {"uiScale",{{"type","number"},{"minimum",0.5},{"maximum",3}}},{"language",choices({"en","zh"})},{"revealFile",boolean},{"treeScroll",number},{"treeScrollX",number},{"listScroll",number},{"inspectorScroll",number},{"expandedDirectories",strings}});
        add("guides.set","view","设置或清空辅助线","view","workspace",{{"horizontal",{{"type","array"},{"items",number},{"maxItems",1000}}},{"vertical",{{"type","array"},{"items",number},{"maxItems",1000}}},{"visible",boolean}});
        add("measure.get","view","测量指定的两个节点；省略 a/b 时读取选中与悬停节点的测距","read","document",{{"a",ref},{"b",ref}});
        out.back()["inputSchema"]=prefab_ai::measurementSchema(ref);
        out.back()["preconditions"]="Top-level documentId selects the document; optional workspaceId selects its view. Supply distinct a/b node id/token references, or pairs (1..100) for ordered per-pair success/errors; omit all parameters for selection/hover. aBounds/bBounds select kind=control|image|textInk|textVisual|visual, clip=unclipped|clipped, fallback=none|control. Defaults are control/unclipped/none. control does not support clipped. New semantic.available=false has null metrics; never interpret unavailable as zero. semantic.metrics includes gap x/y, overlap width/height/area, signed B-minus-A center/edge deltas, aOuter/bOuter signed insets (negative means overflow), and relation. Pixel probes use alpha>=32, self only, excluding sibling occlusion. Clipped includes text overflow, ancestor/self masks and document canvas. Legacy a/b preserves control/visual segments and visual fallback, adding named metrics and status. Explicit and batch reads use one latest preview frame without changing selection/playback. Use a new requestId after edits.";
        add("reference.create","view","从文件创建参考图","view","document",{{"parent",ref},{"path",text}},{"parent","path"});
        add("reference.update","view","调整参考图属性或顺序","view","document",{{"object",ref},{"x",number},{"y",number},{"width",{{"type","number"},{"minimum",1},{"maximum",100000}}},{"height",{{"type","number"},{"minimum",1},{"maximum",100000}}},{"opacity",{{"type","number"},{"minimum",0},{"maximum",1}}},{"visible",boolean},{"step",{{"type","integer"},{"enum",{-1,1}}}}},{"object"});
        add("reference.move","view","移动参考图到指定层级","view","document",{{"object",ref},{"target",ref},{"placement",choices({"before","after","child"})}},{"object","target","placement"});
        add("reference.remove","view","删除临时参考图","view","document",{{"object",ref}},{"object"});
        add("animation.list","playback","读取动画片段及播放状态","read","document");
        add("animation.control","playback","播放、停止或定位动画","view","document",{{"clip",text},{"action",choices({"play","stop","seek"})},{"time",{{"type","number"},{"minimum",0}}}},{"clip","action"});
        add("sfx.control","playback","播放、停止、定位或重试特效","view","document",{{"node",ref},{"action",choices({"play","stop","seek","retry"})},{"time",{{"type","number"},{"minimum",0}}}},{"node","action"});
        add("log.read","application","读取当前日志","read","workspace",{{"tail",{{"type","integer"},{"minimum",1},{"maximum",1000000}}}});
        add("log.copy","application","复制全部日志","clipboard","workspace");
        add("clipboard.write","application","复制名称、路径或指定文字","clipboard","workspace",{{"text",text}},{"text"});
        add("application.info","application","读取版本及运行信息","read","workspace");
        add("application.reveal","application","在资源管理器定位文件或目录","view","workspace",{{"path",text}},{"path"});
        add("application.close","application","结束任务后关闭工具（处理未保存内容）","view","workspace");
        add("asset.search","assets","查询图片、字体和资源 UUID","read","workspace",{{"query",text},{"type",text},{"limit",{{"type","integer"},{"minimum",1},{"maximum",100}}}},{"query"});
        add("asset.preview","assets","按 UUID 或原图路径预览图片、字体试样","read","workspace",{{"uuid",text},{"path",text},{"text",text},{"size",{{"type","number"},{"minimum",1},{"maximum",512}}},{"light",boolean}});
        add("asset.nine_slice","assets","读取或应用图片九宫格边距","file","workspace",{{"uuid",text},{"left",{{"type","integer"},{"minimum",0}}},{"right",{{"type","integer"},{"minimum",0}}},{"top",{{"type","integer"},{"minimum",0}}},{"bottom",{{"type","integer"},{"minimum",0}}}},{"uuid"});
        add("export.screenshot","export","导出界面截图","file","document",{{"path",text}},{"path"});
        add("export.node","export","导出节点 PNG 或九宫格拉伸图","file","document",{{"node",ref},{"path",text},{"mode",choices({"raw","stretched_9slice"})}},{"node","path"});
        add("export.slices","export","后台导出全部切图 PNG","file","document",{{"path",text}},{"path"});
        add("export.ccreator","export","保存并后台生成 Ccreator","file","document",{{"path",text},{"overwrite",boolean}});
        add("atlas.list","atlas","分页浏览图集目录与 PNG 文件","read","workspace",{{"path",text},{"recursive",boolean},{"offset",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",2000}}}});
        add("atlas.configuration","atlas","只读查询工具路径、可用输出目录及 installation_required/tool_available 安装状态；实际任务才按需安装","read","workspace",{{"pack",boolean}});
        add("atlas.inspect","atlas","预检打包或转换的输入、输出和已有文件","read","workspace",{{"pack",boolean},{"inputs",strings},{"output",text},{"name",text},{"recursive",boolean}},{"inputs","output"});
        add("atlas.configure","atlas","打开或关闭图集/KTX面板并配置显示","view","workspace",{{"open",boolean},{"pack",boolean},{"path",text},{"grid",boolean},{"thumbnailSize",{{"type","number"},{"minimum",32},{"maximum",512}}},{"previewMode",{{"type","integer"},{"minimum",0},{"maximum",3}}}});
        add("atlas.create","atlas","在 UIAtlas2 新建图集或在 Texture 新建目录","file","workspace",{{"path",text},{"name",text}},{"path","name"});
        add("atlas.import","atlas","导入 PNG 或目录；Texture 目标自动转换 KTX 并补齐 PNG/KTX META，保留已有 UUID，返回后台任务，须查询任务结果确认完成","file","workspace",{{"path",text},{"inputs",strings},{"overwrite",boolean}},{"path","inputs"});
        add("atlas.rename","atlas","重命名图片或资源目录；Texture 同步重命名 KTX 和已有 META","file","workspace",{{"path",text},{"name",text}},{"path","name"});
        add("atlas.delete","atlas","将图片或资源目录移入回收站；Texture 包含关联 KTX 和已有 META","file","workspace",{{"path",text}},{"path"});
        for(auto id:{"pack","ktx"})add((std::string("atlas.")+id).c_str(),"atlas",id,"file","workspace",{{"inputs",strings},{"output",text},{"name",text},{"recursive",boolean},{"overwrite",boolean}},{"inputs","output"});
        add("atlas.refresh","atlas","刷新图集 JSON 与映射表，indexOnly 可仅生成映射表","file","workspace",{{"indexOnly",boolean}});
        return out;
    }();
    return definitions;
}
inline void validateCommandValue(const ordered_json& value,const ordered_json& schema,const std::string& path="parameters") {
    if(schema.contains("oneOf")) {
        int matched=0;for(const auto& variant:schema["oneOf"])try{validateCommandValue(value,variant,path);++matched;}catch(const std::exception&){}
        if(matched!=1)throw std::invalid_argument(path+" 与工具定义的参数结构不匹配");return;
    }
    if(schema.contains("type")&&schema["type"].is_array()) {
        for(const auto& type:schema["type"]){auto choice=schema;choice["type"]=type;try{if(type=="null"&&value.is_null())return;validateCommandValue(value,choice,path);return;}catch(const std::exception&){}}
        throw std::invalid_argument(path+" 类型不在允许值中");
    }
    const auto type=schema.value("type","");
    const bool valid=type.empty() || (type=="null"&&value.is_null()) || (type=="object"&&value.is_object()) || (type=="array"&&value.is_array()) || (type=="string"&&value.is_string()) || (type=="boolean"&&value.is_boolean()) || (type=="integer"&&value.is_number_integer()) || (type=="number"&&value.is_number());
    if(!valid)throw std::invalid_argument(path+" 类型应为 "+type);
    if(schema.contains("enum") && std::find(schema["enum"].begin(),schema["enum"].end(),value)==schema["enum"].end())throw std::invalid_argument(path+" 不在允许值中");
    if(value.is_number()) { const double n=value.get<double>(); if(!std::isfinite(n)||(schema.contains("minimum")&&n<schema["minimum"].get<double>())||(schema.contains("maximum")&&n>schema["maximum"].get<double>()))throw std::invalid_argument(path+" 数值越界"); }
    if(value.is_object()) {
        for(const auto& key:schema.value("required",ordered_json::array()))if(!value.contains(key.get<std::string>()))throw std::invalid_argument(path+" 缺少 "+key.get<std::string>());
        if(schema.contains("properties"))for(auto it=value.begin();it!=value.end();++it) {
            if(!schema["properties"].contains(it.key())) { if(!schema.value("additionalProperties",true))throw std::invalid_argument(path+" 未知参数 "+it.key()); }
            else validateCommandValue(it.value(),schema["properties"][it.key()],path+"."+it.key());
        }
    }
    if(value.is_array()) {
        if(value.size()<schema.value("minItems",size_t(0))||value.size()>schema.value("maxItems",size_t(4096)))throw std::invalid_argument(path+" 数组长度越界");
        if(schema.contains("items"))for(const auto& child:value)validateCommandValue(child,schema["items"],path+"[]");
    }
    if(value.is_string()&&value.get_ref<const std::string&>().size()>1024*1024)throw std::invalid_argument(path+" 文本过长");
}
}
