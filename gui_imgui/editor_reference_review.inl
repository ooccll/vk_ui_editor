// Included inside editor_ai_controller.cpp's editor namespace. Uses an independent
// GPU target: never toggles reference nodes, the user's display texture or selection.
static std::string aiReviewStamp(Application& app,const std::string& document) {
    auto* v=aiViewForArgs(app,{{"documentId",document}});
    if(!v||!v->editDocument||v->preview.previewInvalidated)return {};
    ordered_json refs=aiReferenceNodes(*v);
    for(auto& r:refs){const auto* n=tempReference(*v,r["id"]);r["imageIdentity"]=uint64_t(reinterpret_cast<uintptr_t>(n->image.get()));}
    return ordered_json{{"document",document},{"revision",v->editDocument->revision},{"frame",v->preview.frameSerial},
        {"resources",pr::AssetIndex::cacheGeneration()},{"references",refs}}.dump();
}
static bool aiReviewDescendant(pr::Node* n,int ancestor) {
    for(;n;n=n->parent)if(n->idx==ancestor)return true;return false;
}
static ordered_json aiReviewRect(const WorkspaceState& v,int id) {
    auto i=v.preview.lastNodeRects.find(id);
    if(i==v.preview.lastNodeRects.end())throw std::runtime_error("目标没有可复核的渲染范围");
    // lastNodeRects deliberately includes the renderer's padding. It affects
    // coverage only, never the crop coordinate origin or the output dimensions.
    const auto& r=i->second;int l=std::max(0,r.x0),t=std::max(0,r.y0);
    int right=std::min(v.preview.previewRenderOptions.canvasWidth,r.x1+1);
    int bottom=std::min(v.preview.previewRenderOptions.canvasHeight,r.y1+1);
    if(right<=l||bottom<=t)throw std::runtime_error("目标不在画布可见范围，无法完成局部复核");
    return {{"left",l},{"top",t},{"width",right-l},{"height",bottom-t}};
}
static bool aiReviewCovered(const ordered_json& target,const ordered_json& captures) {
    const int l=target["left"],t=target["top"],r=l+target["width"].get<int>(),b=t+target["height"].get<int>();
    std::vector<std::array<int,4>> remaining{{l,t,r,b}};
    for(const auto& capture:captures) {
        const auto& c=capture["rect"];int x=c["left"],y=c["top"],right=x+c["width"].get<int>(),bottom=y+c["height"].get<int>();
        std::vector<std::array<int,4>> next;
        for(auto a:remaining) {
            int x0=std::max(a[0],x),y0=std::max(a[1],y),x1=std::min(a[2],right),y1=std::min(a[3],bottom);
            if(x1<=x0||y1<=y0){next.push_back(a);continue;}
            if(a[1]<y0)next.push_back({a[0],a[1],a[2],y0});
            if(y1<a[3])next.push_back({a[0],y1,a[2],a[3]});
            if(a[0]<x0)next.push_back({a[0],y0,x0,y1});
            if(x1<a[2])next.push_back({x1,y0,a[2],y1});
        }
        remaining=std::move(next);if(remaining.empty())return true;
    }
    return false;
}
static ordered_json aiReviewHost(Application& app,const ordered_json& args) {
    auto* v=aiViewForArgs(app,args);if(!v||!v->editDocument)throw std::runtime_error("复核文档已关闭");
    auto& doc=*v->editDocument;
    if(!v->preview.previewTree||v->preview.renderedRevision!=doc.revision||v->preview.previewInvalidated)
        if(!renderPrefab(app,*v,v->currentAbs,true))throw std::runtime_error("最新布局渲染失败");
    auto& tree=*v->preview.previewTree;
    if(v->preview.noText||!v->preview.sprites)return ordered_json{{"ok",false},{"error",{{"code","reference_review_unavailable"},{"message","文字或图片图层已关闭，不能将不完整画面判断为已对齐"}}}};
    auto failure=[](const char* message){return ordered_json{{"ok",false},{"error",{{"code","reference_review_incomplete"},{"message",message}}}};};
    auto resolve=[&](const ordered_json& ref){return aiResolveNode(*v,ref);};
    const auto action=args.at("action").get<std::string>();
    if(action=="register") {
        const auto& p=args.at("parameters");
        auto describe=[&](const ordered_json& object,const std::string& reason){
            int id=object.value("id",-1);auto n=ordered_json{{"object",object},{"reason",reason}};
            if(doc.validObject(id)){n["name"]=doc.doc.arr[id].value("_name",std::string());n["path"]=nodePath(doc.doc.arr,id);}
            return n;
        };
        int reference=-1,scope=-1;
        for(const char* field:{"reference","scope"}) {
            try{const int id=resolve(p.at(field));if(std::string(field)=="reference")reference=id;else scope=id;}
            catch(const std::exception& e){auto r=failure("登记引用失效，请重新读取节点引用");r["error"]["details"]={{"field",field},{"nodes",ordered_json::array({describe(p.at(field),e.what())})}};return r;}
        }
        if(reference>=0||scope<0){auto r=failure("reference 必须是临时参考图，scope 必须是预制节点");r["error"]["details"]={{"reference",p["reference"]},{"scope",p["scope"]}};return r;}
        const auto* ref=tempReference(*v,reference);if(!ref||!ref->image||ref->image->empty()){auto r=failure("参考图原图不可用");r["error"]["details"]={{"field","reference"},{"object",p["reference"]}};return r;}
        std::set<int> all,assigned;auto excluded=ordered_json::array();
        for(const auto& e:tree.byIdx)if(e.first>=0&&aiReviewDescendant(e.second,scope)&&prefab_ai::validation::hasOwnVisual(doc,e.first)) {
            try{aiReviewRect(*v,e.first);all.insert(e.first);}catch(...){excluded.push_back({{"id",e.first},{"reason","outsideCanvasOrUnrendered"}});}
        }
        if(all.empty()){auto r=failure("scope 内没有可见的复核目标");r["error"]["details"]={{"field","scope"},{"nodes",ordered_json::array({describe(p["scope"],"no_visible_content")})}};return r;}
        auto groups=ordered_json::array(),errors=ordered_json::array();std::set<std::string> keys;
        size_t index=0;
        for(const auto& spec:p.at("groups")) {
            const auto key=spec.at("key").get<std::string>();auto nodes=ordered_json::array();std::set<int> members;bool invalid=false;
            auto issue=[&](const char* reason,const char* hint){errors.push_back({{"index",index},{"group",key},{"reason",reason},{"nodes",nodes},{"hint",hint}});invalid=true;};
            for(const auto& object:spec.at("nodes")) {
                try {
                    int id=resolve(object);
                    if(id<0||!tree.byIdx.count(id)||!aiReviewDescendant(tree.byIdx.at(id),scope)){nodes.push_back(describe(object,"outside_scope"));invalid=true;continue;}
                    size_t count=0;for(int candidate:all)if(aiReviewDescendant(tree.byIdx.at(candidate),id)){members.insert(candidate);++count;}
                    const auto reason=count?"reviewable":!prefab_ai::validation::active(doc,id)?"inactive_in_hierarchy":
                        !prefab_ai::validation::hasVisual(doc,id)?"no_visual_content":"outside_canvas_or_unrendered";
                    nodes.push_back(describe(object,reason));
                }catch(const std::exception& e){nodes.push_back(describe(object,"invalid_reference"));nodes.back()["message"]=e.what();invalid=true;}
            }
            if(invalid)issue("invalid_group_target","按节点原因修正引用或 scope，不要删除实际需要对齐的可见目标。");
            if(key.empty()||!keys.insert(key).second)issue("invalid_group_key","区域 key 必须非空且唯一。");
            std::set<std::string> checks;for(const auto& c:spec["checks"])checks.insert(c.get<std::string>());
            if(checks.size()!=spec["checks"].size())issue("duplicate_checks","移除重复检查项。");
            if(members.empty())issue("no_visible_targets","该组只有隐藏/无可见内容的节点；移除此空组或选择实际可见目标后重新登记。");
            else if(checks.count("spacing")&&members.size()<2)issue("spacing_requires_pair","间距检查需要两个可见目标；补齐关系两端或去掉该组的 spacing 检查，不要遗漏已有可见目标。");
            ++index;if(invalid)continue;
            auto g=spec;g["members"]=ordered_json::array();std::set<int> layoutNodes;
            int l=INT_MAX,t=INT_MAX,r=0,b=0;
            for(int id:members) {
                assigned.insert(id);g["members"].push_back({{"id",id},{"token",doc.objectToken(id)}});
                std::set<int> seen;for(int n=id;doc.validObject(n)&&seen.insert(n).second;n=parentNodeId(doc.doc.arr,n))layoutNodes.insert(n);
                auto rect=aiReviewRect(*v,id);l=std::min(l,rect["left"].get<int>());t=std::min(t,rect["top"].get<int>());
                r=std::max(r,rect["left"].get<int>()+rect["width"].get<int>());b=std::max(b,rect["top"].get<int>()+rect["height"].get<int>());
            }
            g["layoutNodes"]=ordered_json::array();for(int id:layoutNodes)g["layoutNodes"].push_back({{"id",id},{"token",doc.objectToken(id)}});
            g["initialRect"]={{"left",l},{"top",t},{"width",r-l},{"height",b-t}};groups.push_back(g);
        }
        auto missing=ordered_json::array();for(int id:all)if(!assigned.count(id))missing.push_back({{"id",id},{"token",doc.objectToken(id)},{"name",doc.doc.arr[id].value("_name","")}});
        if(!errors.empty()||!missing.empty()) {
            const std::string message=errors.empty()?"复核区域未覆盖 scope 中全部可见内容":"复核分组 ["+errors[0]["group"].get<std::string>()+"] 无效；修正 error.details.groups 后重试";
            auto result=failure(message.c_str());result["missing"]=missing;
            result["error"]["details"]={{"groups",errors},{"missingVisibleNodes",missing},{"registrationPending",true},
                {"hint","本次没有登记成功，也不能修改预制。修正分组后用新 requestId 重试，确认 ok=true 和 reviewId 再读取 layoutNodes 并编辑。"}};
            return result;
        }
        return {{"ok",true},{"reference",p["reference"]},{"scope",p["scope"]},{"groups",groups},{"excluded",excluded},{"tolerancePx",0}};
    }
    const auto& registration=args.at("registration");int reference=resolve(registration.at("reference"));
    const auto* stored=tempReference(*v,reference);
    if(!stored||!stored->image||stored->image->empty()||!tree.byIdx.count(reference))return failure("参考图已失效");
    const auto& group=args.at("group");auto targets=ordered_json::array();
    for(const auto& ref:group.at("members")){
        int id=resolve(ref);bool text=prefab_ai::validation::component(doc,id,"cc.Label")>=0||prefab_ai::validation::component(doc,id,"cc.RichText")>=0;
        targets.push_back({{"object",ref},{"rect",aiReviewRect(*v,id)},{"textDetailRequired",text},{"minimumZoom",text?4:1}});
    }
    if(action=="coverage") {
        for(const auto& target:targets)if(!aiReviewCovered(target["rect"],args["captures"]))return failure("局部图没有完整覆盖区域目标；补拍遗漏部分后提交全部 evidenceIds");
        auto missing=ordered_json::array();
        for(const auto& target:targets)if(target.value("textDetailRequired",false)) {
            auto focused=ordered_json::array();const auto& bounds=target["rect"];
            for(const auto& c:args["captures"])if(c.value("zoom",1)>=4&&
                c["rect"]["width"].get<int>()<=bounds["width"].get<int>()+64&&
                c["rect"]["height"].get<int>()<=bounds["height"].get<int>()+64)focused.push_back(c);
            if(!aiReviewCovered(bounds,focused))missing.push_back(target);
        }
        if(!missing.empty()){auto r=failure("文字需4倍最近邻的紧凑局部图复核；使用 targets 指定下列节点，zoom=4，或拆分 rect。整组大图不能替代文字细节检查。");r["missingTextDetails"]=missing;return r;}
        return {{"ok",true}};
    }
    const auto& p=args.at("parameters");ordered_json rect;auto cropTargets=targets;
    if(p.contains("targets")) {
        cropTargets=ordered_json::array();
        for(const auto& ref:p["targets"]){int id=resolve(ref);bool member=false;for(const auto& target:targets)if(target["object"]["id"]==id){cropTargets.push_back(target);member=true;break;}
            if(!member)return failure("targets 只能选择已登记组内的视觉节点");}
    }
    if(p.contains("rect"))rect=p["rect"];
    else {
        auto initial=p.contains("targets")?cropTargets.at(0).at("rect"):group["initialRect"];int l=initial["left"],t=initial["top"],r=l+initial["width"].get<int>(),b=t+initial["height"].get<int>();
        for(const auto& target:cropTargets){auto c=target["rect"];l=std::min(l,c["left"].get<int>());t=std::min(t,c["top"].get<int>());r=std::max(r,c["left"].get<int>()+c["width"].get<int>());b=std::max(b,c["top"].get<int>()+c["height"].get<int>());}
        l=std::max(0,l-16);t=std::max(0,t-16);r=std::min(v->preview.previewRenderOptions.canvasWidth,r+16);b=std::min(v->preview.previewRenderOptions.canvasHeight,b+16);
        rect={{"left",l},{"top",t},{"width",r-l},{"height",b-t}};
    }
    const int l=rect["left"],t=rect["top"],w=rect["width"],h=rect["height"],zoom=p.value("zoom",1);
    if(l<0||t<0||w<1||h<1||int64_t(l)+w>v->preview.previewRenderOptions.canvasWidth||int64_t(t)+h>v->preview.previewRenderOptions.canvasHeight||w*zoom>2048||h*zoom>2048)
        return failure("局部矩形超出画布或放大后超过单边2048；请使用文档坐标拆分区域");
    if(!app.platform.device||!v->preview.visualProbeIndex||!v->preview.visualProbeAtlas)return failure("离屏渲染资源不可用");
    auto options=v->preview.previewRenderOptions;options.scale=1;options.dynamicOverlay=false;options.showBackground=false;options.showReferenceImages=false;
    GpuPreview renderer(app.platform.device,app.platform.context);GpuPreview::View view{double(l),double(t),double(w),double(h),1};
    pr::RenderStats stats;std::string error;pr::Image actual,expected;
    if(!renderer.render(tree.root,*v->preview.visualProbeIndex,*v->preview.visualProbeAtlas,options,stats,error,&view)||!renderer.readback(actual,error,true))throw std::runtime_error(error);
    if(stats.missingSpriteFrames)return failure("界面存在缺失图片资源，不能完成参考图复核");
    for(const auto& diagnostic:stats.diagnostics)if(diagnostic.level=="error"||diagnostic.code=="font-unresolved")return failure("界面渲染存在资源或字体错误，不能完成复核");
    if(actual.width!=w||actual.height!=h)return failure("离屏图像尺寸与文档区域不一致");
    pr::Node ref=*tree.byIdx.at(reference);ref.parent=nullptr;ref.children.clear();ref.opacity=255;ref.active=true;ref.colorR=ref.colorG=ref.colorB=255;
    options.showReferenceImages=true;options.showText=false;options.hiddenNodes.clear();options.forcedVisibleNodes.clear();options.sfxEnabled=false;
    if(!renderer.render(&ref,*v->preview.visualProbeIndex,*v->preview.visualProbeAtlas,options,stats,error,&view)||!renderer.readback(expected,error,true))throw std::runtime_error(error);
    if(expected.width!=w||expected.height!=h)return failure("参考局部图尺寸不一致");
    auto encode=[&](const pr::Image& source){
        pr::Image enlarged;if(zoom>1){enlarged=pr::Image(w*zoom,h*zoom);for(int y=0;y<enlarged.height;++y)for(int x=0;x<enlarged.width;++x)std::copy_n(source.at(x/zoom,y/zoom),4,enlarged.at(x,y));}
        std::string png;if(!pr::encodePngRgba(zoom>1?enlarged:source,png,error))throw std::runtime_error(error);
        if(png.size()>kAiImagePayloadBudget)throw std::runtime_error("局部图超过4 MiB，请拆分区域；不会缩小图像");return aiImageBlock(png);
    };
    return {{"ok",true},{"rect",rect},{"zoom",zoom},{"coordinateSpace","canvas-top-left-y-down"},
        {"revision",doc.revision},{"renderedRevision",v->preview.renderedRevision},{"frameSerial",v->preview.frameSerial},
        {"targets",targets},{"referenceMapping",{{"sourceWidth",stored->image->width},{"sourceHeight",stored->image->height},
            {"worldAnchor",{ref.worldAnchorX,ref.worldAnchorY}},{"linear",{ref.linA,ref.linB,ref.linC,ref.linD}},
            {"localSize",{ref.width,ref.height}},{"anchor",{ref.anchorX,ref.anchorY}},{"canvasHeight",options.canvasHeight}}},
        {"content",ordered_json::array({{{"type","text"},{"text","界面局部图（不含参考图）"}},encode(actual),
            {{"type","text"},{"text","同坐标同尺度参考图局部；目标零位置偏差，不能把抗锯齿差异解释成位移"}},encode(expected)})}};
}
