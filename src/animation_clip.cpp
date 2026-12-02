#include "animation_clip.h"

#include "dx_widget.h"
#include "json_util.h"
#include "layout_world.h"
#include "prefab_tree.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <set>

namespace pr {
namespace {

double number(const ordered_json& value, double fallback = 0.0) {
    return value.is_number() ? value.get<double>() : fallback;
}

bool hasNumber(const ordered_json& value) {
    return value.is_number() && std::isfinite(value.get<double>());
}

std::string lower(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return value;
}

bool endsWith(const std::string& value, const std::string& suffix) {
    const std::string a = lower(value), b = lower(suffix);
    return a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0;
}

bool parseJsonFile(const fs::path& path, ordered_json& out, std::string& err) {
    std::string raw;
    if (!readFileBin(path, raw, err)) return false;
    try {
        out = ordered_json::parse(raw);
    } catch (const std::exception& e) {
        err = "AnimationClip JSON 解析失败: " + std::string(e.what());
        return false;
    }
    if (!out.is_object()) {
        err = "AnimationClip 文件不是对象: " + path.u8string();
        return false;
    }
    return true;
}

fs::path projectAssets(const std::string& prefabPath) {
    const ProjectPaths paths = detectProjectPaths(prefabPath);
    return u8path(paths.projectRoot) / "assets";
}

bool locateClipByUuid(const fs::path& assets, const std::string& uuid, fs::path& out) {
    if (uuid.empty()) return false;
    std::error_code ec;
    if (!fs::is_directory(assets, ec)) return false;
    for (fs::recursive_directory_iterator it(assets, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec) || !endsWith(it->path().filename().u8string(), ".anim.meta")) continue;
        ordered_json meta;
        std::string ignored;
        if (!parseJsonFile(it->path(), meta, ignored)) continue;
        if (strOr(member(meta, "uuid"), "") != uuid) continue;
        fs::path candidate = it->path();
        candidate.replace_extension(); // .meta -> .anim
        if (fs::is_regular_file(candidate, ec)) { out = candidate; return true; }
    }
    return false;
}

bool resolveClipPath(const std::string& prefabPath, const std::string& ref, fs::path& out) {
    const fs::path raw = u8path(ref);
    std::error_code ec;
    if (fs::is_regular_file(raw, ec)) { out = raw; return true; }
    const fs::path base = u8path(prefabPath).parent_path();
    const fs::path project = projectAssets(prefabPath);
    const fs::path candidates[] = {base / raw, project / raw, project / (raw.u8string() + ".anim")};
    for (const fs::path& candidate : candidates) {
        if (fs::is_regular_file(candidate, ec)) { out = candidate; return true; }
    }
    return locateClipByUuid(project, ref, out);
}

double cubic(double a, double b, double c, double d, double t) {
    const double u = 1.0 - t;
    return u * u * u * a + 3.0 * u * u * t * b + 3.0 * u * t * t * c + t * t * t * d;
}

double curveRatio(const ordered_json& curve, double t) {
    if (curve.is_string()) {
        const std::string name = curve.get<std::string>();
        if (name == "linear") return t;
        if (name == "constant") return t < 1.0 ? 0.0 : 1.0;
        if (name == "quadIn") return t * t;
        if (name == "quadOut") return 1.0 - (1.0 - t) * (1.0 - t);
        if (name == "quadInOut") return t < 0.5 ? 2.0 * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 2.0) / 2.0;
        if (name == "cubicIn") return t * t * t;
        if (name == "cubicOut") return 1.0 - std::pow(1.0 - t, 3.0);
        if (name == "cubicInOut") return t < 0.5 ? 4.0 * t * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 3.0) / 2.0;
        if (name == "quartIn") return t * t * t * t;
        if (name == "quartOut") return 1.0 - std::pow(1.0 - t, 4.0);
        if (name == "quartInOut") return t < 0.5 ? 8.0 * std::pow(t, 4.0) : 1.0 - std::pow(-2.0 * t + 2.0, 4.0) / 2.0;
        if (name == "quintIn") return std::pow(t, 5.0);
        if (name == "quintOut") return 1.0 - std::pow(1.0 - t, 5.0);
        if (name == "quintInOut") return t < 0.5 ? 16.0 * std::pow(t, 5.0) : 1.0 - std::pow(-2.0 * t + 2.0, 5.0) / 2.0;
        if (name == "sineIn") return 1.0 - std::cos((t * 3.14159265358979323846) / 2.0);
        if (name == "sineOut") return std::sin((t * 3.14159265358979323846) / 2.0);
        if (name == "sineInOut") return -(std::cos(3.14159265358979323846 * t) - 1.0) / 2.0;
        return t;
    }
    if (!curve.is_array() || curve.size() < 4 || !hasNumber(curve[0]) || !hasNumber(curve[1])
        || !hasNumber(curve[2]) || !hasNumber(curve[3])) return t;
    const double x1 = curve[0].get<double>(), y1 = curve[1].get<double>();
    const double x2 = curve[2].get<double>(), y2 = curve[3].get<double>();
    double low = 0.0, high = 1.0, u = t;
    for (int i = 0; i < 12; ++i) {
        const double x = cubic(0.0, x1, x2, 1.0, u);
        if (x < t) low = u; else high = u;
        u = (low + high) * 0.5;
    }
    return std::clamp(cubic(0.0, y1, y2, 1.0, u), 0.0, 1.0);
}

