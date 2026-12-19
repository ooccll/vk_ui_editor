// state_compare.cpp — 引擎参考态 vs 本工具预览态的逐字段比较
#include "state_compare.h"
#include "dx_layout.h"
#include "json_util.h"
#include "pipeline.h"
#include "state_snapshot.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace pr {

namespace {

constexpr double kTolerance = 1e-3;

const char* kNODE_FIELDS[] = {"name", "active", "activeInHierarchy", "opacity", "color",
                              "position", "scale", "rotation", "contentSize", "anchorPoint"};
const int kWORLD_MATRIX_XY[] = {0, 1, 4, 5, 12, 13};
const char* kSELF_BOUND_KEYS[] = {"x", "y", "width", "height"};
const char* kUUID_FIELDS[] = {"font", "spriteFrame", "imageAtlas"};
const char* kRICH_LAYOUT_FIELDS[] = {"lineCount", "width", "height"};

bool isGeometryField(const std::string& field) {
    return field == "position" || field == "contentSize";
}

// 对应 state_compare_v2._same
bool jsonSame(const ordered_json& a, const ordered_json& b, double tolerance) {
    const bool aBool = a.is_boolean();
    const bool bBool = b.is_boolean();
    const bool aNum = a.is_number() || aBool;
    const bool bNum = b.is_number() || bBool;
    if (aNum && bNum) {
        if (aBool && bBool) return a.get<bool>() == b.get<bool>();
        const double av = aBool ? (a.get<bool>() ? 1.0 : 0.0) : a.get<double>();
        const double bv = bBool ? (b.get<bool>() ? 1.0 : 0.0) : b.get<double>();
        // Python 在 bool 与数值之间走 ==（True == 1）
        if (aBool != bBool) return av == bv;
        return std::fabs(av - bv) <= tolerance;
    }
    if (a.is_object() && b.is_object()) {
        if (a.size() != b.size()) return false;
        for (auto it = a.begin(); it != a.end(); ++it) {
            auto jt = b.find(it.key());
            if (jt == b.end()) return false;
            if (!jsonSame(it.value(), *jt, tolerance)) return false;
        }
        return true;
    }
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); i++) {
            if (!jsonSame(a[i], b[i], tolerance)) return false;
        }
        return true;
    }
    if (a.is_string() && b.is_string()) {
        return a.get_ref<const std::string&>() == b.get_ref<const std::string&>();
    }
    if (a.is_null() || b.is_null()) return a.is_null() && b.is_null();
    return a == b;
}

// 对应 state_compare_v2._contains_none
bool containsNone(const ordered_json& value) {
    if (value.is_null()) return true;
    if (value.is_object() || value.is_array()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (containsNone(it.value())) return true;
        }
    }
    return false;
}

// 对应 state_compare_v2._delta
double numericDelta(const ordered_json& a, const ordered_json& b) {
    if (!a.is_number() || !b.is_number()) return 0.0;
    return std::fabs(a.get<double>() - b.get<double>());
}

using Counters = std::map<std::string, long>;

// Python Counter.most_common() 的等价输出：计数降序，同计数按键升序（确定）
ordered_json countersToJson(const Counters& counters) {
    std::vector<std::pair<std::string, long>> items(counters.begin(), counters.end());
    std::sort(items.begin(), items.end(), [](const auto& x, const auto& y) {
        if (x.second != y.second) return x.second > y.second;
        return x.first < y.first;
    });
    ordered_json out = ordered_json::object();
    for (const auto& item : items) out[item.first] = item.second;
    return out;
}

std::vector<std::string> nodeFieldList() {
    return std::vector<std::string>(std::begin(kNODE_FIELDS), std::end(kNODE_FIELDS));
}

// 对应 state_diff._geometry_magnitude
void geometryMagnitude(const std::string& field, const ordered_json& reference,
                       const ordered_json& preview, ordered_json& delta, std::string& band) {
    const char* axes[2] = {field == "position" ? "x" : "width",
                           field == "position" ? "y" : "height"};
    delta = ordered_json();
    if (!reference.is_object() || !preview.is_object()) {
        band = "unavailable";
        return;
    }
    double maxDelta = 0.0;
    for (const ordered_json* value : {&reference, &preview}) {
        for (const char* axis : axes) {
            auto it = value->find(axis);
            if (it == value->end() || !it->is_number()) {
                band = "unavailable";
                return;
            }
            const double number = it->get<double>();
            if (!std::isfinite(number)) {
                band = "unavailable";
                return;
            }
        }
    }
    for (const char* axis : axes) {
        maxDelta = std::max(maxDelta, std::fabs(reference[axis].get<double>()
                                               - preview[axis].get<double>()));
    }
    delta = maxDelta;
    if (maxDelta <= 1e-3) band = "nonXYOrStructure";
    else if (maxDelta <= 0.01 + 1e-12) band = "upTo0.01";
    else if (maxDelta <= 1.0) band = "upTo1";
    else if (maxDelta <= 10.0) band = "upTo10";
    else band = "over10";
}

bool isDigitCp(uint32_t cp) {
    return (cp >= '0' && cp <= '9')
        || (cp >= 0xFF10 && cp <= 0xFF19);   // 全角数字
}

// 对应 state_diff._text_kind
std::string textKind(const std::string& text) {
    if (text.empty()) return "empty";
    bool hasCjk = false, hasDigit = false, hasAlpha = false;
    for (uint32_t cp : utf8ToCodepoints(text)) {
        if (cp >= 0x3400 && cp <= 0x9FFF) hasCjk = true;
        if (isDigitCp(cp)) hasDigit = true;
        if (cp < 0x80 && std::isalpha(static_cast<unsigned char>(cp))) hasAlpha = true;
    }
    if (hasCjk && (hasDigit || hasAlpha)) return "mixed";
    if (hasCjk) return "cjk";
    if (hasDigit && !hasAlpha) return "numeric";
    if (hasAlpha) return "ascii";
    return "symbol";
}

std::string jsonKey(const ordered_json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_integer()) return std::to_string(value.get<int64_t>());
    if (value.is_number_unsigned()) return std::to_string(value.get<uint64_t>());
    if (value.is_number_float()) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%g", value.get<double>());
        return buffer;
    }
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    if (value.is_null()) return "None";
    return value.dump();
}

// 字体度量聚合（对应 state_diff._record_font_metric）
struct FontMetrics {
    std::map<std::string, ordered_json> byFont;          // key: uuid|fontSize
    std::map<std::string, ordered_json> byText;          // key: uuid|fontSize|text
    std::map<std::string, ordered_json> byKind;          // key: uuid|fontSize|kind
};

