void Inspector::drawPolygonField(int id, const Property& p) {
    const auto key=fieldId(id,"/"+p.key);
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    ImGui::TextUnformatted("Polygon Area"); record(key+":label"); propertyLabels[key+":label"]="Polygon Area";
    ImGui::TableSetColumnIndex(1);
    const auto& o=document_->doc.arr[id];
    drawScalar(id,"/"+p.key,p,propertyValue(o,p));
    if (propertyValue(o,p)!=true) return;
    ImGui::SameLine();
    ImGui::PushID(key.c_str());
    const auto raw=o.value("buttonHitPolygon",std::string{});
    if (ImGui::Button(raw.empty() ? "未设置" : "编辑")) {
        polygon_={};
        polygon_.requested=true; polygon_.document=document_; polygon_.id=id; polygon_.token=document_->objectToken(id);
        polygon_.original=raw;
        try {
            polygon_.points=polygon::read(raw);
            if (!raw.empty()) {
                const auto saved=ordered_json::parse(raw);
                polygon_.edited=saved.size()!=polygon_.points.size() ||
                    std::any_of(polygon_.points.begin(),polygon_.points.end(),[](polygon::Point p) {
                        return std::round(p.x*100)/100!=p.x || std::round(p.y*100)/100!=p.y;
                    });
            }
        }
        catch (const std::exception& ex) { polygon_.error=ex.what(); }
        const int node=nodeOfComponent(document_->doc.arr,id);
        if (captureButtonImage) polygon_.image=captureButtonImage(node,polygon_.size,polygon_.imageError);
    }
    record(key+":edit");
    ImGui::PopID();
}