ordered_json blend(const ordered_json& a, const ordered_json& b, double t) {
    if (hasNumber(a) && hasNumber(b)) return a.get<double>() + (b.get<double>() - a.get<double>()) * t;
    if (a.is_array() && b.is_array() && a.size() == b.size()) {
        ordered_json out = ordered_json::array();
        for (size_t i = 0; i < a.size(); ++i) out.push_back(blend(a[i], b[i], t));
        return out;
    }
    if (a.is_object() && b.is_object()) {
        ordered_json out = a;
        for (auto it = a.begin(); it != a.end(); ++it) {
            auto jt = b.find(it.key());
            if (jt != b.end()) out[it.key()] = blend(it.value(), *jt, t);
        }
        return out;
    }
    return t < 1.0 ? a : b;
}

ordered_json sampleCurve(const ordered_json& curve, double frame, bool& valid) {
    valid = false;
    if (!curve.is_array() || curve.empty()) return ordered_json();
    const ordered_json* first = nullptr;
    const ordered_json* last = nullptr;
    for (const auto& key : curve) {
        if (!key.is_object() || !hasNumber(member(key, "frame"))) continue;
        if (!first) first = &key;
        last = &key;
    }
    if (!first || !last) return ordered_json();
    valid = true;
    if (frame <= number(member(*first, "frame"))) return memberOr(*first, "value", ordered_json());
    if (frame >= number(member(*last, "frame"))) return memberOr(*last, "value", ordered_json());
    const ordered_json* left = first;
    const ordered_json* right = last;
    for (const auto& key : curve) {
        if (!key.is_object() || !hasNumber(member(key, "frame"))) continue;
        const double f = number(member(key, "frame"));
        if (f <= frame) left = &key;
        if (f >= frame) { right = &key; break; }
    }
    const double lf = number(member(*left, "frame")), rf = number(member(*right, "frame"));
    const double raw = rf <= lf ? 1.0 : std::clamp((frame - lf) / (rf - lf), 0.0, 1.0);
    return blend(memberOr(*left, "value", ordered_json()), memberOr(*right, "value", ordered_json()),
                 curveRatio(member(*left, "curve"), raw));
}