ordered_json metricItem(const std::string& fontUuid, const ordered_json& fontSize,
                        const std::string& text, const std::string& kind) {
    ordered_json item = ordered_json::object();
    item["fontUuid"] = fontUuid;
    item["fontSize"] = fontSize;
    item["text"] = text;
    item["textKind"] = kind;
    item["labels"] = 0;
    item["widthMismatches"] = 0;
    item["absoluteWidthError"] = 0.0;
    item["signedWidthError"] = 0.0;
    item["examples"] = ordered_json::array();
    return item;
}

void recordFontMetric(FontMetrics& metrics, const ordered_json& cocosComponent,
                      const ordered_json& previewComponent, const ordered_json& cocosNode,
                      const ordered_json& previewNode) {
    const ordered_json& cocosFont = member(cocosComponent, "font");
    const ordered_json& previewFont = member(previewComponent, "font");
    const ordered_json& font = truthy(cocosFont) ? cocosFont
        : (truthy(previewFont) ? previewFont : ordered_json::object());
    const std::string fontUuid = font.is_object() ? strOr(member(font, "uuid"), "") : "";

    ordered_json fontSize = member(cocosComponent, "fontSize");
    if (fontSize.is_null()) fontSize = member(previewComponent, "fontSize");
    if (fontSize.is_null()) fontSize = 0;

    // Python: str(cocos.get("string", preview.get("string", "")) or "")
    const std::string text = cocosComponent.contains("string")
        ? strOr(member(cocosComponent, "string"), "")
        : strOr(member(previewComponent, "string"), "");
    const std::string kind = textKind(text);

    const std::string fontKey = fontUuid + "|" + jsonKey(fontSize);
    auto fontIt = metrics.byFont.find(fontKey);
    if (fontIt == metrics.byFont.end()) {
        ordered_json item = ordered_json::object();
        item["fontUuid"] = fontUuid;
        item["fontSize"] = fontSize;
        item["labels"] = 0;
        item["widthMismatches"] = 0;
        item["absoluteWidthError"] = 0.0;
        item["signedWidthError"] = 0.0;
        item["examples"] = ordered_json::array();
        fontIt = metrics.byFont.emplace(fontKey, std::move(item)).first;
    }

    const std::string textKey = fontUuid + "|" + jsonKey(fontSize) + "|" + text;
    auto textIt = metrics.byText.find(textKey);
    if (textIt == metrics.byText.end()) {
        textIt = metrics.byText.emplace(textKey, metricItem(fontUuid, fontSize, text, kind)).first;
    }
    const std::string kindKey = fontUuid + "|" + jsonKey(fontSize) + "|" + kind;
    auto kindIt = metrics.byKind.find(kindKey);
    if (kindIt == metrics.byKind.end()) {
        kindIt = metrics.byKind.emplace(kindKey, metricItem(fontUuid, fontSize, "", kind)).first;
    }
    kindIt->second["textKind"] = kind;

    ordered_json& fontItem = fontIt->second;
    ordered_json& textItem = textIt->second;
    ordered_json& kindItem = kindIt->second;
    fontItem["labels"] = fontItem["labels"].get<long>() + 1;
    textItem["labels"] = textItem["labels"].get<long>() + 1;
    kindItem["labels"] = kindItem["labels"].get<long>() + 1;

    const double cocosWidth = numOr(member(member(cocosNode, "contentSize"), "width"), 0.0);
    const double previewWidth = numOr(member(member(previewNode, "contentSize"), "width"), 0.0);
    const double delta = previewWidth - cocosWidth;
    if (std::fabs(delta) <= 1e-3) return;
    for (ordered_json* target : {&fontItem, &textItem, &kindItem}) {
        (*target)["widthMismatches"] = (*target)["widthMismatches"].get<long>() + 1;
        (*target)["absoluteWidthError"] = (*target)["absoluteWidthError"].get<double>()
                                        + std::fabs(delta);
        (*target)["signedWidthError"] = (*target)["signedWidthError"].get<double>() + delta;
    }
    ordered_json example = ordered_json::object();
    example["path"] = strOr(member(previewNode, "path"), "");
    example["text"] = text;
    example["cocosWidth"] = cocosWidth;
    example["previewWidth"] = previewWidth;
    const size_t limits[3] = {5, 3, 3};
    ordered_json* targets[3] = {&fontItem, &textItem, &kindItem};
    for (int i = 0; i < 3; i++) {
        ordered_json& examples = targets[i]->operator[]("examples");
        if (examples.size() < limits[i]) examples.push_back(example);
    }
}

// 组件配对（对应 state_compare_v2._match_components）
struct ComponentPair {
    const ordered_json* cocos = nullptr;
    const ordered_json* preview = nullptr;
};

std::map<std::string, std::vector<const ordered_json*>> componentsByType(const ordered_json& components) {
    std::map<std::string, std::vector<const ordered_json*>> grouped;
    if (!components.is_array()) return grouped;
    for (const ordered_json& component : components) {
        grouped[strOr(member(component, "type"), "")].push_back(&component);
    }
    return grouped;
}

struct ComponentKey {
    int sourceIndex;
    std::string type;
    long componentIndex;
    bool operator<(const ComponentKey& o) const {
        if (sourceIndex != o.sourceIndex) return sourceIndex < o.sourceIndex;
        if (type != o.type) return type < o.type;
        return componentIndex < o.componentIndex;
    }
};

ComponentKey componentKey(const ordered_json& component) {
    ComponentKey key;
    key.sourceIndex = intOr(member(component, "sourceObjectIndex"), -1);
    key.type = strOr(member(component, "type"), "");
    key.componentIndex = intOr(member(component, "componentIndex"), 0);
    return key;
}