void Inspector::polygonEditor() {
    auto& state=polygon_;
    if (state.requested) { ImGui::OpenPopup("按钮点击轮廓"); state.requested=false; }
    if (state.id<0) return;
    ImGui::SetNextWindowSize(ImVec2(660*scale_,540*scale_),ImGuiCond_Appearing);
    bool visible=true;
    if (!ImGui::BeginPopupModal("按钮点击轮廓",&visible,ImGuiWindowFlags_NoSavedSettings)) { state.id=-1; return; }
    const int id=state.id;
    const bool valid=document_==state.document && document_->validObject(id) && document_->objectToken(id)==state.token &&
        nodeOfComponent(document_->doc.arr,id)==drawnNode_ && document_->doc.arr[id].value("buttonHitPolygonEnabled",false);
    if (!valid) { state.id=-1; ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return; }
    ImGui::TextUnformatted("左键加点或拖动顶点，右键删除顶点。");
    ImGui::SameLine(); ImGui::TextDisabled("%zu / %zu",state.points.size(),polygon::maxPoints);
    const auto available=ImGui::GetContentRegionAvail();
    const float width=std::max(1.f,available.x), height=std::max(32.f,available.y-7*ImGui::GetFrameHeightWithSpacing());
    const bool hasSize=state.size.x>0 && state.size.y>0;
    const float fit=hasSize ? std::min(width/state.size.x,height/state.size.y) : 1.f;
    const ImVec2 size=hasSize ? ImVec2(std::max(1.f,state.size.x*fit),std::max(1.f,state.size.y*fit)) : ImVec2(width,height);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+(width-size.x)*0.5f);
    const ImVec2 tl=ImGui::GetCursorScreenPos(),br(tl.x+size.x,tl.y+size.y);
    ImGui::InvisibleButton("##outline",size,ImGuiButtonFlags_MouseButtonLeft|ImGuiButtonFlags_MouseButtonRight);
    record("polygon:canvas");
    auto* draw=ImGui::GetWindowDrawList();
    draw->AddRectFilled(tl,br,IM_COL32(39,43,49,255));
    if (state.image) draw->AddImage(reinterpret_cast<ImTextureID>(state.image.get()),tl,br);
    draw->AddRect(tl,br,IM_COL32(140,145,154,255));
    const auto pixel=[&](polygon::Point p){ return ImVec2(tl.x+float(p.x)*size.x,br.y-float(p.y)*size.y); };
    const auto mouse=ImGui::GetMousePos();
    const polygon::Point current{std::clamp(double((mouse.x-tl.x)/size.x),0.,1.),std::clamp(double((br.y-mouse.y)/size.y),0.,1.)};
    const auto pxPoint=[&](polygon::Point p){ auto pos=pixel(p); return polygon::Point{pos.x,pos.y}; };
    const double radius=7*scale_;
    if (hasSize && ImGui::IsItemHovered() && (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1))) {
        int nearest=-1;
        double best=radius*radius;
        for (size_t i=0;i<state.points.size();++i) {
            const auto p=pxPoint(state.points[i]);
            const auto d=polygon::distanceSquared({mouse.x,mouse.y},p,p);
            if (d<=best) { nearest=int(i); best=d; }
        }
        if (ImGui::IsMouseClicked(1)) {
            if (nearest>=0) { state.points.erase(state.points.begin()+nearest); state.edited=true; state.error.clear(); }
        } else if (nearest>=0) state.drag=nearest;
        else if (state.points.size()<polygon::maxPoints) {
            size_t at=state.points.size();
            for (size_t i=0;i<state.points.size();++i)
                if (polygon::distanceSquared({mouse.x,mouse.y},pxPoint(state.points[i]),pxPoint(state.points[(i+1)%state.points.size()]))<=36*scale_*scale_) {
                    at=i+1; break;
                }
            state.points.insert(state.points.begin()+at,current); state.drag=int(at); state.edited=true; state.error.clear();
        } else state.error="轮廓最多支持 50 个顶点";
    }
    if (state.drag>=0 && ImGui::IsMouseDown(0) && ImGui::IsMouseDragging(0)) {
        state.points[state.drag]=current; state.edited=true; state.error.clear();
    }
    if (!ImGui::IsMouseDown(0)) state.drag=-1;
    for (size_t i=0;i<state.points.size();++i) {
        const auto p=pixel(state.points[i]);
        if (state.points.size()>1) draw->AddLine(p,pixel(state.points[(i+1)%state.points.size()]),IM_COL32(255,188,68,255),2*scale_);
        draw->AddCircleFilled(p,4*scale_,IM_COL32(255,225,138,255));
    }
    ImGui::SetNextItemWidth(std::max(1.f,ImGui::GetContentRegionAvail().x-155*scale_));
    ImGui::InputTextWithHint("##mask","PNG 遮罩路径",state.maskPath,sizeof(state.maskPath)); record("polygon:mask");
    ImGui::SameLine();
    if (ImGui::Button("浏览") && pickButtonMask) {
        const auto path=pickButtonMask(state.maskPath);
        if (!path.empty()) std::snprintf(state.maskPath,sizeof(state.maskPath),"%s",path.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("用遮罩图生成")) {
        pr::Image mask; std::string message;
        if (lower(u8path(state.maskPath).extension().u8string())!=".png") state.error="请选择 PNG 遮罩";
        else if (!pr::decodePng(state.maskPath,mask,message)) state.error=message;
        else try { state.points=polygon::fromMask(mask); state.drag=-1; state.edited=true; state.error.clear(); }
             catch (const std::exception& ex) { state.error=ex.what(); }
    }
    record("polygon:generate");
    const ui::DialogButton buttons[] = {
        {"清除", "polygon:clear"},
        {"应用", "polygon:apply"},
        {"取消", "polygon:cancel"},
    };
    const int clicked = ui::dialogButtons([&](const char* key) { record(key); }, buttons,
                                           {-1, ui::DialogEnterPolicy::Disabled});
    if (clicked == 0) { state.points.clear(); state.edited=true; state.error.clear(); }
    if (clicked == 1) {
        if (document_->doc.arr[id].value("buttonHitPolygon",std::string{})!=state.original)
            state.error="轮廓已在其他位置更改，请重新打开";
        else try {
            if (state.edited) queue(id,"/buttonHitPolygon",polygon::storage(state.points));
            visible=false;
        } catch (const std::exception& ex) { state.error=ex.what(); }
    }
    if (clicked == 2 || ImGui::IsKeyPressed(ImGuiKey_Escape,false)) visible=false;
    if (!state.error.empty()) ImGui::TextWrapped("%s",state.error.c_str());
    if (!state.imageError.empty()) ImGui::TextDisabled("%s",state.imageError.c_str());
    propertyLabels["polygon:error"]=state.error;
    propertyLabels["polygon:points"]=std::to_string(state.points.size());
    propertyLabels["polygon:image"]=state.image ? "ready" : state.imageError;
    if (!visible) { state.id=-1; ImGui::CloseCurrentPopup(); }
    ImGui::EndPopup();
}