std::vector<std::string> split(const std::string& value, char separator) {
    std::vector<std::string> out;
    size_t begin = 0;
    while (begin <= value.size()) {
        const size_t end = value.find(separator, begin);
        const std::string part = value.substr(begin, end == std::string::npos ? end : end - begin);
        if (!part.empty()) out.push_back(part);
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return out;
}

ordered_json& ensureObject(ordered_json& parent, const char* key) {
    if (!parent.contains(key) || !parent[key].is_object()) parent[key] = ordered_json::object();
    return parent[key];
}

ordered_json& ensureArray(ordered_json& parent, const char* key) {
    if (!parent.contains(key) || !parent[key].is_array()) parent[key] = ordered_json::array();
    return parent[key];
}

void setNodeProperty(ordered_json& node, const std::string& property, const ordered_json& value,
                     bool& supported) {
    supported = true;
    const std::string p = property;
    if (p == "x" || p == "y" || p == "z") {
        const size_t index = p == "x" ? 0 : p == "y" ? 1 : 2;
        auto& array = ensureArray(ensureObject(node, "_trs"), "array");
        while (array.size() <= index) array.push_back(index >= 7 ? ordered_json(1.0) : ordered_json(0.0));
        array[index] = value;
    } else if (p == "position") {
        if (value.is_array()) {
            auto& array = ensureArray(ensureObject(node, "_trs"), "array");
            for (size_t i = 0; i < std::min<size_t>(3, value.size()); ++i) {
                while (array.size() <= i) array.push_back(0.0);
                array[i] = value[i];
            }
        } else if (value.is_object()) {
            for (const char* axis : {"x", "y", "z"}) {
                auto it = value.find(axis);
                if (it != value.end()) setNodeProperty(node, axis, *it, supported);
            }
        } else supported = false;
    } else if (p == "rotation" || p == "rotationZ" || p == "eulerAngles") {
        auto& euler = ensureObject(node, "_eulerAngles");
        if (value.is_object()) {
            auto it = value.find("z");
            euler["z"] = it == value.end() ? value : *it;
        } else euler["z"] = value;
    } else if (p == "scale" || p == "scale3D") {
        auto& array = ensureArray(ensureObject(node, "_trs"), "array");
        if (value.is_array()) {
            for (size_t i = 0; i < std::min<size_t>(3, value.size()); ++i) {
                const size_t index = 7 + i;
                while (array.size() <= index) array.push_back(1.0);
                array[index] = value[i];
            }
        } else if (value.is_object()) {
            for (const char* axis : {"x", "y", "z"}) {
                auto it = value.find(axis);
                if (it != value.end()) {
                    const std::string key = std::string("scale") +
                        static_cast<char>(axis[0] >= 'a' && axis[0] <= 'z' ? axis[0] - 'a' + 'A' : axis[0]);
                    setNodeProperty(node, key, *it, supported);
                }
            }
        } else supported = false;
    } else if (p == "scaleX" || p == "scaleY" || p == "scaleZ") {
        const size_t index = p == "scaleX" ? 7 : p == "scaleY" ? 8 : 9;
        auto& array = ensureArray(ensureObject(node, "_trs"), "array");
        while (array.size() <= index) array.push_back(1.0);
        array[index] = value;
    } else if (p == "opacity") node["_opacity"] = value;
    else if (p == "active") node["_active"] = value;
    else if (p == "color") node["_color"] = value;
    else if (p == "anchorPoint") node["_anchorPoint"] = value;
    else if (p == "contentSize") node["_contentSize"] = value;
    else if (p == "skewX" || p == "skewY") node["_" + p] = value;
    else {
        auto it = node.find(p);
        if (it != node.end()) *it = value;
        else supported = false;
    }
}

std::string componentKey(const ordered_json& component, const std::string& property) {
    if (!component.is_object()) return property;
    if (component.contains(property)) return property;
    const std::string candidates[] = {"_" + property, "_N$" + property, "N$" + property};
    for (const std::string& candidate : candidates) if (component.contains(candidate)) return candidate;
    if (property == "spriteFrame" && component.contains("_spriteFrame")) return "_spriteFrame";
    if (property == "string" && component.contains("_N$string")) return "_N$string";
    return property;
}

void setComponentProperty(ordered_json& component, const std::string& property,
                          const ordered_json& value, bool& supported) {
    const std::string key = componentKey(component, property);
    if (!component.contains(key) && property.find('.') != std::string::npos) {
        auto parts = split(property, '.');
        if (!parts.empty()) {
            const std::string first = componentKey(component, parts.front());
            if (component.contains(first)) {
                ordered_json* current = &component[first];
                for (size_t i = 1; i < parts.size(); ++i) {
                    if (!current->is_object()) { supported = false; return; }
                    current = &(*current)[parts[i]];
                }
                *current = value; supported = true; return;
            }
        }
    }
    if (component.contains(key)) { component[key] = value; supported = true; }
    else { component[key] = value; supported = true; }
}

int findComponent(const ordered_json& prefab, int nodeId, const std::string& key) {
    for (int id : compIds(prefab, nodeId)) {
        if (id < 0 || id >= static_cast<int>(prefab.size())) continue;
        const std::string type = typeOf(prefab[id]);
        if (type == key || type == "cc." + key || key == std::to_string(id)) return id;
    }
    return -1;
}

double effectiveTime(double elapsed, const AnimationClipInfo& info) {
    const double duration = std::max(0.0, info.duration);
    double value = std::max(0.0, elapsed) * std::max(0.0, info.speed);
    if (duration <= 0.0) return 0.0;
    // Creator 2.x wrap modes use loop/ping-pong values above Normal. Unknown
    // modes are clamped so a malformed clip cannot make the preview unstable.
    if (info.wrapMode >= 2) {
        const double period = info.wrapMode >= 4 ? duration * 2.0 : duration;
        value = std::fmod(value, period);
        if (info.wrapMode >= 4 && value > duration) value = period - value;
    } else value = std::min(value, duration);
    return value;
}

void appendWarning(AnimationApplyReport& report, const std::string& text) {
    if (std::find(report.warnings.begin(), report.warnings.end(), text) == report.warnings.end())
        report.warnings.push_back(text);
}

int findRelativeNode(const ordered_json& prefab, int baseId, const std::string& path) {
    int current = baseId >= 0 ? baseId : ::rootId(prefab);
    if (current < 0) return -1;
    if (path.empty() || path == "/") return current;
    std::vector<std::string> parts = split(path, '/');
    if (!parts.empty() && current >= 0 && current < static_cast<int>(prefab.size()) &&
        prefab[current].value("_name", "") == parts.front()) parts.erase(parts.begin());
    for (const std::string& part : parts) {
        int next = -1;
        for (int child : childIds(prefab, current)) {
            if (child >= 0 && child < static_cast<int>(prefab.size()) &&
                prefab[child].value("_name", "") == part) { next = child; break; }
        }
        if (next < 0) return -1;
        current = next;
    }
    return current;
}

void applySection(ordered_json& prefab, const ordered_json& section, const std::string& path,
                  double frame, AnimationApplyReport& report, int animationRootId) {
    const int nodeId = findRelativeNode(prefab, animationRootId, path);
    if (nodeId < 0 || nodeId >= static_cast<int>(prefab.size())) {
        ++report.missingTargets;
        appendWarning(report, "找不到动画目标节点: " + (path.empty() ? std::string("/") : path));
        return;
    }
    const auto& node = prefab[nodeId];
    if (!node.is_object()) return;
    const auto& props = member(section, "props");
    if (props.is_object()) {
        for (auto it = props.begin(); it != props.end(); ++it) {
            ++report.curvesSeen;
            bool valid = false;
            const ordered_json value = sampleCurve(it.value(), frame, valid);
            if (!valid) { ++report.unsupportedCurves; continue; }
            bool supported = false;
            setNodeProperty(prefab[nodeId], it.key(), value, supported);
            if (supported) {
                ++report.curvesApplied;
                report.overrides.push_back({nodeId, -1, it.key(), value});
            }
            else { ++report.unsupportedCurves; appendWarning(report, "不支持的节点动画属性: " + it.key()); }
        }
    }
    const auto& comps = member(section, "comps");
    if (comps.is_object()) {
        for (auto compIt = comps.begin(); compIt != comps.end(); ++compIt) {
            const int compId = findComponent(prefab, nodeId, compIt.key());
            if (compId < 0) {
                ++report.missingTargets;
                appendWarning(report, "找不到动画目标组件: " + compIt.key() + " @ " + path);
                continue;
            }
            if (!compIt.value().is_object()) continue;
            for (auto propIt = compIt.value().begin(); propIt != compIt.value().end(); ++propIt) {
                ++report.curvesSeen;
                bool valid = false;
                const ordered_json value = sampleCurve(propIt.value(), frame, valid);
                if (!valid) { ++report.unsupportedCurves; continue; }
                bool supported = false;
                setComponentProperty(prefab[compId], propIt.key(), value, supported);
                if (supported) {
                    ++report.curvesApplied;
                    report.overrides.push_back({nodeId, compId, propIt.key(), value});
                }
                else ++report.unsupportedCurves;
            }
        }
    }
}

void applyNodeOverride(Node& node, const std::string& property, const ordered_json& value) {
    if (property == "x") node.posX = number(value, node.posX);
    else if (property == "y") node.posY = number(value, node.posY);
    else if (property == "z") node.posZ = number(value, node.posZ);
    else if (property == "position") {
        if (value.is_array()) {
            if (value.size() > 0) node.posX = number(value[0], node.posX);
            if (value.size() > 1) node.posY = number(value[1], node.posY);
            if (value.size() > 2) node.posZ = number(value[2], node.posZ);
        } else if (value.is_object()) {
            if (value.contains("x")) node.posX = number(value["x"], node.posX);
            if (value.contains("y")) node.posY = number(value["y"], node.posY);
            if (value.contains("z")) node.posZ = number(value["z"], node.posZ);
        }
    } else if (property == "scaleX") node.scaleX = number(value, node.scaleX);
    else if (property == "scaleY") node.scaleY = number(value, node.scaleY);
    else if (property == "scaleZ") node.scaleZ = number(value, node.scaleZ);
    else if (property == "scale" || property == "scale3D") {
        if (value.is_array()) {
            if (value.size() > 0) node.scaleX = number(value[0], node.scaleX);
            if (value.size() > 1) node.scaleY = number(value[1], node.scaleY);
            if (value.size() > 2) node.scaleZ = number(value[2], node.scaleZ);
        } else if (value.is_object()) {
            if (value.contains("x")) node.scaleX = number(value["x"], node.scaleX);
            if (value.contains("y")) node.scaleY = number(value["y"], node.scaleY);
            if (value.contains("z")) node.scaleZ = number(value["z"], node.scaleZ);
        }
    } else if (property == "rotation" || property == "rotationZ") {
        node.eulerZ = value.is_object() ? number(member(value, "z"), node.eulerZ)
                                        : number(value, node.eulerZ);
    } else if (property == "eulerAngles") {
        node.eulerZ = value.is_object() ? number(member(value, "z"), node.eulerZ)
                                        : number(value, node.eulerZ);
    } else if (property == "opacity") node.opacity = number(value, node.opacity);
    else if (property == "active") node.active = truthy(value);
    else if (property == "color") {
        if (value.is_object()) {
            node.colorR = intOr(member(value, "r"), node.colorR);
            node.colorG = intOr(member(value, "g"), node.colorG);
            node.colorB = intOr(member(value, "b"), node.colorB);
            node.colorA = intOr(member(value, "a"), node.colorA);
        }
    } else if (property == "anchorPoint") {
        if (value.is_object()) {
            node.anchorX = number(member(value, "x"), node.anchorX);
            node.anchorY = number(member(value, "y"), node.anchorY);
        }
    } else if (property == "contentSize") {
        if (value.is_object()) {
            node.width = number(member(value, "width"), node.width);
            node.height = number(member(value, "height"), node.height);
        }
    } else if (property == "skewX") node.skewX = number(value, node.skewX);
    else if (property == "skewY") node.skewY = number(value, node.skewY);
}

} // namespace

