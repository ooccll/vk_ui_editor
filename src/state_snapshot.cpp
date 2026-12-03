// state_snapshot.cpp — 静态节点状态导出（对应 state_snapshot.py）
#include "state_snapshot.h"
#include "dx_layout.h"
#include "math_match.h"
#include "json_util.h"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace pr {

namespace {

constexpr double kPi = 3.14159265358979323846;

// 与 CPython 的 math.radians 同序：degrees * (pi / 180)（不能写成 degrees * pi / 180，
// 那是 (degrees * pi) / 180，会差 1 ulp 并传给 cos/sin）
double toRadians(double degrees) { return degrees * (kPi / 180.0); }

// Python _number：极小浮点归零，避免 -0.0 / 1e-17 这类浮点尾巴进入状态
double num2(double v) { return std::fabs(v) < 1e-12 ? 0.0 : v; }

ordered_json vec3(double x, double y, double z) {
    ordered_json o = ordered_json::object();
    o["x"] = num2(x);
    o["y"] = num2(y);
    o["z"] = num2(z);
    return o;
}

ordered_json colorParts(int r, int g, int b, int a) {
    ordered_json o = ordered_json::object();
    o["r"] = r;
    o["g"] = g;
    o["b"] = b;
    o["a"] = a;
    return o;
}

ordered_json quatDict(double x, double y, double z, double w) {
    ordered_json o = ordered_json::object();
    o["x"] = num2(x);
    o["y"] = num2(y);
    o["z"] = num2(z);
    o["w"] = num2(w);
    return o;
}

// 资源引用 → {"uuid": ...}；无 uuid 时返回 null
ordered_json uuidRef(const ordered_json& ref) {
    if (!ref.is_object()) return ordered_json();
    auto it = ref.find("__uuid__");
    if (it == ref.end() || !it->is_string()) return ordered_json();
    const std::string uuid = it->get<std::string>();
    if (uuid.empty()) return ordered_json();
    ordered_json o = ordered_json::object();
    o["uuid"] = uuid;
    return o;
}

// 对应 Python `a or b`：a 为真时取 a，否则取 b
const ordered_json& firstTruthy(const ordered_json& a, const ordered_json& b) {
    return truthy(a) ? a : b;
}

// ---------------------- 组件静态字段表 ----------------------
// 对应 state_snapshot.COMPONENT_V2_FIELD_SOURCES：字段名 → 候选序列化键（首个存在者胜出）
using FieldSpec = std::vector<std::pair<std::string, std::vector<std::string>>>;

const FieldSpec& fieldSpecFor(const std::string& type) {
    static const FieldSpec kEmpty;
    static const std::map<std::string, FieldSpec> kTable = {
        {"cc.Label", {
            {"string", {"_N$string", "_string"}},
            {"fontSize", {"_fontSize"}},
            {"lineHeight", {"_lineHeight"}},
            {"overflow", {"_N$overflow", "_overflow"}},
            {"enableWrapText", {"_enableWrapText"}},
            {"horizontalAlign", {"_N$horizontalAlign"}},
            {"verticalAlign", {"_N$verticalAlign"}},
            {"useSystemFont", {"_isSystemFontUsed"}},
            {"fontFamily", {"_N$fontFamily"}},
            {"cacheMode", {"_N$cacheMode"}},
            {"spacingX", {"_spacingX"}},
            {"underlineHeight", {"_underlineHeight"}},
        }},
        {"cc.RichText", {
            {"string", {"_N$string", "_string"}},
            {"fontSize", {"_N$fontSize", "_fontSize"}},
            {"lineHeight", {"_N$lineHeight"}},
            {"maxWidth", {"_N$maxWidth"}},
            {"horizontalAlign", {"_N$horizontalAlign"}},
            {"useSystemFont", {"_isSystemFontUsed"}},
            {"fontFamily", {"_fontFamily"}},
        }},
        {"cc.Sprite", {
            {"typeValue", {"_type"}},
            {"sizeMode", {"_sizeMode"}},
            {"trimmedMode", {"_isTrimmedMode"}},
            {"fillType", {"_fillType"}},
            {"fillStart", {"_fillStart"}},
            {"fillRange", {"_fillRange"}},
        }},
        {"cc.Widget", {
            {"alignMode", {"alignMode"}},
            {"alignFlags", {"_alignFlags"}},
            {"top", {"_top"}},
            {"bottom", {"_bottom"}},
            {"left", {"_left"}},
            {"right", {"_right"}},
            {"horizontalCenter", {"_horizontalCenter"}},
            {"verticalCenter", {"_verticalCenter"}},
            {"isAbsoluteTop", {"_isAbsTop"}},
            {"isAbsoluteBottom", {"_isAbsBottom"}},
            {"isAbsoluteLeft", {"_isAbsLeft"}},
            {"isAbsoluteRight", {"_isAbsRight"}},
            {"isAbsoluteHorizontalCenter", {"_isAbsHorizontalCenter"}},
            {"isAbsoluteVerticalCenter", {"_isAbsVerticalCenter"}},
            {"originalWidth", {"_originalWidth"}},
            {"originalHeight", {"_originalHeight"}},
        }},
        {"cc.Layout", {
            {"typeValue", {"_N$layoutType"}},
            {"resizeMode", {"_resize"}},
            {"startAxis", {"_N$startAxis"}},
            {"paddingLeft", {"_N$paddingLeft"}},
            {"paddingRight", {"_N$paddingRight"}},
            {"paddingTop", {"_N$paddingTop"}},
            {"paddingBottom", {"_N$paddingBottom"}},
            {"spacingX", {"_N$spacingX"}},
            {"spacingY", {"_N$spacingY"}},
            {"spacingModeX", {"_N$spacingModeX", "_spacingModeX"}},
            {"spacingModeY", {"_N$spacingModeY", "_spacingModeY"}},
            {"verticalDirection", {"_N$verticalDirection"}},
            {"horizontalDirection", {"_N$horizontalDirection"}},
            {"affectedByScale", {"_N$affectedByScale"}},
            {"cellSize", {"_N$cellSize"}},
        }},
        {"cc.LabelOutline", {{"width", {"_width"}}}},
        {"cc.LabelShadow", {{"blur", {"_blur"}}}},
        {"cc.Mask", {
            {"typeValue", {"_type"}},
            {"inverted", {"_N$inverted"}},
            {"alphaThreshold", {"_N$alphaThreshold"}},
            {"spriteFrame", {"_spriteFrame"}},
        }},
        {"cc.SpriteExt", {
            {"sync", {"sync"}},
            {"flippedX", {"flippedX"}},
            {"flippedY", {"flippedY"}},
        }},
    };
    auto it = kTable.find(type);
    return it == kTable.end() ? kEmpty : it->second;
}

bool hasFieldSpec(const std::string& type) {
    return !fieldSpecFor(type).empty();
}

std::vector<std::string> sortedStaticFields(const std::string& type) {
    std::vector<std::string> fields;
    for (const auto& entry : fieldSpecFor(type)) fields.push_back(entry.first);
    std::sort(fields.begin(), fields.end());
    return fields;
}

ordered_json v2ComponentFields(const std::string& type, const ordered_json& data) {
    ordered_json out = ordered_json::object();
    for (const auto& entry : fieldSpecFor(type)) {
        ordered_json value;   // 默认 null（键全部缺失时）
        for (const std::string& key : entry.second) {
            auto it = data.find(key);
            if (it != data.end()) {
                value = *it;
                break;
            }
        }
        if (type == "cc.Layout" && dxlayout::isSpacingModeField(entry.first) && value.is_null()) continue;
        if (value.is_object()) {
            auto uit = value.find("__uuid__");
            if (uit != value.end() && uit->is_string()) {
                ordered_json o = ordered_json::object();
                o["uuid"] = uit->get<std::string>();
                value = o;
            } else {
                ordered_json o = ordered_json::object();
                for (auto it = value.begin(); it != value.end(); ++it) {
                    if (it.key() == "__type__") continue;
                    o[it.key()] = it.value();
                }
                value = o;
            }
        }
        out[entry.first] = value;
    }
    return out;
}

// ---------------------- 世界矩阵 ----------------------

ordered_json worldMatrix(Node* node, double canvasW, double canvasH) {
    double a, b, c, d;
    if (node->hasLinear) {
        a = node->linA;
        b = node->linB;
        c = node->linC;
        d = node->linD;
    } else {
        const double theta = toRadians(node->worldRotationZ);
        const double cosT = msCos(theta);
        const double sinT = msSin(theta);
        a = cosT * node->worldScaleX;
        b = sinT * node->worldScaleX;
        c = -sinT * node->worldScaleY;
        d = cosT * node->worldScaleY;
    }
    ordered_json m = ordered_json::array();
    m.push_back(a); m.push_back(b); m.push_back(0.0); m.push_back(0.0);
    m.push_back(c); m.push_back(d); m.push_back(0.0); m.push_back(0.0);
    m.push_back(0.0); m.push_back(0.0); m.push_back(1.0); m.push_back(0.0);
    m.push_back(node->worldAnchorX - canvasW * 0.5);
    m.push_back(node->worldAnchorY - canvasH * 0.5);
    m.push_back(0.0); m.push_back(1.0);
    return m;
}

ordered_json matrixCorners(const ordered_json& m, Node* node) {
    const double left = -node->anchorX * node->width;
    const double bottom = -node->anchorY * node->height;
    const double points[4][2] = {
        {left, bottom},
        {left + node->width, bottom},
        {left + node->width, bottom + node->height},
        {left, bottom + node->height},
    };
    ordered_json corners = ordered_json::array();
    for (int i = 0; i < 4; i++) {
        const double x = points[i][0];
        const double y = points[i][1];
        ordered_json c = ordered_json::object();
        c["x"] = num2(m[0].get<double>() * x + m[4].get<double>() * y + m[12].get<double>());
        c["y"] = num2(m[1].get<double>() * x + m[5].get<double>() * y + m[13].get<double>());
        corners.push_back(c);
    }
    return corners;
}

ordered_json cornersBounds(const ordered_json& corners) {
    double minX = corners[0]["x"].get<double>();
    double maxX = minX;
    double minY = corners[0]["y"].get<double>();
    double maxY = minY;
    for (const ordered_json& c : corners) {
        const double x = c["x"].get<double>();
        const double y = c["y"].get<double>();
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }
    ordered_json o = ordered_json::object();
    o["x"] = num2(minX);
    o["y"] = num2(minY);
    o["width"] = num2(maxX - minX);
    o["height"] = num2(maxY - minY);
    return o;
}

// ---------------------- 组件状态 ----------------------

ordered_json componentState(Comp& comp, int index, Node* node) {
    const ordered_json& data = comp.json();
    const std::string type = comp.type;

    ordered_json result = ordered_json::object();
    result["type"] = type;
    result["componentIndex"] = index;
    result["sourceObjectIndex"] = comp.sourceIndex;
    result["enabled"] = comp.enabled();
    result["coverage"] = hasFieldSpec(type) ? "static-fields" : "identity-only";

    if (type == "cc.Label") {
        const ordered_json& fontRef = firstTruthy(member(data, "_N$file"), member(data, "_N$font"));
        result["string"] = memberOr(data, "_N$string", memberOr(data, "_string", ordered_json("")));
        result["fontSize"] = memberOr(data, "_fontSize", ordered_json(0));
        result["lineHeight"] = memberOr(data, "_lineHeight", ordered_json(0));
        result["overflow"] = memberOr(data, "_N$overflow", memberOr(data, "_overflow", ordered_json(0)));
        result["enableWrapText"] = truthy(member(data, "_enableWrapText"));
        result["horizontalAlign"] = memberOr(data, "_N$horizontalAlign", ordered_json(0));
        result["verticalAlign"] = memberOr(data, "_N$verticalAlign", ordered_json(0));
        result["useSystemFont"] = truthy(member(data, "_isSystemFontUsed"));
        result["fontFamily"] = memberOr(data, "_N$fontFamily", ordered_json(""));
        const ordered_json font = uuidRef(fontRef);
        if (!font.is_null()) result["font"] = font;
    } else if (type == "cc.RichText") {
        result["string"] = memberOr(data, "_N$string", memberOr(data, "_string", ordered_json("")));
        result["fontSize"] = memberOr(data, "_N$fontSize", memberOr(data, "_fontSize", ordered_json(0)));
        result["lineHeight"] = memberOr(data, "_N$lineHeight", ordered_json(0));
        result["maxWidth"] = memberOr(data, "_N$maxWidth", ordered_json(0));
        result["horizontalAlign"] = memberOr(data, "_N$horizontalAlign", ordered_json(0));
        result["fontFamily"] = memberOr(data, "_fontFamily", ordered_json(""));
        const ordered_json font = uuidRef(firstTruthy(member(data, "_N$file"), member(data, "_N$font")));
        if (!font.is_null()) result["font"] = font;
        const ordered_json atlas = uuidRef(member(data, "_N$imageAtlas"));
        if (!atlas.is_null()) result["imageAtlas"] = atlas;
    } else if (type == "cc.Sprite") {
        result["typeValue"] = memberOr(data, "_type", ordered_json(0));
        result["sizeMode"] = memberOr(data, "_sizeMode", ordered_json(0));
        result["fillType"] = memberOr(data, "_fillType", ordered_json(0));
        result["spriteFrame"] = uuidRef(member(data, "_spriteFrame"));
    } else if (type == "cc.LabelOutline" || type == "cc.LabelShadow") {
        const ordered_json& offset = firstTruthy(member(data, "_N$offset"), member(data, "_offset"));
        const ordered_json& clr = member(data, "_color");
        result["color"] = colorParts(intOr(member(clr, "r"), 255), intOr(member(clr, "g"), 255),
                                     intOr(member(clr, "b"), 255), intOr(member(clr, "a"), 255));
        result["width"] = memberOr(data, "_N$width", memberOr(data, "_width", ordered_json(0)));
        ordered_json off = ordered_json::object();
        off["x"] = memberOr(offset, "x", ordered_json(0));
        off["y"] = memberOr(offset, "y", ordered_json(0));
        result["offset"] = off;
    }

    ordered_json extra = v2ComponentFields(type, data);
    for (auto it = extra.begin(); it != extra.end(); ++it) result[it.key()] = it.value();

    if (type == "cc.RichText" && node != nullptr && node->richLayout != nullptr) {
        const RichLayout& layout = *node->richLayout;
        ordered_json layoutJson = ordered_json::object();
        layoutJson["lineCount"] = static_cast<int>(layout.lines.size());
        ordered_json lineWidths = ordered_json::array();
        for (double width : layout.lineWidths) lineWidths.push_back(num2(width));
        layoutJson["lineWidths"] = lineWidths;
        layoutJson["width"] = num2(layout.width);
        layoutJson["height"] = num2(layout.height);
        result["layout"] = layoutJson;

        ordered_json fragments = ordered_json::array();
        for (const auto& line : layout.lines) {
            for (const RichFragment& fragment : line) {
                ordered_json item = ordered_json::object();
                item["kind"] = fragment.isImage ? "image" : "text";
                item["text"] = fragment.text;
                item["width"] = num2(fragment.width);
                fragments.push_back(item);
            }
        }
        result["fragments"] = fragments;
    }
    return result;
}

} // namespace

