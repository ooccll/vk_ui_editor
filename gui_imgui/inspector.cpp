#include "inspector.h"
#include "asset_index.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <thread>

namespace inspector {
namespace {
std::string token(const std::string& s) {
    std::string out;
    for (char c : s) { if (c == '~') out += "~0"; else if (c == '/') out += "~1"; else out += c; }
    return out;
}
std::string fieldId(int id, const std::string& path) { return std::to_string(id) + ":" + path; }
std::string lower(std::string s) {
    for (auto& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
std::string displayPath(std::string path) {
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}
std::string assetType(const ordered_json& meta, const fs::path& file) {
    const auto importer = meta.contains("importer") && meta["importer"].is_string() ? meta["importer"].get<std::string>() : "";
    static const std::map<std::string, std::string> types = {{"sprite-frame", "cc.SpriteFrame"},
        {"sprite-atlas", "cc.SpriteAtlas"}, {"texture", "cc.Texture2D"}, {"ttf-font", "cc.TTFFont"},
        {"bitmap-font", "cc.BitmapFont"}, {"material", "cc.Material"}, {"animation-clip", "cc.AnimationClip"},
        {"audio-clip", "cc.AudioClip"}, {"prefab", "cc.Prefab"}, {"json", "cc.JsonAsset"},
        {"text", "cc.TextAsset"}, {"spine", "sp.SkeletonData"}, {"dragonbones", "dragonBones.DragonBonesAsset"},
        {"dragonbones-atlas", "dragonBones.DragonBonesAtlasAsset"}, {"auto-atlas", "cc.SpriteAtlas"},
        {"video-clip", "cc.VideoClip"}, {"texture-cube", "cc.TextureCube"}, {"cube-map", "cc.TextureCube"},
        {"mesh", "cc.Mesh"}, {"effect", "cc.EffectAsset"}, {"tiled-map", "cc.TiledMapAsset"},
        {"particle", "cc.ParticleAsset"}, {"physics-material", "cc.PhysicsMaterial"},
        {"label-atlas", "cc.BitmapFont"}, {"scene", "cc.SceneAsset"}, {"buffer", "cc.BufferAsset"}};
    auto it = types.find(importer);
    if (it != types.end()) return it->second;
    const auto ext = lower(file.extension().u8string());
    if (ext == ".ttf" || ext == ".otf" || ext == ".ttc") return "cc.TTFFont";
    if (ext == ".fnt") return "cc.BitmapFont";
    if (ext == ".mtl" || ext == ".material") return "cc.Material";
    if (ext == ".anim") return "cc.AnimationClip";
    if (ext == ".prefab") return "cc.Prefab";
    if (ext == ".plist") return "cc.SpriteAtlas";
    if (ext == ".png" || ext == ".jpg" || ext == ".jpeg") return "cc.Texture2D";
    if (ext == ".mp3" || ext == ".wav" || ext == ".ogg") return "cc.AudioClip";
    if (ext == ".mp4" || ext == ".webm" || ext == ".mov") return "cc.VideoClip";
    if (ext == ".tmx") return "cc.TiledMapAsset";
    if (ext == ".effect") return "cc.EffectAsset";
    if (ext == ".json") return "cc.JsonAsset";
    return "cc.Asset";
}
bool assetMatches(const std::string& expected, const std::string& actual) {
    return expected.empty() || expected == "Object" || expected == "cc.Asset" || isAssignable(actual, expected) ||
        (expected == "cc.Font" && (actual == "cc.TTFFont" || actual == "cc.BitmapFont"));
}
int resizeBuffer(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize(data->BufSize);
        data->Buf = s->data();
    }
    return 0;
}
std::string scalarText(const ordered_json& v) {
    return v.is_string() ? v.get<std::string>() : v.dump();
}
std::string spriteTexturePath(const pr::AssetIndex& index, const pr::SpriteMeta& meta) {
    std::string path = meta.rawTextureUuid.empty() ? "" : index.resolveTexturePath(meta.rawTextureUuid);
    if (!path.empty()) return path;
    if (meta.plist.empty()) return "";
    const size_t dot = meta.plist.find_last_of('.');
    return (dot == std::string::npos ? meta.plist : meta.plist.substr(0, dot)) + ".png";
}
pr::Image rotateSpritePreview(const pr::Image& src) {
    pr::Image out(src.height, src.width);
    for (int y = 0; y < out.height; ++y) for (int x = 0; x < out.width; ++x) {
        const uint8_t* s = src.at(src.width - 1 - y, x);
        uint8_t* d = out.at(x, y);
        std::memcpy(d, s, 4);
    }
    return out;
}
bool loadSpritePreview(const std::string& prefabPath, const std::string& uuid, pr::Image& out, std::string& error) {
    if (uuid.empty()) { error = "没有选择 SpriteFrame"; return false; }
    const auto index = pr::AssetIndex::forPrefab(prefabPath);
    const auto* meta = index->resolveSpriteFrame(uuid);
    if (meta == nullptr) { error = "找不到 SpriteFrame：" + uuid; return false; }
    const std::string texture = spriteTexturePath(*index, *meta);
    if (texture.empty()) { error = "找不到 SpriteFrame 的源纹理：" + meta->sprite; return false; }
    pr::Image atlas;
    if (!pr::decodePng(texture, atlas, error)) return false;
    if (meta->width <= 0 || meta->height <= 0) { error = "SpriteFrame 尺寸无效：" + meta->sprite; return false; }
    const int cropW = static_cast<int>(std::nearbyint(meta->rotated ? meta->height : meta->width));
    const int cropH = static_cast<int>(std::nearbyint(meta->rotated ? meta->width : meta->height));
    out = pr::cropImage(atlas, static_cast<int>(std::nearbyint(meta->trimX)),
                        static_cast<int>(std::nearbyint(meta->trimY)),
                        static_cast<int>(std::nearbyint(meta->trimX)) + cropW,
                        static_cast<int>(std::nearbyint(meta->trimY)) + cropH);
    if (meta->rotated) out = rotateSpritePreview(out);
    return !out.empty();
}
} // namespace

Inspector::~Inspector() { invalidateAssets(); }
void Inspector::invalidateAssets() {
    if (catalog_) catalog_->canceled = true;
    if (catalogWorker_.joinable()) catalogWorker_.join();
    catalog_.reset(); catalogProject_.clear();
    previewCanceled_ = true;
    if (previewWorker_.joinable()) previewWorker_.join();
    std::lock_guard<std::mutex> lock(previewMutex_);
    previewInfo_.loading = false;
}
void Inspector::reset() {
    clearPreview();
    drafts_.clear(); actions_.clear(); error.clear(); controlRects.clear(); picker_ = Picker{}; drawnNode_ = -1;
}
Inspector::PreviewInfo Inspector::previewInfo() const {
    std::lock_guard<std::mutex> lock(previewMutex_);
    return previewInfo_;
}
bool Inspector::takePreviewImage(uint64_t& serial, pr::Image& image) {
    std::lock_guard<std::mutex> lock(previewMutex_);
    if (serial == previewInfo_.serial) return false;
    serial = previewInfo_.serial;
    image = previewImage_;
    return true;
}
void Inspector::setPreviewTexture(ImTextureID texture) { previewTexture_ = texture; }
void Inspector::clearPreview() {
    previewCanceled_ = true;
    if (previewWorker_.joinable()) previewWorker_.join();
    std::lock_guard<std::mutex> lock(previewMutex_);
    previewCanceled_ = false;
    ++previewInfo_.serial;
    previewInfo_.active = false;
    previewInfo_.loading = false;
    previewInfo_.label.clear();
    previewInfo_.error.clear();
    previewInfo_.width = previewInfo_.height = 0;
    previewImage_ = pr::Image();
}
void Inspector::startPreview(const ordered_json& value, const std::string& label) {
    clearPreview();
    const bool spriteFrame = value.is_object() && value.contains("__uuid__") &&
                             value["__uuid__"].is_string() &&
                             picker_.property.type == "cc.SpriteFrame";
    {
        std::lock_guard<std::mutex> lock(previewMutex_);
        previewInfo_.active = spriteFrame;
        previewInfo_.label = label;
        previewInfo_.loading = spriteFrame;
        previewInfo_.error.clear();
        ++previewInfo_.serial;
    }
    if (!spriteFrame) return;
    const uint64_t serial = previewInfo().serial;
    const std::string prefab = prefabPath_;
    const std::string uuid = value["__uuid__"].get<std::string>();
    previewWorker_ = std::thread([this, serial, prefab, uuid] {
        pr::Image image;
        std::string error;
        const bool ok = loadSpritePreview(prefab, uuid, image, error);
        if (previewCanceled_) return;
        std::lock_guard<std::mutex> lock(previewMutex_);
        if (previewInfo_.serial != serial) return;
        previewImage_ = ok ? std::move(image) : pr::Image();
        previewInfo_.loading = false;
        previewInfo_.error = ok ? "" : error;
        previewInfo_.width = ok ? previewImage_.width : 0;
        previewInfo_.height = ok ? previewImage_.height : 0;
        ++previewInfo_.serial;   // 加载完成也要通知主线程上传图片，不能沿用加载中的版本号。
    });
}
void Inspector::selectPending(const ordered_json& value, const std::string& label) {
    picker_.pending = value;
    picker_.pendingLabel = displayPath(label);
    std::snprintf(picker_.currentText, sizeof(picker_.currentText), "%s", picker_.pendingLabel.c_str());
    startPreview(value, picker_.pendingLabel);
}
void Inspector::setReferenceLog(const std::string& text) {
    const auto normalized = displayPath(text);
    if (normalized == picker_.logText.c_str()) return;
    picker_.logText = normalized;
    picker_.logText.push_back('\0');
}
std::string Inspector::referenceLog() const { return picker_.logText.c_str(); }
void Inspector::closePicker(bool commit) {
    if (commit) queue(picker_.id, picker_.path, picker_.pending);
    clearPreview();
    picker_.open = false;
    picker_.requested = false;
}
bool Inspector::hasDrafts() const {
    for (const auto& kv : drafts_) if (kv.second.touched) return true;
    return !actions_.empty();
}
void Inspector::queue(int id, const std::string& path, const ordered_json& value) {
    actions_.push_back({id, path, value});
}
void Inspector::record(const std::string& key) {
    const auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    controlRects[key] = ImVec4(a.x, a.y, b.x, b.y);
}
bool Inspector::commitDraft(Draft& d) {
    if (!d.touched) return true;
    const std::string text(d.buffer.c_str());
    const char* numberBegin = text.data();
    if (!text.empty() && text[0] == '+') ++numberBegin;
    ordered_json value;
    if (d.original.is_number() && d.integer) {
        if (d.original.is_number_unsigned() && (text.empty() || text[0] != '-')) {
            uint64_t n = 0; const auto r = std::from_chars(numberBegin, text.data() + text.size(), n);
            if (r.ec != std::errc() || r.ptr != text.data() + text.size() || text.empty()) d.error = "需要有效整数";
            else value = n;
        } else {
            int64_t n = 0; const auto r = std::from_chars(numberBegin, text.data() + text.size(), n);
            if (r.ec != std::errc() || r.ptr != text.data() + text.size() || text.empty()) d.error = "需要有效整数";
            else value = n;
        }
    } else if (d.original.is_number()) {
        double n = 0; const auto r = std::from_chars(numberBegin, text.data() + text.size(), n);
        if (r.ec != std::errc() || r.ptr != text.data() + text.size() || text.empty() || !std::isfinite(n)) d.error = "需要有效数值";
        else value = n;
    } else value = text;
    if (!d.error.empty() && value.is_null()) return false;
    d.error.clear();
    const auto e = document_->set(d.id, d.path, value);
    if (!e.empty()) { d.error = e; return false; }
    d.original = value; d.touched = false;
    return true;
}
bool Inspector::flush(EditDocument& document) {
    document_ = &document;
    bool ok = true;
    for (const auto& a : actions_) {
        std::set<int> removedObjects;
        if (a.resize && a.removeIndex >= 0) {
            const auto array = document.value(a.id, a.path);
            if (array.is_array() && a.removeIndex < int(array.size())) {
                auto scan = [&](auto&& self, const ordered_json& j) -> void {
                    const int id = refId(j);
                    if (document.validObject(id) && isValueObjectType(objectType(document.doc.arr[id])) && removedObjects.insert(id).second)
                        self(self, document.doc.arr[id]);
                    if (j.is_structured()) for (const auto& v : j) self(self, v);
                };
                scan(scan, array[a.removeIndex]);
            }
        }
        const auto e = a.resize ? document.resizeArray(a.id, a.path, a.removeIndex, a.elementType)
                                : document.set(a.id, a.path, a.value);
        if (!e.empty()) { error = e; ok = false; }
        else if (a.resize) {
            for (auto it = drafts_.begin(); it != drafts_.end();) {
                const auto& d = it->second;
                if (!document.validObject(d.id) || removedObjects.count(d.id) ||
                    (d.id == a.id && d.path.rfind(a.path + "/", 0) == 0)) it = drafts_.erase(it);
                else ++it;
            }
        }
        else if (!a.resize && document.validObject(a.id) && objectType(document.doc.arr[a.id]) == "cc.Sprite" &&
                 (a.path == "/_spriteFrame" || a.path == "/_sizeMode")) {
            const auto& sprite = document.doc.arr[a.id];
            const auto frame = sprite.value("_spriteFrame", ordered_json());
            const int mode = sprite.value("_sizeMode", 1), owner = nodeOfComponent(document.doc.arr, a.id);
            if (mode != 0 && document.validObject(owner) && frame.is_object() && frame.contains("__uuid__") && frame["__uuid__"].is_string()) {
                const auto index = pr::AssetIndex::forPrefab(document.doc.path.u8string());
                if (const auto* meta = index->resolveSpriteFrame(frame["__uuid__"].get<std::string>())) {
                    auto size = document.doc.arr[owner].value("_contentSize", ordered_json{{"__type__", "cc.Size"}});
                    size["width"] = mode == 2 && meta->rawWidth > 0 ? meta->rawWidth : meta->width;
                    size["height"] = mode == 2 && meta->rawHeight > 0 ? meta->rawHeight : meta->height;
                    const auto sizeError = document.set(owner, "/_contentSize", size);
                    if (!sizeError.empty()) { error = sizeError; ok = false; }
                }
            }
        }
    }
    actions_.clear();
    return ok;
}
bool Inspector::commitAll(EditDocument& document) {
    document_ = &document;
    bool ok = flush(document);
    for (auto& kv : drafts_) if (!commitDraft(kv.second)) { error = kv.second.error; ok = false; }
    if (ok) error.clear();
    return ok;
}
void Inspector::ensureCatalog() {
    const auto paths = pr::detectProjectPaths(prefabPath_);
    if (catalog_ && catalogProject_ == paths.projectRoot) return;
    // 初始化资源列表时，弹窗已经可能启动当前帧的预览；只停止旧的列表扫描。
    if (catalog_) catalog_->canceled = true;
    if (catalogWorker_.joinable()) catalogWorker_.join();
    catalogProject_ = paths.projectRoot;
    catalog_ = std::make_shared<AssetCatalog>();
    const auto catalog = catalog_;
    catalogWorker_ = std::thread([catalog, paths] {
        std::vector<AssetChoice> choices;
        try {
        std::set<std::string> uuids, roots;
        roots.insert((u8path(paths.projectRoot) / "assets").u8string());
        if (!paths.atlasRoot.empty()) roots.insert(paths.atlasRoot);
        auto collect = [&](auto&& self, const ordered_json& meta, const fs::path& resource,
                           const std::string& display, bool sub) -> void {
            if (!meta.is_object() || catalog->canceled) return;
            const auto uuid = meta.contains("uuid") && meta["uuid"].is_string() ? meta["uuid"].get<std::string>() : "";
            auto type = assetType(meta, resource);
            if (sub && type == "cc.Texture2D") type = "cc.SpriteFrame";
            if (!uuid.empty() && uuids.insert(uuid).second)
                choices.push_back({uuid, display, resource.u8string(), type});
            if (meta.contains("subMetas") && meta["subMetas"].is_object())
                for (auto it = meta["subMetas"].begin(); it != meta["subMetas"].end(); ++it)
                    self(self, it.value(), resource, resource.stem().u8string() + "/" + it.key(), true);
        };
        for (const auto& root : roots) {
            std::error_code ec;
            fs::recursive_directory_iterator it(u8path(root), fs::directory_options::skip_permission_denied, ec), end;
            while (!ec && it != end && !catalog->canceled) {
                const auto file = it->path();
                if (it->is_regular_file(ec) && file.extension() == ".meta") {
                    std::string bytes, err;
                    if (readFileBin(file, bytes, err)) {
                        auto j = ordered_json::parse(bytes, nullptr, false);
                        if (j.is_object()) {
                            auto resource = file; resource.replace_extension();
                            collect(collect, j, resource, resource.filename().u8string(), false);
                        }
                    }
                }
                it.increment(ec);
            }
        }
        std::sort(choices.begin(), choices.end(), [](const AssetChoice& a, const AssetChoice& b) {
            return a.name != b.name ? a.name < b.name : a.path < b.path;
        });
        } catch (const std::exception& e) { catalog->error = e.what(); }
        { std::lock_guard<std::mutex> lock(catalog->mutex); catalog->choices = std::move(choices); }
        catalog->ready = true;
    });
}
std::string Inspector::referenceName(const ordered_json& v) const {
    if (v.is_null()) return "None";
    const int id = refId(v);
    if (id >= 0 && document_->validObject(id)) {
        const auto& o = document_->doc.arr[id];
        if (objectType(o) == "cc.Node") return displayPath(nodePath(document_->doc.arr, id));
        const int owner = nodeOfComponent(document_->doc.arr, id);
        return objectType(o) + (owner >= 0 ? " (" + displayPath(nodePath(document_->doc.arr, owner)) + ")" : "");
    }
    if (v.is_object() && v.contains("__uuid__") && v["__uuid__"].is_string()) {
        const auto uuid = v["__uuid__"].get<std::string>();
        if (catalog_ && catalog_->ready) {
            std::lock_guard<std::mutex> lock(catalog_->mutex);
            for (const auto& c : catalog_->choices) if (c.uuid == uuid) return displayPath(c.name);
        }
        const auto index = pr::AssetIndex::forPrefab(prefabPath_);
        if (const auto* frame = index->resolveSpriteFrame(uuid)) return displayPath(frame->sprite);
        const auto file = index->resolvePath(uuid);
        if (!file.empty()) return u8path(file).filename().u8string();
        if (uuid == "eca5d2f2-8ef6-41c2-bbe6-f9c79d09c432") return "builtin-sprite-material";
        return uuid;
    }
    return v.dump();
}
void Inspector::drawScalar(int id, const std::string& path, const Property& p, const ordered_json& v, const char* label) {
    const std::string key = fieldId(id, path);
    ImGui::PushID(key.c_str());
    ImGui::SetNextItemWidth(-1);
    if (v.is_boolean()) {
        bool b = v.get<bool>();
        if (ImGui::Checkbox(label, &b)) queue(id, path, b);
    } else if (p.enums.is_object() && (v.is_number() || v.is_string())) {
        std::string current = v.dump();
        for (auto it = p.enums.begin(); it != p.enums.end(); ++it) if (it.value() == v) current = it.key();
        if (ImGui::BeginCombo(label, current.c_str())) {
            for (auto it = p.enums.begin(); it != p.enums.end(); ++it) {
                if (ImGui::Selectable(it.key().c_str(), it.value() == v)) queue(id, path, it.value());
                record(key + ":option:" + it.key());
            }
            ImGui::EndCombo();
        }
    } else if (v.is_number() || v.is_string()) {
        auto& d = drafts_[key];
        if (d.id < 0 || (!d.touched && d.original != v)) {
            d.id = id; d.path = path; d.original = v; d.error.clear();
            d.integer = p.integer;
            d.buffer = scalarText(v); d.buffer.resize(d.buffer.size() + 128, '\0');
        }
        const bool hadError = !d.error.empty();
        if (hadError) ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.32f, 0.12f, 0.12f, 1));
        ImGuiInputTextFlags flags = ImGuiInputTextFlags_CallbackResize;
        if (v.is_number()) flags |= ImGuiInputTextFlags_CharsScientific;
        bool submit = false;
        if (p.multiline && v.is_string())
            ImGui::InputTextMultiline(label, d.buffer.data(), d.buffer.size(), ImVec2(-1, 76 * scale_), flags, resizeBuffer, &d.buffer);
        else submit = ImGui::InputText(label, d.buffer.data(), d.buffer.size(), flags | ImGuiInputTextFlags_EnterReturnsTrue, resizeBuffer, &d.buffer);
        if (ImGui::IsItemEdited()) { d.touched = true; d.error.clear(); }
        if (submit || ImGui::IsItemDeactivatedAfterEdit()) {
            if (!commitDraft(d)) error = d.error;
            else error.clear();
        }
        if (hadError) ImGui::PopStyleColor();
        if (!d.error.empty()) {
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", d.error.c_str());
        }
    } else ImGui::TextDisabled("%s", scalarText(v).c_str());
    record(key);
    ImGui::PopID();
}
void Inspector::drawValue(int id, const std::string& path, const Property& p, const ordered_json& v, int depth,
                          int removeIndex, const std::string& arrayPath) {
    if (depth > 16) return;
    ImGui::PushID(fieldId(id, path).c_str());
    ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
    if (depth) ImGui::Indent(depth * 8.0f * scale_);
    if (removeIndex >= 0) {
        ImGui::BeginDisabled(p.readOnly);
        if (ImGui::SmallButton("-")) actions_.push_back({id, arrayPath, nullptr, true, removeIndex, p.type});
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("删除数组元素");
        record(fieldId(id, path) + ":remove");
        ImGui::EndDisabled(); ImGui::SameLine();
    }
    const auto label = p.label.empty() ? p.name : p.label;
    const auto type = objectType(v);
    const int ref = refId(v);
    const bool inlineReference = ref >= 0 && document_->validObject(ref) && isValueObjectType(objectType(document_->doc.arr[ref]));
    const bool vector = type == "cc.Vec2" || type == "cc.Vec3" || type == "cc.Vec4" || type == "cc.Size";
    const bool color = type == "cc.Color";
    const bool reference = !inlineReference && (ref >= 0 || (v.is_object() && v.contains("__uuid__")) ||
        (!p.array && v.is_null() && p.type != "String" && p.type != "Number" && p.type != "Boolean"));
    const bool expandable = inlineReference || v.is_array() || (p.array && v.is_null()) ||
        (v.is_object() && !vector && !color && !reference);
    bool open = false;
    if (expandable) {
        const auto pos = ImGui::GetCursorScreenPos();
        open = ImGui::TreeNodeEx("##expand", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_NoTreePushOnOpen, "");
        record(fieldId(id, path) + ":expand");
        ImGui::SetCursorScreenPos(ImVec2(pos.x + ImGui::GetTreeNodeToLabelSpacing(), pos.y));
        ImGui::TextWrapped("%s", label.c_str());
    } else ImGui::TextWrapped("%s", label.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", label.c_str());
    if (depth) ImGui::Unindent(depth * 8.0f * scale_);
    ImGui::TableSetColumnIndex(1);
    ImGui::BeginDisabled(p.readOnly);
    if (reference) {
        const auto display = referenceName(v);
        ImGui::SetNextItemWidth(-1);
        if (ImGui::Button((display + "###reference").c_str(), ImVec2(-1, 0))) {
            picker_.requested = true; picker_.open = true; picker_.id = id; picker_.path = path;
            picker_.property = p; picker_.value = v; picker_.pending = v;
            picker_.currentLabel = picker_.pendingLabel = displayPath(display);
            std::snprintf(picker_.currentText, sizeof(picker_.currentText), "%s", picker_.pendingLabel.c_str());
            setReferenceLog(display);
            picker_.search[0] = '\0';
            picker_.genericAsset = v.is_object() && v.contains("__uuid__");
            startPreview(v, picker_.pendingLabel);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", display.c_str());
        record(fieldId(id, path));
    } else if (vector) {
        std::vector<std::string> axes = type == "cc.Size" ? std::vector<std::string>{"width", "height"} : std::vector<std::string>{"x", "y"};
        if (v.contains("z") && !(objectType(document_->doc.arr[id]) == "cc.Node" && !document_->doc.arr[id].value("_is3DNode", false))) axes.push_back("z");
        if (v.contains("w")) axes.push_back("w");
        if (path == "/@rotation" && !document_->doc.arr[id].value("_is3DNode", false)) axes = {"z"};
        const float avail = ImGui::GetContentRegionAvail().x;
        const float width = (avail - ImGui::GetStyle().ItemSpacing.x * (axes.size() - 1)) / axes.size();
        for (size_t i = 0; i < axes.size(); ++i) {
            if (i) ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::PushItemWidth(width);
            // A narrow child column keeps each axis input from taking the entire table cell.
            ImGui::BeginChild(axes[i].c_str(), ImVec2(width, ImGui::GetFrameHeight()), ImGuiChildFlags_None,
                             ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(type == "cc.Size" ? (i == 0 ? "W" : "H") : (axes[i] == "x" ? "X" : axes[i] == "y" ? "Y" : "Z"));
            ImGui::SameLine(0, 3 * scale_);
            Property axis; axis.label = axes[i]; axis.type = "cc.Float";
            drawScalar(id, path + "/" + axes[i], axis, v.value(axes[i], ordered_json(0)));
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", axes[i].c_str());
            ImGui::EndChild(); ImGui::PopItemWidth(); ImGui::EndGroup();
        }
    } else if (color) {
        float c[4]; const char* keys[] = {"r", "g", "b", "a"};
        for (int i = 0; i < 4; ++i) c[i] = v.value(keys[i], 255) / 255.0f;
        if (ImGui::ColorEdit4("##color", c, ImGuiColorEditFlags_Uint8 | ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaPreview)) {
            auto next = v;
            for (int i = 0; i < 4; ++i) next[keys[i]] = int(std::round(std::clamp(c[i], 0.0f, 1.0f) * 255));
            queue(id, path, next);
        }
        record(fieldId(id, path));
    } else if (v.is_array() || (p.array && v.is_null())) {
        ImGui::Text("%d", v.is_array() ? int(v.size()) : 0); ImGui::SameLine();
        if (ImGui::SmallButton("+")) actions_.push_back({id, path, nullptr, true, -1, p.type});
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("添加数组元素");
        record(fieldId(id, path) + ":add");
    } else if (inlineReference) {
        const auto& o = document_->doc.arr[ref];
        ImGui::TextDisabled("%s", o.value("name", o.value("tableName", objectType(o))).c_str());
    } else if (expandable) ImGui::TextDisabled("%s", type.c_str());
    else drawScalar(id, path, p, v);
    ImGui::EndDisabled();
    if (open) {
        ImGui::BeginDisabled(p.readOnly);
        if (inlineReference) drawProperties(ref, depth + 1);
        else if (v.is_array()) {
            for (size_t i = 0; i < v.size(); ++i) {
                Property element = p; element.array = false; element.label = "[" + std::to_string(i) + "]";
                if (p.type.empty()) element.integer = v[i].is_number_integer();
                drawValue(id, path + "/" + std::to_string(i), element, v[i], depth + 1, int(i), path);
            }
        } else if (v.is_object()) {
            for (auto it = v.begin(); it != v.end(); ++it) {
                if (it.key() == "__type__" || it.key() == "_componentId") continue;
                Property sub; sub.label = sub.name = it.key(); sub.readOnly = p.readOnly;
                sub.integer = it.value().is_number_integer();
                if (it.key() == "target") sub.type = "cc.Node";
                if (type == "cc.ClickEvent" && it.key() == "component") {
                    sub.enums = ordered_json::object();
                    const int target = refId(v.value("target", ordered_json()));
                    if (document_->validObject(target)) for (int comp : compIds(document_->doc.arr, target)) {
                        const auto name = objectType(document_->doc.arr[comp]); sub.enums[name] = name;
                    }
                    if (it.value().is_string() && !it.value().get<std::string>().empty())
                        sub.enums[it.value().get<std::string>()] = it.value();
                }
                drawValue(id, path + "/" + token(it.key()), sub, it.value(), depth + 1);
            }
        }
        ImGui::EndDisabled();
    }
    ImGui::PopID();
}
void Inspector::drawProperties(int id, int depth) {
    if (!document_->validObject(id)) return;
    const auto& o = document_->doc.arr[id];
    for (auto p : properties(o)) {
        if (objectType(o) == "cc.Node" && p.name == "groupIndex" && groups_.is_object()) p.enums = groups_;
        const auto key = storageKey(o, p);
        if (p.name == "columnDirection" || p.name == "verticalCharacterSpacing" || p.name == "verticalColumnSpacing")
            if (o.value("_writingMode", 0) != 1) continue;
        if (objectType(o) == "cc.Sprite" && p.name.rfind("fill", 0) == 0 && o.value("_type", 0) != 3) continue;
        if (isAssignable(objectType(o), "cc.Button")) {
            const auto transition = propertyValue(o, propertyFor(o, "transition"));
            if (p.name.find("Color") != std::string::npos && transition != 1) continue;
            if (p.name.find("Sprite") != std::string::npos && transition != 2) continue;
            if (p.name == "zoomScale" && transition != 3) continue;
            if (p.name == "duration" && transition != 1 && transition != 3) continue;
        }
        if (p.readOnly && propertyValue(o, p).is_null()) continue;
        drawValue(id, "/" + token(key), p, propertyValue(o, p), depth);
    }
}
void Inspector::referencePicker() {
    if (picker_.requested) { ImGui::OpenPopup("选择引用"); picker_.requested = false; }
    ImGui::SetNextWindowSize(ImVec2(760 * scale_, 560 * scale_), ImGuiCond_Appearing);
    if (!ImGui::BeginPopupModal("选择引用", nullptr, ImGuiWindowFlags_NoSavedSettings)) {
        if (picker_.open) closePicker(false);
        return;
    }
    picker_.open = true;
    const bool generic = picker_.property.type.empty() || picker_.property.type == "Object";
    if (generic) {
        int mode = picker_.genericAsset ? 1 : 0;
        ImGui::RadioButton("节点/组件", &mode, 0); ImGui::SameLine(); ImGui::RadioButton("资源", &mode, 1);
        picker_.genericAsset = mode == 1;
    }
    const bool asset = generic ? picker_.genericAsset : isAssetType(picker_.property.type) ||
        (picker_.value.is_object() && picker_.value.contains("__uuid__"));
    if (asset) ensureCatalog();

    ImGui::TextUnformatted(picker_.property.type == "cc.SpriteFrame" ? "当前 Sprite Frame" : "当前引用");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputText("##reference-current", picker_.currentText, sizeof(picker_.currentText), ImGuiInputTextFlags_ReadOnly);
    record("reference-current");

    const float clearWidth = ImGui::CalcTextSize("清空").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetNextItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x - clearWidth - ImGui::GetStyle().ItemSpacing.x));
    ImGui::InputTextWithHint("##reference-search", "搜索", picker_.search, sizeof(picker_.search));
    record("reference-search");
    ImGui::SameLine();
    if (ImGui::Button("清空", ImVec2(clearWidth, 0))) { selectPending(nullptr, "None"); setReferenceLog("None"); }
    record("reference-clear");
    ImGui::Separator();
    const auto query = lower(displayPath(picker_.search));
    const float logHeight = ImGui::GetTextLineHeight() * 4 + ImGui::GetStyle().FramePadding.y * 2;
    const float footerHeight = logHeight + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() +
                               ImGui::GetStyle().ItemSpacing.y * 3 + 2;
    const float bodyHeight = std::max(1.0f, ImGui::GetContentRegionAvail().y - footerHeight);
    if (ImGui::BeginTable("##reference-body", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("##reference-list", ImGuiTableColumnFlags_WidthStretch, 0.48f);
        ImGui::TableSetupColumn("##reference-preview", ImGuiTableColumnFlags_WidthStretch, 0.52f);
        ImGui::TableNextRow(); ImGui::TableSetColumnIndex(0);
        ImGui::BeginChild("##choices", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
        if (asset) {
            if (!catalog_->ready) ImGui::TextDisabled("正在读取资源...");
            else {
                std::lock_guard<std::mutex> lock(catalog_->mutex);
                if (!catalog_->error.empty()) ImGui::TextWrapped("%s", catalog_->error.c_str());
                int matched = 0;
                for (const auto& c : catalog_->choices) {
                    if (!assetMatches(picker_.property.type, c.type)) continue;
                    if (!query.empty() && lower(displayPath(c.name + " " + c.path + " " + c.uuid)).find(query) == std::string::npos) continue;
                    ++matched; ImGui::PushID(c.uuid.c_str());
                    const bool selected = picker_.pending.is_object() && picker_.pending.value("__uuid__", "") == c.uuid;
                    const auto name = displayPath(c.name);
                    if (ImGui::Selectable(name.c_str(), selected)) selectPending(ordered_json{{"__uuid__", c.uuid}}, name);
                    record("asset-choice:" + c.uuid);
                    // 保留最近悬停的信息，鼠标移到日志区后仍能选中、复制。
                    if (ImGui::IsItemHovered()) setReferenceLog(c.path + "\n" + c.uuid);
                    ImGui::PopID();
                }
                if (!matched) ImGui::TextDisabled("没有匹配的资源");
            }
        } else {
            int matched = 0;
            for (size_t i = 0; i < document_->doc.arr.size(); ++i) {
                const auto& o = document_->doc.arr[i]; const auto t = objectType(o);
                const auto expected = picker_.property.type == "Object" ? "" : picker_.property.type;
                if (expected == "cc.Node" ? t != "cc.Node" :
                    (!expected.empty() && expected != "cc.Component" && !isAssignable(t, expected))) continue;
                if (expected == "cc.Component" && (t == "cc.Node" || nodeOfComponent(document_->doc.arr, int(i)) < 0)) continue;
                if (expected.empty() || expected == "cc.Component")
                    if (t == "cc.Prefab" || t == "cc.PrefabInfo" || (t != "cc.Node" && nodeOfComponent(document_->doc.arr, int(i)) < 0)) continue;
                if (objectType(document_->doc.arr[picker_.id]) == "cc.Widget" && picker_.property.name == "target") {
                    bool ancestor = false;
                    for (int n = nodeOfComponent(document_->doc.arr, picker_.id), count = 0; n >= 0 && count++ < int(document_->doc.arr.size());) {
                        n = parentNodeId(document_->doc.arr, n); if (n == int(i)) { ancestor = true; break; }
                    }
                    if (!ancestor) continue;
                }
                const auto display = displayPath(referenceName(mkRef(int(i))));
                if (!query.empty() && lower(display).find(query) == std::string::npos) continue;
                ++matched; ImGui::PushID(int(i));
                const bool selected = refId(picker_.pending) == int(i);
                if (ImGui::Selectable(display.c_str(), selected)) selectPending(mkRef(int(i)), display);
                record("node-choice:" + std::to_string(i));
                if (ImGui::IsItemHovered()) setReferenceLog(display);
                ImGui::PopID();
            }
            if (!matched) ImGui::TextDisabled("没有匹配的节点或组件");
        }
        ImGui::EndChild();
        ImGui::TableSetColumnIndex(1);
        ImGui::BeginChild("##reference-preview", ImVec2(0, bodyHeight), ImGuiChildFlags_Borders);
        const PreviewInfo preview = previewInfo();
        if (!preview.active) ImGui::TextDisabled("该引用没有图片预览");
        else if (preview.loading) ImGui::TextDisabled("正在读取预览…");
        else if (!preview.error.empty()) ImGui::TextWrapped("预览失败：%s", displayPath(preview.error).c_str());
        else if (previewTexture_ != 0 && preview.width > 0 && preview.height > 0) {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float fit = std::min(avail.x / static_cast<float>(preview.width),
                                       std::max(1.0f, (avail.y - ImGui::GetFrameHeightWithSpacing()) /
                                          static_cast<float>(preview.height)));
            const float drawScale = std::min(fit, 1.0f);
            const ImVec2 size(std::max(1.0f, preview.width * drawScale), std::max(1.0f, preview.height * drawScale));
            const ImVec2 pos = ImGui::GetCursorPos();
            ImGui::SetCursorPos(ImVec2(pos.x + std::max(0.0f, (avail.x - size.x) * 0.5f),
                                       pos.y + std::max(0.0f, (avail.y - size.y) * 0.5f)));
            ImGui::Image(previewTexture_, size);
            record("reference-preview");
            ImGui::SetCursorPosY(ImGui::GetWindowHeight() - ImGui::GetStyle().WindowPadding.y - ImGui::GetFrameHeightWithSpacing());
            ImGui::Text("%d × %d", preview.width, preview.height);
        } else ImGui::TextDisabled("暂无预览");
        ImGui::EndChild();
        ImGui::EndTable();
    }
    ImGui::Separator();
    ImGui::TextUnformatted("日志");
    ImGui::InputTextMultiline("##reference-log", picker_.logText.data(), picker_.logText.size(),
        ImVec2(ImGui::GetContentRegionAvail().x, logHeight),
        ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    record("reference-log");
    const float confirmWidth = ImGui::CalcTextSize("确定").x + ImGui::GetStyle().FramePadding.x * 2;
    const float closeWidth = ImGui::CalcTextSize("关闭").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x -
                         closeWidth - ImGui::GetStyle().ItemSpacing.x - confirmWidth);
    if (ImGui::Button("关闭", ImVec2(closeWidth, 0))) { closePicker(false); ImGui::CloseCurrentPopup(); }
    record("reference-close");
    ImGui::SameLine();
    if (ImGui::Button("确定", ImVec2(confirmWidth, 0))) { closePicker(true); ImGui::CloseCurrentPopup(); }
    record("reference-confirm");
    ImGui::EndPopup();
}
void Inspector::draw(EditDocument& document, int nodeId, const std::string& prefabPath, float scale) {
    document_ = &document; prefabPath_ = prefabPath; scale_ = scale; controlRects.clear();
    if (drawnNode_ != nodeId) { ImGui::SetScrollY(0); drawnNode_ = nodeId; }
    if (!document.validObject(nodeId) || objectType(document.doc.arr[nodeId]) != "cc.Node") {
        ImGui::TextDisabled("未选择节点"); return;
    }
    const auto project = pr::detectProjectPaths(prefabPath).projectRoot;
    if (catalog_ && catalogProject_ != project) invalidateAssets();
    if (project != groupProject_) {
        groupProject_ = project; groups_ = ordered_json::object();
        std::string bytes, err;
        if (readFileBin(u8path(project) / "settings" / "project.json", bytes, err)) {
            const auto settings = ordered_json::parse(bytes, nullptr, false);
            if (settings.is_object() && settings.contains("group-list") && settings["group-list"].is_array())
                for (size_t i = 0; i < settings["group-list"].size(); ++i)
                    if (settings["group-list"][i].is_string()) groups_[settings["group-list"][i].get<std::string>()] = i;
        }
        if (groups_.empty()) groups_["default"] = 0;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2 * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(5 * scale, 3 * scale));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.12f, 0.12f, 0.13f, 1));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.20f, 0.20f, 0.22f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.25f, 0.25f, 0.27f, 1));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.29f, 0.29f, 0.31f, 1));
    Property active; active.key = active.name = "_active";
    drawScalar(nodeId, "/_active", active, document.doc.arr[nodeId].value("_active", true), "##active");
    ImGui::SameLine();
    Property name; name.key = name.name = "_name";
    drawScalar(nodeId, "/_name", name, document.doc.arr[nodeId].value("_name", ""), "##node-name");
    ImGui::Separator();
    auto section = [&](int id, const std::string& title, bool component) {
        ImGui::PushID(id);
        std::string caption = title;
        const float textWidth = ImGui::GetContentRegionAvail().x - ImGui::GetTreeNodeToLabelSpacing() -
            (component ? ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x : 0);
        if (ImGui::CalcTextSize(caption.c_str()).x > textWidth) {
            while (!caption.empty() && ImGui::CalcTextSize((caption + "...").c_str()).x > textWidth) {
                size_t n = caption.size() - 1;
                while (n > 0 && (static_cast<unsigned char>(caption[n]) & 0xc0) == 0x80) --n;
                caption.resize(n);
            }
            caption += "...";
        }
        const bool open = ImGui::CollapsingHeader((caption + "###section").c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", title.c_str());
        if (component) {
            const auto pos = ImGui::GetCursorScreenPos();
            ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetFrameHeight() - ImGui::GetStyle().WindowPadding.x);
            Property enabled; enabled.key = enabled.name = "_enabled";
            drawScalar(id, "/_enabled", enabled, document.doc.arr[id].value("_enabled", true), "##enabled");
            ImGui::SetCursorScreenPos(pos);
        }
        if (open && ImGui::BeginTable("##fields", 2, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Property", ImGuiTableColumnFlags_WidthStretch, 0.43f);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.57f);
            drawProperties(id);
            ImGui::EndTable();
        }
        ImGui::Spacing(); ImGui::PopID();
    };
    section(nodeId, "Node", false);
    const auto refs = document.doc.arr[nodeId].value("_components", ordered_json::array());
    if (refs.is_array()) for (const auto& ref : refs) {
        const int id = refId(ref);
        if (!document.validObject(id)) continue;
        auto type = objectType(document.doc.arr[id]);
        if (type.rfind("cc.", 0) == 0) type.erase(0, 3);
        section(id, type.empty() ? "Component" : type, true);
    }
    referencePicker();
    if (!error.empty()) ImGui::TextWrapped("%s", error.c_str());
    ImGui::PopStyleColor(4); ImGui::PopStyleVar(2);
}

} // namespace inspector