bool loadAnimationClip(const std::string& prefabPath, const std::string& ref,
                       ordered_json& clip, AnimationClipInfo& info, std::string& err) {
    fs::path path;
    if (!resolveClipPath(prefabPath, ref, path)) {
        err = "找不到 AnimationClip: " + ref;
        return false;
    }
    if (!parseJsonFile(path, clip, err)) return false;
    if (typeOf(clip) != "cc.AnimationClip") {
        err = "资源不是 cc.AnimationClip: " + path.u8string();
        return false;
    }
    info.path = path.u8string();
    info.name = strOr(member(clip, "_name"), path.stem().u8string());
    info.duration = std::max(0.0, number(member(clip, "_duration")));
    info.sample = std::max(1.0, number(member(clip, "sample"), 60.0));
    info.speed = number(member(clip, "speed"), 1.0);
    info.wrapMode = intOr(member(clip, "wrapMode"), 1);
    return true;
}

bool applyAnimationClip(ordered_json& prefab, const ordered_json& clip,
                        double elapsedSeconds, const AnimationClipInfo& info,
                        AnimationApplyReport& report, std::string& err, int animationRootId) {
    report = AnimationApplyReport{};
    if (!validateNodeGraph(prefab, err)) return false;
    const auto& curveData = member(clip, "curveData");
    if (!curveData.is_object()) return true;
    // Creator 2.4 serializes curve key `frame` values in seconds. `sample` is
    // the editor sampling rate, not a multiplier for the serialized timeline.
    const double time = effectiveTime(elapsedSeconds, info);
    applySection(prefab, curveData, "", time, report, animationRootId);
    const auto& paths = member(curveData, "paths");
    if (paths.is_object()) {
        for (auto it = paths.begin(); it != paths.end(); ++it)
            if (it.value().is_object()) applySection(prefab, it.value(), it.key(), time, report, animationRootId);
    }
    return true;
}