std::string prefabUuidOf(const std::string& prefabPath) {
    if (prefabPath.empty()) return "";
    const fs::path metaPath = u8path(prefabPath + ".meta");
    std::error_code ec;
    if (!fs::is_regular_file(metaPath, ec)) return "";
    std::string raw, err;
    if (!readFileBin(metaPath, raw, err)) return "";
    try {
        ordered_json meta = ordered_json::parse(raw);
        return strOr(member(meta, "uuid"), "");
    } catch (const std::exception&) {
        return "";
    }
}

std::vector<std::string> sortedComponentStaticFields(const std::string& type) {
    return sortedStaticFields(type);
}

bool isStaticFieldComponent(const std::string& type) {
    return hasFieldSpec(type);
}

std::string isoNowUtc() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) % 1000;
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));
    return buf;
}

ordered_json buildNodeGeometryState(Node* node, double canvasW, double canvasH) {
    const ordered_json matrix = worldMatrix(node, canvasW, canvasH);
    const ordered_json selfCorners = matrixCorners(matrix, node);
    const double halfTheta = toRadians(node->worldRotationZ * 0.5);

    ordered_json world = ordered_json::object();
    world["position"] = vec3(node->worldAnchorX - canvasW * 0.5,
                             node->worldAnchorY - canvasH * 0.5, 0.0);
    world["matrix"] = matrix;
    ordered_json worldScale = ordered_json::object();
    worldScale["x"] = num2(node->worldScaleX);
    worldScale["y"] = num2(node->worldScaleY);
    worldScale["z"] = num2(node->scaleZ);
    world["scale"] = worldScale;
    world["rotation"] = quatDict(0.0, 0.0, msSin(halfTheta), msCos(halfTheta));
    world["selfCorners"] = selfCorners;
    world["selfBoundingBox"] = cornersBounds(selfCorners);
    ordered_json bbox = ordered_json::object();
    bbox["x"] = num2(node->absLeft - canvasW * 0.5);
    bbox["y"] = num2(node->absBottom - canvasH * 0.5);
    bbox["width"] = num2(node->absWidth);
    bbox["height"] = num2(node->absHeight);
    world["boundingBox"] = bbox;

    ordered_json entry = ordered_json::object();
    entry["opacity"] = num2(node->opacity);
    entry["color"] = colorParts(node->colorR, node->colorG, node->colorB, node->colorA);
    entry["position"] = vec3(node->posX, node->posY, node->posZ);
    entry["scale"] = vec3(node->scaleX, node->scaleY, node->scaleZ);
    entry["eulerAngles"] = vec3(0.0, 0.0, node->eulerZ);
    entry["rotation"] = quatDict(node->quatX, node->quatY, node->quatZ, node->quatW);
    ordered_json size = ordered_json::object();
    size["width"] = num2(node->width);
    size["height"] = num2(node->height);
    entry["contentSize"] = size;
    ordered_json anchor = ordered_json::object();
    anchor["x"] = num2(node->anchorX);
    anchor["y"] = num2(node->anchorY);
    entry["anchorPoint"] = anchor;
    entry["world"] = world;
    return entry;
}