std::vector<ComponentPair> matchComponents(const ordered_json& cocosComponents,
                                           const ordered_json& previewComponents) {
    std::vector<ComponentPair> pairs;
    std::set<ComponentKey> usedCocos, usedPreview;

    // 参考实现用字典推导建索引：同一下标重复出现时后者覆盖前者
    std::map<int, const ordered_json*> cocosByIndex, previewByIndex;
    if (cocosComponents.is_array()) {
        for (const ordered_json& component : cocosComponents) {
            const int index = intOr(member(component, "sourceObjectIndex"), -1);
            if (index != -1) cocosByIndex[index] = &component;
        }
    }
    if (previewComponents.is_array()) {
        for (const ordered_json& component : previewComponents) {
            const int index = intOr(member(component, "sourceObjectIndex"), -1);
            if (index != -1) previewByIndex[index] = &component;
        }
    }
    for (const auto& kv : cocosByIndex) {
        auto it = previewByIndex.find(kv.first);
        if (it == previewByIndex.end()) continue;
        if (strOr(member(*kv.second, "type"), "") != strOr(member(*it->second, "type"), "")) {
            // 槽位错位：交给同类型顺序配对兜底
            continue;
        }
        pairs.push_back(ComponentPair{kv.second, it->second});
        usedCocos.insert(componentKey(*kv.second));
        usedPreview.insert(componentKey(*it->second));
    }
    const auto cocosTypes = componentsByType(cocosComponents);
    const auto previewTypes = componentsByType(previewComponents);
    for (const auto& kv : cocosTypes) {
        std::vector<const ordered_json*> cocosLeft, previewLeft;
        for (const ordered_json* component : kv.second) {
            if (!usedCocos.count(componentKey(*component))) cocosLeft.push_back(component);
        }
        auto previewIt = previewTypes.find(kv.first);
        if (previewIt != previewTypes.end()) {
            for (const ordered_json* component : previewIt->second) {
                if (!usedPreview.count(componentKey(*component))) previewLeft.push_back(component);
            }
        }
        const size_t count = std::min(cocosLeft.size(), previewLeft.size());
        for (size_t i = 0; i < count; i++) {
            pairs.push_back(ComponentPair{cocosLeft[i], previewLeft[i]});
        }
    }
    return pairs;
}

// 对应 state_compare_v2._compare_uuid_field
bool compareUuidField(const std::string& field, const ordered_json& cocosValue,
                      const ordered_json& previewValue, std::string& decision,
                      std::pair<std::string, std::string>& values, std::string& ignoreCategory) {
    const std::string cocosUuid = cocosValue.is_object()
        ? strOr(member(cocosValue, "uuid"), "") : "";
    const std::string previewUuid = previewValue.is_object()
        ? strOr(member(previewValue, "uuid"), "") : "";
    if (cocosUuid.empty() && !previewUuid.empty()) {
        decision = "ignore";
        ignoreCategory = "component:" + field + "SnapshotMissing";
        return false;
    }
    decision = "compare";
    values = {cocosUuid, previewUuid};
    return true;
}

struct CompareResult {
    ordered_json result;
    Counters totals;
    Counters coverage;
};

} // namespace