bool applyAnimationOverrides(PrefabTree& tree, const AnimationApplyReport& report,
                             std::string& err, const Bounds* dxWidgetCanvas) {
    bool widgetSizesChanged = false;
    bool widgetTransformsChanged = false;
    for (const AnimationApplyReport::Override& override : report.overrides) {
        auto nodeIt = tree.byIdx.find(override.nodeId);
        if (nodeIt == tree.byIdx.end() || nodeIt->second == nullptr) {
            err = "动画后置应用找不到节点: " + std::to_string(override.nodeId);
            return false;
        }
        Node* node = nodeIt->second;
        if (override.componentId >= 0) {
            Comp* component = nullptr;
            for (Comp& candidate : node->comps) {
                if (candidate.sourceIndex == override.componentId) {
                    component = &candidate;
                    break;
                }
            }
            if (component == nullptr || component->data == nullptr) {
                err = "动画后置应用找不到组件: " + std::to_string(override.componentId);
                return false;
            }
            bool supported = false;
            setComponentProperty(*component->data, override.property, override.value, supported);
            if (!supported) {
                err = "动画后置应用不支持组件属性: " + override.property;
                return false;
            }
            widgetSizesChanged |= component->type == "cc.Widget" &&
                dxwidget::isSizeAnchorField(override.property);
        } else {
            applyNodeOverride(*node, override.property, override.value);
            widgetSizesChanged |= override.property == "contentSize";
            widgetTransformsChanged |= override.property != "opacity" && override.property != "color" &&
                override.property != "contentSize";
        }
    }
    if (!report.overrides.empty() && tree.root != nullptr) {
        if (dxWidgetCanvas && (widgetSizesChanged || widgetTransformsChanged) &&
            refreshDxWidgetDependencies(tree.root, *dxWidgetCanvas, widgetSizesChanged)) {
            // Widget 重新定位后仍保留动画显式驱动的位置、缩放和锚点等属性。
            for (const auto& override : report.overrides) {
                if (override.componentId < 0 && override.property != "contentSize") {
                    applyNodeOverride(*tree.byIdx.at(override.nodeId), override.property, override.value);
                }
            }
        }
        refreshWorldBounds(tree.root);
    }
    return true;
}

std::string defaultAnimationClipRef(const ordered_json& prefab, int nodeId) {
    if (nodeId < 0 || nodeId >= static_cast<int>(prefab.size())) return {};
    for (int id : compIds(prefab, nodeId)) {
        if (id < 0 || id >= static_cast<int>(prefab.size()) || typeOf(prefab[id]) != "cc.Animation") continue;
        const auto& value = member(prefab[id], "_defaultClip");
        const std::string uuid = strOr(member(value, "__uuid__"), "");
        if (!uuid.empty()) return uuid;
        const auto& clips = member(prefab[id], "_clips");
        if (clips.is_array() && !clips.empty()) return strOr(member(clips.front(), "__uuid__"), "");
    }
    return {};
}

} // namespace pr