ordered_json buildPreviewState(Node* root, double canvasW, double canvasH,
                               const std::string& prefabPath) {
    ordered_json nodes = ordered_json::array();
    std::map<std::string, int> occurrences;

    std::function<void(Node*, const std::string&, const ordered_json&, bool, int)> visit =
        [&](Node* node, const std::string& parentPath, const ordered_json& parentId,
            bool parentActive, int siblingIndex) {
            const std::string path = parentPath.empty() ? node->name : parentPath + "/" + node->name;
            const int occurrence = occurrences[path]++;
            const std::string nodeId = "node:" + std::to_string(nodes.size());
            const bool activeInHierarchy = parentActive && node->active;

            const auto geometry = buildNodeGeometryState(node, canvasW, canvasH);

            ordered_json comps = ordered_json::array();
            for (size_t i = 0; i < node->comps.size(); i++) {
                comps.push_back(componentState(node->comps[i], static_cast<int>(i), node));
            }

            ordered_json entry = ordered_json::object();
            entry["id"] = nodeId;
            entry["uuid"] = "preview-node:" + std::to_string(node->idx);
            entry["sourceId"] = std::to_string(node->idx);
            entry["name"] = node->name;
            entry["path"] = path;
            entry["pathOccurrence"] = occurrence;
            entry["parentId"] = parentId;
            entry["siblingIndex"] = siblingIndex;
            entry["origin"] = "prefab";
            entry["active"] = node->active;
            entry["activeInHierarchy"] = activeInHierarchy;
            entry.update(geometry);
            entry["components"] = comps;
            nodes.push_back(entry);

            for (size_t i = 0; i < node->children.size(); i++) {
                visit(node->children[i], path, ordered_json(nodeId), activeInHierarchy,
                      static_cast<int>(i));
            }
        };

    visit(root, "", ordered_json(), true, 0);

    ordered_json state = ordered_json::object();
    state["version"] = 2;
    state["schema"] = "prefab-preview-static-node-state";
    state["generatedAt"] = isoNowUtc();
    state["phase"] = "before-render-camera";
    state["prefabUuid"] = prefabUuidOf(prefabPath);
    state["width"] = static_cast<int>(canvasW);
    state["height"] = static_cast<int>(canvasH);
    state["nodeSource"] = "prefab-preview-static-tree";
    state["coordinateNormalization"] =
        "preview canvas is Y-up with origin at the canvas bottom-left; "
        "the Cocos host is identity at canvas center, so preview minus half the "
        "canvas equals Cocos world; z stays 0 in the 2D preview model";
    state["nodes"] = nodes;
    return state;
}

} // namespace pr