ordered_json compareStatesV2(const ordered_json& cocosState, const ordered_json& previewState) {
    const ordered_json& cocosNodes = member(cocosState, "nodes");
    const ordered_json& previewNodes = member(previewState, "nodes");

    std::vector<const ordered_json*> generated, cocosStatic;
    for (const ordered_json& node : cocosNodes) {
        if (strOr(member(node, "origin"), "") == "richtext-generated") generated.push_back(&node);
        else cocosStatic.push_back(&node);
    }

    std::map<std::string, const ordered_json*> cocosBySid, previewBySid;
    for (const ordered_json* node : cocosStatic) {
        const ordered_json& sid = member(*node, "sourceId");
        if (sid.is_null()) continue;
        cocosBySid.emplace(jsonKey(sid), node);
    }
    for (const ordered_json& node : previewNodes) {
        const ordered_json& sid = member(node, "sourceId");
        if (sid.is_null()) continue;
        previewBySid.emplace(jsonKey(sid), &node);
    }

    std::vector<std::pair<const ordered_json*, const ordered_json*>> matched;
    Counters matchedBy;
    std::set<const ordered_json*> usedPreview;
    for (const auto& kv : cocosBySid) {
        auto it = previewBySid.find(kv.first);
        if (it == previewBySid.end()) continue;
        matched.emplace_back(kv.second, it->second);
        usedPreview.insert(it->second);
        matchedBy["sourceId"]++;
    }

    std::vector<const ordered_json*> onlyCocos;
    std::map<std::string, std::vector<const ordered_json*>> previewByPath;
    for (const ordered_json& node : previewNodes) {
        if (usedPreview.count(&node)) continue;
        previewByPath[strOr(member(node, "path"), "") + "|" + jsonKey(member(node, "pathOccurrence"))]
            .push_back(&node);
    }
    std::set<const ordered_json*> matchedCocos;
    for (const auto& pair : matched) matchedCocos.insert(pair.first);
    for (const ordered_json* node : cocosStatic) {
        if (matchedCocos.count(node)) continue;
        if (!member(*node, "sourceId").is_null()) {
            onlyCocos.push_back(node);
            continue;
        }
        const std::string key = strOr(member(*node, "path"), "") + "|"
                              + jsonKey(member(*node, "pathOccurrence"));
        auto it = previewByPath.find(key);
        if (it != previewByPath.end() && !it->second.empty()) {
            const ordered_json* match = it->second.front();
            it->second.erase(it->second.begin());
            matched.emplace_back(node, match);
            usedPreview.insert(match);
            matchedBy["pathOccurrenceFallback"]++;
        } else {
            onlyCocos.push_back(node);
        }
    }
    std::vector<const ordered_json*> extraPreview;
    for (const ordered_json& node : previewNodes) {
        if (!usedPreview.count(&node)) extraPreview.push_back(&node);
    }

    Counters totals, coverage, geometryBands;
    ordered_json examples = ordered_json::array();
    ordered_json geometryExamples = ordered_json::array();
    ordered_json worldExamples = ordered_json::array();
    double maxMatrixXyDelta = 0.0;
    double maxSelfBoundsDelta = 0.0;
    FontMetrics fontMetrics;

    auto addExample = [&](const ordered_json& node, const std::string& category,
                          const ordered_json& cocosValue, const ordered_json& previewValue) {
        if (examples.size() >= 40) return;
        ordered_json example = ordered_json::object();
        example["sourceId"] = member(node, "sourceId");
        example["path"] = strOr(member(node, "path"), "");
        example["occurrence"] = member(node, "pathOccurrence");
        example["category"] = category;
        example["cocos"] = cocosValue;
        example["preview"] = previewValue;
        examples.push_back(example);
    };

    for (const auto& pair : matched) {
        const ordered_json& cocosNode = *pair.first;
        const ordered_json& previewNode = *pair.second;
        for (const std::string& field : nodeFieldList()) {
            const ordered_json& cocosValue = member(cocosNode, field.c_str());
            const ordered_json& previewValue = member(previewNode, field.c_str());
            if (cocosValue.is_null() || previewValue.is_null()) {
                coverage["nodeFieldUnavailable:" + field]++;
                continue;
            }
            if (jsonSame(cocosValue, previewValue, kTolerance)) continue;
            totals[field]++;
            addExample(cocosNode, field, cocosValue, previewValue);
            if (isGeometryField(field)) {
                ordered_json delta;
                std::string band;
                geometryMagnitude(field, cocosValue, previewValue, delta, band);
                geometryBands[band]++;
                ordered_json item = ordered_json::object();
                item["path"] = strOr(member(cocosNode, "path"), "");
                item["occurrence"] = member(cocosNode, "pathOccurrence");
                item["category"] = field;
                item["maxAbsDelta"] = delta;
                item["band"] = band;
                item["cocos"] = cocosValue;
                item["preview"] = previewValue;
                geometryExamples.push_back(item);
            }
        }

        const ordered_json& cocosWorld = member(cocosNode, "world");
        const ordered_json& previewWorld = member(previewNode, "world");
        const ordered_json& cocosMatrix = member(cocosWorld, "matrix");
        const ordered_json& previewMatrix = member(previewWorld, "matrix");
        if (cocosMatrix.is_array() && previewMatrix.is_array()
            && cocosMatrix.size() == previewMatrix.size()) {
            double xyDelta = 0.0;
            for (int index : kWORLD_MATRIX_XY) {
                if (static_cast<size_t>(index) >= cocosMatrix.size()) continue;
                xyDelta = std::max(xyDelta, numericDelta(cocosMatrix[index], previewMatrix[index]));
            }
            maxMatrixXyDelta = std::max(maxMatrixXyDelta, xyDelta);
            if (xyDelta > 1e-3) {
                totals["world:matrixXY"]++;
                if (worldExamples.size() < 20) {
                    ordered_json item = ordered_json::object();
                    item["sourceId"] = member(cocosNode, "sourceId");
                    item["path"] = strOr(member(cocosNode, "path"), "");
                    item["maxXYDelta"] = xyDelta;
                    ordered_json cocosTranslation = ordered_json::array();
                    if (cocosMatrix.size() > 13) {
                        cocosTranslation.push_back(cocosMatrix[12]);
                        cocosTranslation.push_back(cocosMatrix[13]);
                    }
                    ordered_json previewTranslation = ordered_json::array();
                    if (previewMatrix.size() > 13) {
                        previewTranslation.push_back(previewMatrix[12]);
                        previewTranslation.push_back(previewMatrix[13]);
                    }
                    item["cocosTranslation"] = cocosTranslation;
                    item["previewTranslation"] = previewTranslation;
                    worldExamples.push_back(item);
                }
            }
            coverage["worldMatrixZPlaneSkipped"]++;
        } else {
            coverage["worldMatrixUnavailable"]++;
        }

        const ordered_json& cocosSelf = member(cocosWorld, "selfBoundingBox");
        const ordered_json& previewSelf = member(previewWorld, "selfBoundingBox");
        if (cocosSelf.is_object() && previewSelf.is_object()) {
            double boundsDelta = 0.0;
            for (const char* key : kSELF_BOUND_KEYS) {
                boundsDelta = std::max(boundsDelta, numericDelta(member(cocosSelf, key),
                                                                 member(previewSelf, key)));
            }
            maxSelfBoundsDelta = std::max(maxSelfBoundsDelta, boundsDelta);
            if (boundsDelta > 1e-3) {
                totals["world:selfBoundingBox"]++;
                if (worldExamples.size() < 40) {
                    ordered_json item = ordered_json::object();
                    item["sourceId"] = member(cocosNode, "sourceId");
                    item["path"] = strOr(member(cocosNode, "path"), "");
                    item["selfBoundsDelta"] = boundsDelta;
                    item["cocos"] = cocosSelf;
                    item["preview"] = previewSelf;
                    worldExamples.push_back(item);
                }
            }
        } else {
            coverage["selfBoundingBoxUnavailable"]++;
        }
        coverage["subtreeBoundingBoxUnsupported"]++;
        coverage["trsPositionConvention"]++;

        const ordered_json& cocosComponents = member(cocosNode, "components");
        const ordered_json& previewComponents = member(previewNode, "components");
        for (const ComponentPair& componentPair : matchComponents(cocosComponents, previewComponents)) {
            const ordered_json& cocosComponent = *componentPair.cocos;
            const ordered_json& previewComponent = *componentPair.preview;
            const std::string componentType = strOr(member(cocosComponent, "type"), "");
            const std::string pairedType = strOr(member(previewComponent, "type"), "");
            if (componentType != pairedType) {
                totals["component:typeMismatch"]++;
                addExample(cocosNode, "component:typeMismatch", componentType, pairedType);
                continue;
            }
            if (isStaticFieldComponent(componentType)
                && !member(cocosComponent, "enabled").is_null()) {
                if (!jsonSame(member(cocosComponent, "enabled"),
                              member(previewComponent, "enabled"), kTolerance)) {
                    totals["component:" + componentType + ":enabled"]++;
                }
            }
            for (const std::string& field : sortedComponentStaticFields(componentType)) {
                bool isUuidField = false;
                for (const char* uuidField : kUUID_FIELDS) {
                    if (field == uuidField) { isUuidField = true; break; }
                }
                if (isUuidField) continue;   // 资源引用字段由下面的 uuid 循环处理
                if (componentType == "cc.Layout" && dxlayout::isSpacingModeField(field) &&
                    !cocosComponent.contains(field) && !previewComponent.contains(field)) continue;
                if (!cocosComponent.contains(field) || !previewComponent.contains(field)) {
                    coverage["componentFieldUnavailable"]++;
                    continue;
                }
                if (containsNone(member(cocosComponent, field.c_str()))
                    || containsNone(member(previewComponent, field.c_str()))) {
                    coverage["componentFieldNoneValue"]++;
                    continue;
                }
                if (!jsonSame(member(cocosComponent, field.c_str()),
                              member(previewComponent, field.c_str()), kTolerance)) {
                    totals["component:" + componentType + ":" + field]++;
                    addExample(cocosNode, "component:" + componentType + ":" + field,
                               member(cocosComponent, field.c_str()),
                               member(previewComponent, field.c_str()));
                }
            }
            for (const char* uuidField : kUUID_FIELDS) {
                const ordered_json& cocosValue = member(cocosComponent, uuidField);
                const ordered_json& previewValue = member(previewComponent, uuidField);
                if (cocosValue.is_null() && previewValue.is_null()) continue;
                std::string decision, ignoreCategory;
                std::pair<std::string, std::string> values;
                compareUuidField(uuidField, cocosValue, previewValue, decision, values,
                                 ignoreCategory);
                if (decision == "ignore") {
                    coverage[ignoreCategory]++;
                    continue;
                }
                if (values.first != values.second) {
                    totals["component:" + componentType + ":" + std::string(uuidField) + ":uuid"]++;
                }
            }
            if (componentType == "cc.RichText") {
                const ordered_json& cocosLayout = member(cocosComponent, "layout");
                const ordered_json& previewLayout = member(previewComponent, "layout");
                for (const char* field : kRICH_LAYOUT_FIELDS) {
                    if (!cocosLayout.contains(field) || !previewLayout.contains(field)) {
                        coverage["componentFieldUnavailable"]++;
                        continue;
                    }
                    if (containsNone(member(cocosLayout, field))
                        || containsNone(member(previewLayout, field))) {
                        coverage["componentFieldNoneValue"]++;
                        continue;
                    }
                    if (!jsonSame(member(cocosLayout, field), member(previewLayout, field),
                                  kTolerance)) {
                        totals["component:cc.RichText:layout." + std::string(field)]++;
                        addExample(cocosNode, "component:cc.RichText:layout." + std::string(field),
                                   member(cocosLayout, field), member(previewLayout, field));
                    }
                }
                const ordered_json& cocosWidths = member(cocosLayout, "lineWidths");
                const ordered_json& previewWidths = member(previewLayout, "lineWidths");
                if (cocosWidths.is_array() && previewWidths.is_array()) {
                    if (cocosWidths.size() != previewWidths.size()) {
                        totals["component:cc.RichText:layout.lineWidthCount"]++;
                    } else {
                        for (size_t i = 0; i < cocosWidths.size(); i++) {
                            if (numericDelta(cocosWidths[i], previewWidths[i]) > 1e-3) {
                                totals["component:cc.RichText:layout.lineWidths"]++;
                                break;
                            }
                        }
                    }
                } else {
                    coverage["componentFieldUnavailable"]++;
                }
            } else if (componentType == "cc.Label") {
                recordFontMetric(fontMetrics, cocosComponent, previewComponent, cocosNode,
                                 previewNode);
            }
        }

        const auto cocosTypes = componentsByType(cocosComponents);
        const auto previewTypes = componentsByType(previewComponents);
        for (const auto& kv : cocosTypes) {
            if (previewTypes.count(kv.first)) continue;
            bool allRuntimeInjected = true;
            for (const ordered_json* instance : kv.second) {
                if (!member(*instance, "sourceObjectIndex").is_null()) {
                    allRuntimeInjected = false;
                    break;
                }
            }
            if (allRuntimeInjected) {
                coverage["component:" + kv.first + ":runtimeInjected"]++;
                continue;
            }
            totals["component:" + kv.first + ":presence"]++;
        }
        for (const auto& kv : previewTypes) {
            if (!cocosTypes.count(kv.first)) coverage["component:" + kv.first + ":previewOnly"]++;
        }
    }

    // RichText 生成子层（对应 _compare_generated_layer）
    ordered_json generatedLayer = ordered_json::object();
    {
        Counters categories;
        std::map<std::string, std::vector<std::tuple<long, std::string, std::string>>> segments;
        for (const ordered_json* node : generated) {
            const ordered_json& info = member(*node, "generated");
            const std::string owner = jsonKey(member(info, "ownerNodeId"));
            if (owner == "None" || owner.empty()) {
                categories["ownerUnidentified"]++;
                continue;
            }
            for (const ordered_json& component : member(*node, "components")) {
                if (strOr(member(component, "type"), "") != "cc.Label") continue;
                const std::string text = strOr(member(component, "string"), "");
                segments[owner + "|" + jsonKey(member(info, "ownerComponentIndex"))].emplace_back(
                    intOr(member(info, "segmentIndex"), 0),
                    strOr(member(info, "kind"), ""), text);
                break;
            }
        }
        std::map<std::string, const ordered_json*> previewByCocosId;
        for (const auto& pair : matched) {
            previewByCocosId[jsonKey(member(*pair.first, "id"))] = pair.second;
        }
        long previewFragments = 0;
        for (auto& kv : segments) {
            auto& list = kv.second;
            std::sort(list.begin(), list.end(),
                      [](const auto& x, const auto& y) { return std::get<0>(x) < std::get<0>(y); });
            const std::string owner = kv.first.substr(0, kv.first.find('|'));
            auto it = previewByCocosId.find(owner);
            if (it == previewByCocosId.end()) {
                categories["ownerNodeUnmatched"] += static_cast<long>(list.size());
                continue;
            }
            const ordered_json* rich = nullptr;
            for (const ordered_json& component : member(*it->second, "components")) {
                if (strOr(member(component, "type"), "") == "cc.RichText") {
                    rich = &component;
                    break;
                }
            }
            const ordered_json& fragments = rich != nullptr
                ? member(*rich, "fragments") : ordered_json();
            previewFragments += static_cast<long>(fragments.size());
            std::vector<std::string> kinds, previewKinds;
            std::vector<std::string> cocosTexts, previewTexts;
            for (const auto& entry : list) kinds.push_back(std::get<1>(entry));
            for (const ordered_json& fragment : fragments) {
                previewKinds.push_back(strOr(member(fragment, "kind"), ""));
            }
            for (const auto& entry : list) {
                const ordered_json& text = std::get<2>(entry);
                if (text != "None") cocosTexts.push_back(text);
            }
            for (const ordered_json& fragment : fragments) {
                const ordered_json& text = member(fragment, "text");
                if (!text.is_null()) previewTexts.push_back(strOr(text, ""));
            }
            for (const char* kind : {"text", "image"}) {
                const long cocosCount = static_cast<long>(std::count(kinds.begin(), kinds.end(), kind));
                const long previewCount = static_cast<long>(
                    std::count(previewKinds.begin(), previewKinds.end(), kind));
                if (cocosCount != previewCount) categories[std::string(kind) + "FragmentCount"]++;
            }
            const bool kindSequenceMismatch = kinds != previewKinds;
            if (kindSequenceMismatch) categories["kindSequence"]++;
            if (cocosTexts != previewTexts && !kindSequenceMismatch) categories["textSequence"]++;
        }
        generatedLayer["cocosNodes"] = static_cast<long>(generated.size());
        generatedLayer["previewFragments"] = previewFragments;
        generatedLayer["categories"] = countersToJson(categories);
    }

    for (const auto& kv : generatedLayer["categories"].items()) {
        totals["generated:" + kv.key()] += kv.value().get<long>();
    }
    if (!onlyCocos.empty()) totals["node:missing_in_preview"] += static_cast<long>(onlyCocos.size());
    if (!extraPreview.empty()) totals["node:extra_in_preview"] += static_cast<long>(extraPreview.size());

    long mismatchCount = 0;
    for (const auto& kv : totals) mismatchCount += kv.second;

    // 几何量级：取最大局部 XY/尺寸差
    double maxGeometryDelta = 0.0;
    for (const ordered_json& item : geometryExamples) {
        if (item["maxAbsDelta"].is_number()) {
            maxGeometryDelta = std::max(maxGeometryDelta, item["maxAbsDelta"].get<double>());
        }
    }
    std::vector<ordered_json> sortedGeometry(geometryExamples.begin(), geometryExamples.end());
    std::stable_sort(sortedGeometry.begin(), sortedGeometry.end(),
                     [](const ordered_json& x, const ordered_json& y) {
                         return numOr(member(x, "maxAbsDelta"), 0.0)
                              > numOr(member(y, "maxAbsDelta"), 0.0);
                     });
    ordered_json largestGeometry = ordered_json::array();
    for (size_t i = 0; i < sortedGeometry.size() && i < 20; i++) {
        largestGeometry.push_back(sortedGeometry[i]);
    }

    auto sortMetrics = [](std::map<std::string, ordered_json>& table) {
        std::vector<ordered_json> items;
        for (auto& kv : table) items.push_back(kv.second);
        std::stable_sort(items.begin(), items.end(),
                         [](const ordered_json& x, const ordered_json& y) {
                             const long mx = intOr(member(x, "widthMismatches"), 0);
                             const long my = intOr(member(y, "widthMismatches"), 0);
                             if (mx != my) return mx > my;
                             return numOr(member(x, "absoluteWidthError"), 0.0)
                                  > numOr(member(y, "absoluteWidthError"), 0.0);
                         });
        ordered_json out = ordered_json::array();
        for (auto& item : items) out.push_back(item);
        return out;
    };

    ordered_json result = ordered_json::object();
    result["schema"] = "static-state-compare-v2";
    result["cocosNodes"] = static_cast<long>(cocosNodes.size());
    result["cocosStaticNodes"] = static_cast<long>(cocosStatic.size());
    result["previewNodes"] = static_cast<long>(previewNodes.size());
    result["commonNodes"] = static_cast<long>(matched.size());
    result["matchedBy"] = countersToJson(matchedBy);
    result["missingInPreview"] = static_cast<long>(onlyCocos.size());
    result["extraInPreview"] = static_cast<long>(extraPreview.size());
    result["mismatchCount"] = mismatchCount;
    result["mismatchCategories"] = countersToJson(totals);
    result["ignoredCategories"] = ordered_json::object();
    result["coverageCategories"] = countersToJson(coverage);

    ordered_json geometry = ordered_json::object();
    geometry["units"] = "local XY/content-size units; excludes Z, scale and anchors";
    geometry["bands"] = countersToJson(geometryBands);
    geometry["maxLocalXYOrSizeDelta"] = maxGeometryDelta;
    geometry["largestDifferences"] = largestGeometry;
    result["geometryMagnitude"] = geometry;

    ordered_json world = ordered_json::object();
    world["units"] = "Cocos world XY; matrix z plane and subtree bounds are not compared";
    world["maxMatrixXYDelta"] = maxMatrixXyDelta;
    world["maxSelfBoundsDelta"] = maxSelfBoundsDelta;
    world["largestDifferences"] = worldExamples;
    result["worldMagnitude"] = world;

    result["generatedLayer"] = generatedLayer;
    result["examples"] = examples;
    result["fontMetrics"] = sortMetrics(fontMetrics.byFont);
    result["fontTextMetrics"] = sortMetrics(fontMetrics.byText);
    result["fontTextKinds"] = sortMetrics(fontMetrics.byKind);
    return result;
}

