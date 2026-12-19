// All edits use document property descriptors, including aliases and virtual transforms.
void Inspector::drawMulti(EditDocument& document, const std::vector<int>& selection) {
    auto& batch = multi_;
    auto loadInput = [&] {
        const auto& field = batch.fields[batch.current];
        batch.input = field.mixed ? "" : scalarText(field.value);
        batch.input.resize(batch.input.size() + 128, '\0');
        batch.touched = false;
    };
    if (batch.document != &document || batch.revision != document.revision || batch.nodes != selection) {
        const bool same = batch.document == &document && batch.nodes == selection;
        std::string lastSection, lastPath;
        bool lastMode = false;
        if (same && !batch.fields.empty()) {
            lastSection = batch.fields[batch.current].section;
            lastPath = batch.fields[batch.current].path;
            lastMode = batch.fields[batch.current].richSize;
        }
        if (same && batch.touched) error = "文档已更新，请核对后重新输入";
        else error.clear();
        batch = {};
        batch.document = &document;
        batch.revision = document.revision;
        batch.nodes = selection;
        using Slot = std::pair<std::string, unsigned>;
        std::map<Slot, std::vector<int>> groups;
        for (int node : selection) {
            if (!document.validObject(node) || !isNode(document.doc.arr[node])) break;
            groups[{"Node", 0}].push_back(node);
            std::map<std::string, unsigned> counts;
            for (const auto& ref : pr::member(document.doc.arr[node], "_components")) {
                const int id = refId(ref);
                if (!document.validObject(id)) continue;
                const auto type = objectType(document.doc.arr[id]);
                groups[{type, counts[type]++}].push_back(id);
            }
        }
        for (const auto& [slot, owners] : groups) {
            if (owners.size() != selection.size()) continue;
            const bool nodes = slot.first == "Node";
            const auto section = slot.first + (slot.second ? " #" + std::to_string(slot.second + 1) : "");
            std::map<std::string, std::vector<Property>> shared;
            for (int id : owners) {
                auto props = document.listProperties(id, PropertyList::Inspector);
                props.push_back(document.describeProperty(id, nodes ? "_active" : "_enabled"));
                if (nodes) props.push_back(document.describeProperty(id, "_name"));
                std::set<std::string> seen;
                for (auto& prop : props) {
                    if (prop.readOnly || !seen.insert(prop.name).second ||
                        !layoutPropertyVisible(document.doc.arr[id], prop, isDx_) ||
                        dxLabelManualFontLocked(id, "/" + prop.key)) continue;
                    shared[prop.name].push_back(std::move(prop));
                }
            }
            for (const auto& [name, props] : shared) {
                if (props.size() != owners.size()) continue;
                const auto& prop = props.front();
                std::vector<int> targets = owners;
                if (isDx_ && slot.first == "cc.Toggle") for (auto& id : targets) {
                    if (name == "labelTransTarget" || dxtoggle::fontField(name)) id = dxtoggle::labelOwner(document.doc.arr,id);
                    if (name == dxtoggle::effectsEnabled || dxtoggle::effectField(name)) id = dxtoggle::effectOwner(document.doc.arr,id);
                }
                std::vector<ordered_json> values;
                for (size_t i=0; i<targets.size(); ++i)
                    values.push_back(propertyValue(document.doc.arr[targets[i]], props[i]));
                auto add = [&](std::string suffix, std::string caption, bool richSize = false) {
                    CommonField f;
                    f.section = section; f.label = std::move(caption); f.owners = targets;
                    f.path = "/" + token(prop.key) + suffix; f.richSize = richSize;
                    f.choices = suffix.empty() ? prop.enums : ordered_json{};
                    if (richSize) f.choices = {{"自然尺寸", 0}, {"固定宽度、自动高度", 3}};
                    for (size_t i=0; i<values.size(); ++i) {
                        const auto& v = values[i];
                        ordered_json::json_pointer nested(suffix);
                        if (!v.contains(nested)) return;
                        auto current = v.at(nested);
                        if (richSize) current = pr::numOr(current, 0) > 0 ? 3 : 0;
                        if (i == 0) f.value = current;
                        else {
                            if (!(f.value.is_number() && current.is_number()) && f.value.type() != current.type() &&
                                !(prop.type.rfind("cc.",0)==0 && (f.value.is_null() || current.is_null()))) return;
                            f.mixed |= f.value != current;
                        }
                    }
                    if (f.richSize) f.label = "尺寸模式";
                    batch.fields.push_back(std::move(f));
                };
                const auto& first = values.front();
                if (first.is_array()) {
                    // Internal Lua/event objects belong to the individual component.
                    // Keep their ownership while allowing edits to common scalar or asset slots.
                    if (!isValueObjectType(prop.type)) for (size_t i = 0; i < first.size(); ++i) {
                        if (first[i].is_primitive() || first[i].contains("__uuid__"))
                            add("/" + std::to_string(i), prop.label + " [" + std::to_string(i) + "]");
                    }
                } else if (first.is_object() && first.contains("__type__")) {
                    for (auto it=first.begin(); it!=first.end(); ++it)
                        if (it.key()!="__type__" && it.value().is_primitive())
                            add("/"+token(it.key()), prop.label+" / "+it.key());
                } else {
                    add("", prop.label);
                    if (isDx_ && slot.first == "cc.RichText" && name == "maxWidth") add("", "", true);
                }
            }
        }
        for (size_t i=0; i<batch.fields.size(); ++i)
            if (batch.fields[i].section == lastSection && batch.fields[i].path == lastPath && batch.fields[i].richSize == lastMode) batch.current = int(i);
        if (!batch.fields.empty()) loadInput();
    }
    ImGui::Text("批量修改 %zu 个节点", selection.size());
    if (batch.fields.empty()) { ImGui::TextDisabled("没有共同可编辑的属性"); return; }
    const auto caption = [](const CommonField& f) { return f.section + " / " + f.label; };
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##common-field", caption(batch.fields[batch.current]).c_str())) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##filter", "搜索组件或属性", batch.filter, sizeof(batch.filter));
        record("multi-filter");
        const auto needle = lower(batch.filter);
        for (int i=0; i<int(batch.fields.size()); ++i) {
            const auto& candidate = batch.fields[i];
            if (!needle.empty() && lower(caption(candidate)+" "+candidate.path).find(needle)==std::string::npos) continue;
            ImGui::PushID(i);
            const auto& f = batch.fields[i];
            if (ImGui::Selectable(caption(f).c_str(), i==batch.current)) {
                batch.current=i; loadInput(); error.clear();
            }
            record("multi-option:"+f.section+":"+f.path+(f.richSize ? ":mode" : ""));
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    record("multi-field");
    const auto& field = batch.fields[batch.current];
    ImGui::PushID(batch.current);
    if (field.mixed) ImGui::TextDisabled("所选节点的值不同");
    const bool choice = field.choices.is_object() || field.value.is_boolean();
    if (choice) {
        auto options = field.choices;
        if (field.value.is_boolean()) options = {{"启用", true},{"关闭", false}};
        std::string shown = "选择新值";
        for (auto it=options.begin(); it!=options.end(); ++it)
            if (it->dump()==batch.input.c_str()) shown=it.key();
        if (ImGui::BeginCombo("##common-value",shown.c_str())) {
            for (auto it=options.begin(); it!=options.end(); ++it) {
                if (ImGui::Selectable(it.key().c_str(), shown==it.key())) {
                    batch.input=it->dump(); batch.touched=true;
                }
                record("multi-choice:"+it->dump());
            }
            ImGui::EndCombo();
        }
    } else {
        ImGui::SetNextItemWidth(-1);
        const char* hint = field.value.is_null() || field.value.is_object()
            ? "引用格式：{\"__id__\": 1}、{\"__uuid__\": \"…\"} 或 null" : "输入新值";
        if (ImGui::InputTextWithHint("##common-value", hint, batch.input.data(), batch.input.size(),
                ImGuiInputTextFlags_CallbackResize, resizeBuffer, &batch.input)) batch.touched=true;
    }
    record("multi-value");
    ImGui::BeginDisabled(!batch.touched);
    if (ImGui::Button("应用到所选节点")) {
        const std::string input(batch.input.c_str());
        auto value = field.value.is_string() && !choice ? ordered_json(input) : ordered_json::parse(input,nullptr,false);
        error.clear();
        if (value.is_discarded()) error = "输入格式无效";
        else if (field.richSize && value == 3) {
            for (int i=0; i<int(batch.fields.size()); ++i) {
                const auto& width = batch.fields[i];
                if (width.section==field.section && width.path==field.path && !width.richSize) {
                    batch.current=i; loadInput(); break;
                }
            }
            error = "请填写大于 0 的固定宽度，然后应用。";
        } else {
            error = document.applyAtomic([&](EditDocument& next) -> std::string {
                for (int id : field.owners) {
                    const Action action{id, field.path, value};
                    auto result = validateStateFont(next, action);
                    if (result.empty()) {
                        const bool retarget = retargetDxWidget && isDx_ && field.section.rfind("cc.Widget", 0) == 0 &&
                            next.describeProperty(id, field.path.substr(1)).name == "target";
                        result = retarget ? retargetDxWidget(next, id, field.path, value) : next.set(id, field.path, value);
                    }
                    if (result.empty()) result = syncSpriteSize(next, action);
                    if (!result.empty()) return objectType(next.doc.arr[id]) + " #" + std::to_string(id) + "：" + result;
                }
                return {};
            });
            if (error.empty()) batch.touched=false;
        }
    }
    record("multi-apply");
    ImGui::EndDisabled();
    if (!error.empty()) ImGui::TextWrapped("%s",error.c_str());
    ImGui::PopID();
}