namespace {

std::string isoSecondsUtc() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buffer;
}

std::string normalizedKey(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\\') out += '/';
        else out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool endsWith(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size()
        && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool readJsonFile(const std::string& path, ordered_json& out) {
    std::string raw, err;
    if (!readFileBin(u8path(path), raw, err)) return false;
    try {
        out = ordered_json::parse(raw);
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

void writeJsonFile(const std::string& path, const ordered_json& value, std::string& err) {
    writeFileBin(u8path(path), dumpPrefab(value) + "\n", err);
}

} // namespace

ordered_json runBatch(const std::string& cocosStateRoot, const std::string& prefabRoot,
                      const std::string& outputRoot, const std::string& reportPath,
                      const BatchOptions& options) {
    const auto started = std::chrono::steady_clock::now();
    std::error_code ec;
    const std::string stateRoot = fs::absolute(u8path(cocosStateRoot), ec).u8string();
    const std::string prefabBase = fs::absolute(u8path(prefabRoot), ec).u8string();
    const std::string outRoot = fs::absolute(u8path(outputRoot), ec).u8string();

    if (normalizedKey(outRoot) == normalizedKey(stateRoot)
        || normalizedKey(outRoot).rfind(normalizedKey(stateRoot), 0) == 0) {
        ordered_json failure = ordered_json::object();
        failure["ok"] = false;
        failure["error"] = "输出目录不能位于引擎参考态目录内";
        return failure;
    }

    std::vector<std::string> statePaths;
    for (fs::recursive_directory_iterator it(u8path(stateRoot), ec), end; it != end;
         it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().u8string();
        if (endsWith(name, ".state.json")) statePaths.push_back(it->path().u8string());
    }
    std::sort(statePaths.begin(), statePaths.end(), [](const std::string& x, const std::string& y) {
        return normalizedKey(x) < normalizedKey(y);
    });

    if (!options.only.empty()) {
        std::set<std::string> wanted;
        for (const std::string& item : options.only) {
            std::string key = item;
            for (auto& c : key) if (c == '/') c = '\\';
            key = normalizedKey(key);
            if (endsWith(key, ".prefab")) key = key.substr(0, key.size() - 7);
            wanted.insert(key);
        }
        std::vector<std::string> filtered;
        for (const std::string& path : statePaths) {
            std::string relative;
            try {
                relative = fs::relative(u8path(path), u8path(stateRoot), ec).u8string();
            } catch (const std::exception&) {
                relative = "";
            }
            std::string key = normalizedKey(relative);
            if (endsWith(key, ".state.json")) key = key.substr(0, key.size() - 11);
            if (wanted.count(key)) filtered.push_back(path);
        }
        statePaths = filtered;
    }
    if (options.limit > 0 && static_cast<int>(statePaths.size()) > options.limit) {
        statePaths.resize(static_cast<size_t>(options.limit));
    }

    Counters totalCategories, totalIgnored, totalCoverage, generatedTotals, geometryBands;
    std::vector<ordered_json> worldExamples;
    std::map<std::string, ordered_json> totalFontMetrics;
    std::map<std::string, ordered_json> totalFontTextMetrics, totalFontTextKinds;
    std::vector<ordered_json> fileResults;
    ordered_json failures = ordered_json::array();

    for (const std::string& statePath : statePaths) {
        std::string relative;
        try {
            relative = fs::relative(u8path(statePath), u8path(stateRoot), ec).u8string();
        } catch (const std::exception&) {
            relative = "";
        }
        std::string prefabName = relative;
        if (endsWith(prefabName, ".state.json")) {
            prefabName = prefabName.substr(0, prefabName.size() - 11) + ".prefab";
        }
        const fs::path prefabPath = u8path(prefabBase) / u8path(prefabName);
        const fs::path previewPath = u8path(outRoot) / u8path(relative);

        ordered_json failure = ordered_json::object();
        failure["state"] = statePath;
        failure["prefab"] = prefabPath.u8string();
        try {
            if (!fs::is_regular_file(prefabPath, ec)) {
                failure["error"] = "FileNotFoundError: " + prefabPath.u8string();
                failures.push_back(failure);
                continue;
            }
            ordered_json cocosState;
            if (!readJsonFile(statePath, cocosState)) {
                failure["error"] = "无法解析引擎参考态";
                failures.push_back(failure);
                continue;
            }
            PrefabTree tree;
            std::string err;
            if (!loadPrefabTree(prefabPath, tree, err)) {
                failure["error"] = err;
                failures.push_back(failure);
                continue;
            }
            PipelineOptions pipelineOptions;
            pipelineOptions.canvasW = options.canvasW;
            pipelineOptions.canvasH = options.canvasH;
            pipelineOptions.diagnostics = options.diagnostics;
            preparePrefabLayout(tree, prefabPath.u8string(), pipelineOptions);
            const ordered_json previewState = buildPreviewState(
                tree.root, options.canvasW, options.canvasH, prefabPath.u8string());

            std::error_code writeEc;
            fs::create_directories(previewPath.parent_path(), writeEc);
            std::string writeError;
            writeJsonFile(previewPath.u8string(), previewState, writeError);
            if (!writeError.empty()) {
                failure["error"] = writeError;
                failures.push_back(failure);
                continue;
            }

            ordered_json result = compareStatesV2(cocosState, previewState);
            result["prefab"] = prefabPath.u8string();
            result["state"] = statePath;
            fileResults.push_back(result);

            for (auto it = result["mismatchCategories"].begin();
                 it != result["mismatchCategories"].end(); ++it) {
                totalCategories[it.key()] += it.value().get<long>();
            }
            for (auto it = result["ignoredCategories"].begin();
                 it != result["ignoredCategories"].end(); ++it) {
                totalIgnored[it.key()] += it.value().get<long>();
            }
            for (auto it = result["coverageCategories"].begin();
                 it != result["coverageCategories"].end(); ++it) {
                totalCoverage[it.key()] += it.value().get<long>();
            }
            for (auto it = result["geometryMagnitude"]["bands"].begin();
                 it != result["geometryMagnitude"]["bands"].end(); ++it) {
                geometryBands[it.key()] += it.value().get<long>();
            }
            ordered_json worldEntry = ordered_json::object();
            worldEntry["prefab"] = prefabPath.u8string();
            worldEntry["maxMatrixXYDelta"] = result["worldMagnitude"]["maxMatrixXYDelta"];
            worldEntry["maxSelfBoundsDelta"] = result["worldMagnitude"]["maxSelfBoundsDelta"];
            worldExamples.push_back(worldEntry);

            const ordered_json& generatedLayer = result["generatedLayer"];
            generatedTotals["cocosNodes"] += intOr(member(generatedLayer, "cocosNodes"), 0);
            generatedTotals["previewFragments"] += intOr(member(generatedLayer, "previewFragments"), 0);
            for (auto it = member(generatedLayer, "categories").begin();
                 it != member(generatedLayer, "categories").end(); ++it) {
                generatedTotals[it.key()] += it.value().get<long>();
            }

            for (const ordered_json& metric : result["fontMetrics"]) {
                const std::string key = jsonKey(member(metric, "fontUuid")) + "|"
                                      + jsonKey(member(metric, "fontSize"));
                auto it = totalFontMetrics.find(key);
                if (it == totalFontMetrics.end()) {
                    ordered_json item = ordered_json::object();
                    item["fontUuid"] = member(metric, "fontUuid");
                    item["fontSize"] = member(metric, "fontSize");
                    item["labels"] = 0;
                    item["widthMismatches"] = 0;
                    item["absoluteWidthError"] = 0.0;
                    item["signedWidthError"] = 0.0;
                    it = totalFontMetrics.emplace(key, std::move(item)).first;
                }
                it->second["labels"] = it->second["labels"].get<long>()
                                     + intOr(member(metric, "labels"), 0);
                it->second["widthMismatches"] = it->second["widthMismatches"].get<long>()
                                              + intOr(member(metric, "widthMismatches"), 0);
                it->second["absoluteWidthError"] = it->second["absoluteWidthError"].get<double>()
                    + numOr(member(metric, "absoluteWidthError"), 0.0);
                it->second["signedWidthError"] = it->second["signedWidthError"].get<double>()
                    + numOr(member(metric, "signedWidthError"), 0.0);
            }
            auto mergeMetricTotals = [](std::map<std::string, ordered_json>& target,
                                        const ordered_json& entries,
                                        const std::vector<std::string>& fields) {
                for (const ordered_json& entry : entries) {
                    std::string key;
                    for (const std::string& field : fields) {
                        key += jsonKey(member(entry, field.c_str())) + "|";
                    }
                    auto it = target.find(key);
                    if (it == target.end()) {
                        ordered_json aggregate = ordered_json::object();
                        for (const char* field : {"fontUuid", "fontSize", "text", "textKind"}) {
                            if (entry.contains(field)) aggregate[field] = member(entry, field);
                        }
                        aggregate["labels"] = 0;
                        aggregate["widthMismatches"] = 0;
                        aggregate["absoluteWidthError"] = 0.0;
                        aggregate["signedWidthError"] = 0.0;
                        it = target.emplace(key, std::move(aggregate)).first;
                    }
                    for (const char* field : {"labels", "widthMismatches"}) {
                        it->second[field] = it->second[field].get<long>()
                                          + intOr(member(entry, field), 0);
                    }
                    for (const char* field : {"absoluteWidthError", "signedWidthError"}) {
                        it->second[field] = it->second[field].get<double>()
                                          + numOr(member(entry, field), 0.0);
                    }
                    const ordered_json& examples = member(entry, "examples");
                    if (examples.is_array() && !examples.empty()) {
                        ordered_json& aggregateExamples = it->second["examples"];
                        for (const ordered_json& example : examples) {
                            if (aggregateExamples.size() >= 5) break;
                            aggregateExamples.push_back(example);
                        }
                    }
                }
            };
            mergeMetricTotals(totalFontTextMetrics, result["fontTextMetrics"],
                              {"fontUuid", "fontSize", "text"});
            mergeMetricTotals(totalFontTextKinds, result["fontTextKinds"],
                              {"fontUuid", "fontSize", "textKind"});
        } catch (const std::exception& exc) {
            failure["error"] = std::string("异常: ") + exc.what();
            failures.push_back(failure);
        }
        if (options.progress) options.progress(statePath);
    }

    std::stable_sort(fileResults.begin(), fileResults.end(),
                     [](const ordered_json& x, const ordered_json& y) {
                         return intOr(member(x, "mismatchCount"), 0)
                              > intOr(member(y, "mismatchCount"), 0);
                     });

    const auto elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - started).count();

    ordered_json report = ordered_json::object();
    report["version"] = 1;
    report["generatedAt"] = isoSecondsUtc();
    report["cocosStateRoot"] = stateRoot;
    report["prefabRoot"] = prefabBase;
    report["previewStateRoot"] = outRoot;
    report["report"] = fs::absolute(u8path(reportPath), ec).u8string();
    ordered_json canvas = ordered_json::object();
    canvas["width"] = static_cast<int>(options.canvasW);
    canvas["height"] = static_cast<int>(options.canvasH);
    report["canvas"] = canvas;
    report["processed"] = static_cast<long>(fileResults.size());
    report["requested"] = static_cast<long>(statePaths.size());
    report["failed"] = static_cast<long>(failures.size());
    report["elapsedSeconds"] = std::round(elapsed * 1000.0) / 1000.0;
    report["totalMismatchCategories"] = countersToJson(totalCategories);
    report["ignoredCategories"] = countersToJson(totalIgnored);
    report["coverageCategories"] = countersToJson(totalCoverage);
    report["generatedLayer"] = countersToJson(generatedTotals);

    std::vector<ordered_json> sortedWorld = worldExamples;
    std::stable_sort(sortedWorld.begin(), sortedWorld.end(),
                     [](const ordered_json& x, const ordered_json& y) {
                         const double mx = std::max(numOr(member(x, "maxMatrixXYDelta"), 0.0),
                                                    numOr(member(x, "maxSelfBoundsDelta"), 0.0));
                         const double my = std::max(numOr(member(y, "maxMatrixXYDelta"), 0.0),
                                                    numOr(member(y, "maxSelfBoundsDelta"), 0.0));
                         return mx > my;
                     });
    ordered_json worldMagnitude = ordered_json::object();
    worldMagnitude["units"] = "Cocos world XY; matrix z plane and subtree bounds are not compared";
    ordered_json topWorld = ordered_json::array();
    for (size_t i = 0; i < sortedWorld.size() && i < 100; i++) topWorld.push_back(sortedWorld[i]);
    worldMagnitude["topFiles"] = topWorld;
    report["worldMagnitude"] = worldMagnitude;

    ordered_json topFiles = ordered_json::array();
    for (size_t i = 0; i < fileResults.size() && i < 100; i++) topFiles.push_back(fileResults[i]);
    report["topFiles"] = topFiles;

    std::vector<ordered_json> geometryFiles;
    for (const ordered_json& item : fileResults) {
        if (numOr(member(member(item, "geometryMagnitude"), "maxLocalXYOrSizeDelta"), 0.0) > 1e-3) {
            ordered_json entry = ordered_json::object();
            entry["prefab"] = member(item, "prefab");
            entry["units"] = member(member(item, "geometryMagnitude"), "units");
            entry["bands"] = member(member(item, "geometryMagnitude"), "bands");
            entry["maxLocalXYOrSizeDelta"] =
                member(member(item, "geometryMagnitude"), "maxLocalXYOrSizeDelta");
            entry["largestDifferences"] =
                member(member(item, "geometryMagnitude"), "largestDifferences");
            geometryFiles.push_back(entry);
        }
    }
    std::stable_sort(geometryFiles.begin(), geometryFiles.end(),
                     [](const ordered_json& x, const ordered_json& y) {
                         return numOr(member(x, "maxLocalXYOrSizeDelta"), 0.0)
                              > numOr(member(y, "maxLocalXYOrSizeDelta"), 0.0);
                     });
    ordered_json geometryMagnitude = ordered_json::object();
    geometryMagnitude["units"] = "local XY/content-size units; excludes Z, scale and anchors";
    geometryMagnitude["bands"] = countersToJson(geometryBands);
    ordered_json topGeometry = ordered_json::array();
    for (size_t i = 0; i < geometryFiles.size() && i < 100; i++) {
        topGeometry.push_back(geometryFiles[i]);
    }
    geometryMagnitude["topFiles"] = topGeometry;
    report["geometryMagnitude"] = geometryMagnitude;

    auto sortTotals = [](std::map<std::string, ordered_json>& table) {
        std::vector<ordered_json> items;
        for (auto& kv : table) items.push_back(kv.second);
        std::stable_sort(items.begin(), items.end(),
                         [](const ordered_json& x, const ordered_json& y) {
                             const long mx = intOr(member(x, "widthMismatches"), 0);
                             const long my = intOr(member(y, "widthMismatches"), 0);
                             if (mx != my) return mx > my;
                             return numOr(member(x, "absoluteWidthError"), 0.0)
                                  > numOr(member(y, "absoluteWidthError"), 0.0);
                         });
        ordered_json out = ordered_json::array();
        for (auto& item : items) out.push_back(item);
        return out;
    };
    report["fontMetrics"] = sortTotals(totalFontMetrics);
    report["fontTextMetrics"] = sortTotals(totalFontTextMetrics);
    report["fontTextKinds"] = sortTotals(totalFontTextKinds);
    report["failures"] = failures;

    std::error_code reportEc;
    fs::create_directories(fs::absolute(u8path(reportPath), reportEc).parent_path(), reportEc);
    std::string writeError;
    writeJsonFile(reportPath, report, writeError);
    return report;
}

} // namespace pr
