// commands_query.cpp — query 子命令：面向 AI 的事实查询统一入口（F01/F02）
//
// 复用现有布局内核（preparePrefabLayout + buildPreviewState），把结果组织成统一外壳：
// 输入身份、画布、坐标空间、执行阶段、诊断、未知项与按組投影的节点事实。
// F02 起支持 --request（JSON 文件或 stdin）：select（all/any 条件）、include（投影组）、
// context（none/ancestors/related）。无 select 时只返回计数摘要——但要全体节点时
// 必须显式给出选择范围；工具不替调用方挑"重要"节点、不排序、不评分。
#include "asset_index.h"
#include "dx_widget.h"
#include "font_resolve.h"
#include "json_util.h"
#include "layout_trace.h"
#include "pipeline.h"
#include "query_request.h"
#include "render_cli.h"
#include "render_node.h"
#include "result_envelope.h"
#include "state_snapshot.h"
#include "text_label.h"
#include "text_rich.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

// 定义在 F05 区（文本事实）；这里先声明，供 F08 的文字层采集复用
bool endsWithLower(const std::string& s, const std::string& suffix);

bool parseNumberOption(const Args& a, const char* key, double def, double& out, std::string& err) {
    if (!a.optPresent(key)) {
        out = def;
        return true;
    }
    const std::string v = a.get(key);
    if (v.empty()) {
        err = std::string("--") + key + " 需要数值";
        return false;
    }
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || *end != '\0' || !std::isfinite(d)) {
        err = std::string("--") + key + " 不是合法数值: " + v;
        return false;
    }
    out = d;
    return true;
}

// 严格校验选项：未知选项一律拒绝，不做静默忽略
bool validateOptions(const Args& a, std::string& err) {
    static const std::set<std::string> kValueOptions = {
        "canvas-w", "canvas-h", "scale", "request",
    };
    static const std::set<std::string> kFlags = {"pretty", "strict"};
    for (const auto& opt : a.opts) {
        if (!kValueOptions.count(opt.first)) {
            err = "未知选项: --" + opt.first;
            return false;
        }
    }
    for (const std::string& flag : a.flags) {
        if (!kFlags.count(flag)) {
            err = "未知选项: --" + flag;
            return false;
        }
    }
    return true;
}

int emitInvalid(const Args& a, const std::string& prefabPath, const std::string& message) {
    pr::ResultEnvelope env;
    env.command = "query";
    env.ok = false;
    env.exitCode = 2;
    env.strict = a.has("strict");
    env.input = pr::makeInputIdentity(prefabPath);
    env.error.present = true;
    env.error.code = "invalid-request";
    env.error.message = message;
    return pr::emitResultEnvelope(env, nullptr, a.has("pretty"));
}

int emitFailure(const Args& a, int exitCode, const std::string& code, const std::string& message,
                const pr::InputIdentity& input) {
    pr::ResultEnvelope env;
    env.command = "query";
    env.ok = false;
    env.exitCode = exitCode;
    env.strict = a.has("strict");
    env.input = input;
    env.error.present = true;
    env.error.code = code;
    env.error.message = message;
    return pr::emitResultEnvelope(env, nullptr, a.has("pretty"));
}

// 读取请求体（--request <file> 或 --request -）到 text；失败写 message
bool readRequestBody(const std::string& spec, std::string& text, std::string& message) {
    if (spec == "-") {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), stdin)) > 0) text.append(buf, n);
        if (text.empty()) {
            message = "--request - 未从 stdin 读到内容";
            return false;
        }
        return true;
    }
    std::string err;
    if (!readFileBin(u8path(spec), text, err)) {
        message = "--request 读取失败: " + err;
        return false;
    }
    return true;
}

// 未建模组件的事实扫描：直接看序列化对象，不经过 PrefabTree——后者只保留 cc.* 组件，
// 那是状态对拍口径，不能改。归属按节点 _components 引用反查（与 prefab_tree 同构），
// 引用缺失时回退组件自身的 node 字段。按序列化对象下标顺序输出，逐项报告。
void collectUnmodeledComponents(const ordered_json& data, const pr::NodeIdentityMap& identities,
                                ordered_json& unknowns) {
    if (!data.is_array()) return;

    std::map<int, std::pair<int, int>> ownerOf;   // 组件下标 → (节点下标, _components 内位置)
    for (size_t i = 0; i < data.size(); i++) {
        const ordered_json& obj = data[i];
        if (pr::typeOf(obj) != "cc.Node") continue;
        const ordered_json& refs = pr::member(obj, "_components");
        if (!refs.is_array()) continue;
        int pos = 0;
        for (const ordered_json& ref : refs) {
            const int cid = refId(ref);
            if (cid >= 0 && ownerOf.find(cid) == ownerOf.end()) {
                ownerOf[cid] = {static_cast<int>(i), pos};
            }
            pos++;
        }
    }

    for (size_t cid = 0; cid < data.size(); cid++) {
        const ordered_json& obj = data[cid];
        if (!obj.is_object()) continue;
        const std::string type = pr::typeOf(obj);
        if (type.empty()) continue;
        if (type == "cc.Node" || type == "cc.Prefab" || type == "cc.PrefabInfo") continue;
        if (type.rfind("cc.", 0) == 0) continue;   // cc.* 组件由状态/渲染内核建模

        int nodeIndex = -1;
        int listPosition = -1;
        auto it = ownerOf.find(static_cast<int>(cid));
        if (it != ownerOf.end()) {
            nodeIndex = it->second.first;
            listPosition = it->second.second;
        } else {
            const int referenced = refId(pr::member(obj, "node"));
            if (referenced >= 0) nodeIndex = referenced;
        }

        ordered_json u = ordered_json::object();
        u["kind"] = "script-component-not-modeled";
        if (nodeIndex >= 0) {
            ordered_json node = ordered_json::object();
            auto nid = identities.find(nodeIndex);
            if (nid != identities.end()) {
                node["id"] = nid->second.id;
                node["path"] = nid->second.path;
                node["pathOccurrence"] = nid->second.pathOccurrence;
            }
            node["sourceObjectIndex"] = nodeIndex;
            u["node"] = node;
        }
        ordered_json comp = ordered_json::object();
        comp["type"] = type;
        comp["sourceObjectIndex"] = static_cast<int>(cid);
        if (listPosition >= 0) comp["listPosition"] = listPosition;
        u["component"] = comp;
        u["note"] = "非 cc.* 组件未建模，其脚本行为不参与本结果";
        unknowns.push_back(u);
    }
}

// ------------------------- F04 显式端点测量（basis=layout）-------------------------

struct MeasureRect {
    double left = 0.0;
    double bottom = 0.0;
    double right = 0.0;
    double top = 0.0;
};

// layout 口径：节点自身 contentSize 四角经世界矩阵变换后的 AABB（与 state 的
// world.selfBoundingBox 同源），坐标为 Cocos 世界坐标（Y 向上、原点画布中心）
bool rectFromState(const ordered_json& entry, MeasureRect& out) {
    const ordered_json& bb = pr::member(pr::member(entry, "world"), "selfBoundingBox");
    if (!bb.is_object()) return false;
    const double x = pr::numOr(pr::member(bb, "x"), 0.0);
    const double y = pr::numOr(pr::member(bb, "y"), 0.0);
    const double w = pr::numOr(pr::member(bb, "width"), 0.0);
    const double h = pr::numOr(pr::member(bb, "height"), 0.0);
    out.left = x;
    out.bottom = y;
    out.right = x + w;
    out.top = y + h;
    return true;
}

constexpr int kVisualAlphaThreshold = 32;

// F07：自身图片层像素边界（裁剪前口径）。坐标与 layout 口径同一空间（Cocos 世界坐标）
ordered_json collectVisual(pr::Node& node, const std::string& basis,
                           const pr::AssetIndex& index, pr::AtlasCache& atlas,
                           const pr::RenderOptions& opts) {
    ordered_json out = ordered_json::object();
    out["basis"] = basis;
    out["threshold"] = kVisualAlphaThreshold;
    out["samplingScale"] = opts.scale;
    out["stage"] = "pre-mask-pre-ancestor-mask-pre-viewport-clip";
    out["stageNote"] = basis == "imageVisual"
        ? "自身图片层；不含子节点与文字；未施加自身/祖先 Mask 与视口裁剪"
        : "自身文字层；不含子节点与图片；未施加自身/祖先 Mask 与视口裁剪";
    if (!node.active) {
        out["status"] = "not-active";
        return out;
    }
    // 文字层只对 Label 有采集实现；RichText 与 .fnt 分别如实报告未实现
    if (basis != "imageVisual") {
        pr::Comp* labelComp = node.label();
        if (labelComp == nullptr) {
            out["status"] = "unsupported-kind";
            out["note"] = "该节点没有 Label 组件（RichText 等其他文字未提供文字层采集）";
            return out;
        }
        if (endsWithLower(pr::resolveLabelFontRefPath(node, labelComp->json(), index), ".fnt")) {
            out["status"] = "unsupported-kind";
            out["note"] = "位图字体(.fnt)只支持绘制，未提供等价的文字层采集";
            return out;
        }
        if (node.labelLayout == nullptr) {
            out["status"] = "not-computed";
            out["note"] = "该节点没有可用的 Label 排版结果";
            return out;
        }
    }
    pr::RenderOptions probe = opts;
    if (basis == "imageVisual") {
        probe.probeSelfImageOnly = true;
    } else {
        probe.probeSelfTextOnly = true;
        probe.probeTransparentStroke = (basis == "textInk");
    }
    pr::Image layer;
    std::string err;
    if (!pr::renderNodeLayer(node, index, atlas, probe, layer, err)) {
        out["status"] = "unknown";
        if (!err.empty()) out["error"] = err;
        return out;
    }
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (!pr::alphaBounds(layer, kVisualAlphaThreshold, x0, y0, x1, y1)) {
        out["status"] = "empty";
        return out;
    }
    const double scale = opts.scale > 0.0 ? opts.scale : 1.0;
    const double offsetX = (layer.width - opts.canvasWidth * scale) / 2.0;
    const double offsetY = (layer.height - opts.canvasHeight * scale) / 2.0;
    const double halfW = opts.canvasWidth / 2.0;
    const double halfH = opts.canvasHeight / 2.0;
    auto toWorldX = [&](double sx) { return (sx - offsetX) / scale - halfW; };
    auto toWorldY = [&](double sy) { return (layer.height - sy - offsetY) / scale - halfH; };
    const double wx0 = toWorldX(x0);
    const double wx1 = toWorldX(x1 + 1);
    const double wyTop = toWorldY(y0);
    const double wyBottom = toWorldY(y1 + 1);

    ordered_json bounds = ordered_json::object();
    bounds["x"] = wx0;
    bounds["y"] = wyBottom;
    bounds["width"] = wx1 - wx0;
    bounds["height"] = wyTop - wyBottom;
    out["alphaBounds"] = bounds;
    out["status"] = "computed";
    // 采样是否被采样画布截断（截断时不能称为完整裁剪前边界）
    out["clippedByCanvas"] = x0 == 0 || y0 == 0 || x1 == layer.width - 1 || y1 == layer.height - 1;

    // 图片绘制框：节点自身 AABB（图片按节点内容尺寸绘制）
    const double dl = node.absLeft - halfW;
    const double db = node.absBottom - halfH;
    ordered_json drawBox = ordered_json::object();
    drawBox["x"] = dl;
    drawBox["y"] = db;
    drawBox["width"] = node.absWidth;
    drawBox["height"] = node.absHeight;
    out["drawBox"] = drawBox;

    ordered_json padding = ordered_json::object();
    padding["left"] = wx0 - dl;
    padding["right"] = (dl + node.absWidth) - wx1;
    padding["bottom"] = wyBottom - db;
    padding["top"] = (db + node.absHeight) - wyTop;
    out["transparentPadding"] = padding;
    return out;
}

struct ResolvedEndpoint {
    std::string status = "missing";   // resolved | missing | ambiguous
    const ordered_json* state = nullptr;
};

int endpointSourceIndex(const ResolvedEndpoint& r) {
    if (r.state == nullptr) return -1;
    return std::atoi(r.state->at("sourceId").get<std::string>().c_str());
}

ResolvedEndpoint resolveEndpoint(
    const pr::MeasureEndpoint& ep,
    const std::map<int, const ordered_json*>& byIndex,
    const std::map<std::string, const ordered_json*>& byId,
    const std::map<std::string, std::vector<const ordered_json*>>& byPath) {
    ResolvedEndpoint r;
    if (ep.hasSourceObjectIndex) {
        auto it = byIndex.find(ep.sourceObjectIndex);
        if (it == byIndex.end()) return r;                 // missing
        r.status = "resolved";
        r.state = it->second;
        return r;
    }
    if (ep.hasId) {
        auto it = byId.find(ep.id);
        if (it == byId.end()) return r;
        r.status = "resolved";
        r.state = it->second;
        return r;
    }
    auto it = byPath.find(ep.path);
    if (it == byPath.end()) return r;
    const std::vector<const ordered_json*>& list = it->second;
    if (ep.hasPathOccurrence) {
        for (const ordered_json* e : list) {
            const int occ = static_cast<int>(pr::numOr(pr::member(*e, "pathOccurrence"), -1.0));
            if (occ == ep.pathOccurrence) {
                r.status = "resolved";
                r.state = e;
                return r;
            }
        }
        return r;                                          // missing
    }
    if (list.size() != 1) {
        r.status = "ambiguous";                            // 同名多结果：不替调用方挑一个
        return r;
    }
    r.status = "resolved";
    r.state = list[0];
    return r;
}

using VisualMap = std::map<std::pair<int, std::string>, ordered_json>;

bool endpointRect(const ResolvedEndpoint& r, const std::string& basis,
                  const VisualMap& visuals, MeasureRect& out) {
    if (r.state == nullptr) return false;
    if (basis == "layout") return rectFromState(*r.state, out);
    auto it = visuals.find({endpointSourceIndex(r), basis});
    if (it == visuals.end()) return false;
    const ordered_json& b = pr::member(it->second, "alphaBounds");
    if (!b.is_object()) return false;
    const double x = pr::numOr(pr::member(b, "x"), 0.0);
    const double y = pr::numOr(pr::member(b, "y"), 0.0);
    const double w = pr::numOr(pr::member(b, "width"), 0.0);
    const double h = pr::numOr(pr::member(b, "height"), 0.0);
    out.left = x;
    out.bottom = y;
    out.right = x + w;
    out.top = y + h;
    return true;
}

ordered_json endpointJson(const ResolvedEndpoint& r, const std::string& basis,
                          const VisualMap& visuals) {
    ordered_json o = ordered_json::object();
    o["status"] = r.status;
    o["basis"] = basis;
    if (r.state == nullptr) return o;
    const ordered_json& n = *r.state;
    const int idx = endpointSourceIndex(r);
    o["sourceObjectIndex"] = idx;
    o["id"] = pr::member(n, "id");
    o["path"] = pr::member(n, "path");
    o["pathOccurrence"] = pr::member(n, "pathOccurrence");
    MeasureRect rect;
    if (endpointRect(r, basis, visuals, rect)) {
        ordered_json r2 = ordered_json::object();
        r2["x"] = rect.left;
        r2["y"] = rect.bottom;
        r2["width"] = rect.right - rect.left;
        r2["height"] = rect.top - rect.bottom;
        o["rect"] = r2;
        o["center"] = ordered_json{{"x", (rect.left + rect.right) / 2.0},
                                   {"y", (rect.bottom + rect.top) / 2.0}};
    }
    if (basis == "layout") {
        o["corners"] = pr::member(pr::member(n, "world"), "selfCorners");
    } else {
        auto it = visuals.find({idx, basis});
        if (it != visuals.end()) o[basis] = it->second;   // 键名与 basis 一致
    }
    return o;
}

ordered_json measureJson(const pr::MeasureRequest& m, const ResolvedEndpoint& ra,
                         const ResolvedEndpoint& rb, const VisualMap& visuals) {
    ordered_json o = ordered_json::object();
    o["id"] = m.id;
    o["basisA"] = m.a.basis;
    o["basisB"] = m.b.basis;
    o["a"] = endpointJson(ra, m.a.basis, visuals);
    o["b"] = endpointJson(rb, m.b.basis, visuals);
    MeasureRect A, B;
    const bool okA = endpointRect(ra, m.a.basis, visuals, A);
    const bool okB = endpointRect(rb, m.b.basis, visuals, B);
    const bool compared = okA && okB;
    o["compared"] = compared;
    if (!compared) {
        o["insets"] = nullptr;
        o["overlap"] = nullptr;
        o["separation"] = nullptr;
        o["relation"] = nullptr;
        o["gap"] = nullptr;
        o["centerDelta"] = nullptr;
        o["sizeDelta"] = nullptr;
        return o;
    }

    const double overlapW = std::min(A.right, B.right) - std::max(A.left, B.left);
    const double overlapH = std::min(A.top, B.top) - std::max(A.bottom, B.bottom);

    // Y-up 世界坐标下的有符号四边 insets（允许负值）
    ordered_json insets = ordered_json::object();
    insets["left"] = B.left - A.left;
    insets["right"] = A.right - B.right;
    insets["bottom"] = B.bottom - A.bottom;
    insets["top"] = A.top - B.top;
    o["insets"] = insets;

    ordered_json overlap = ordered_json::object();
    overlap["width"] = std::max(0.0, overlapW);
    overlap["height"] = std::max(0.0, overlapH);
    o["overlap"] = overlap;

    ordered_json separation = ordered_json::object();
    separation["x"] = std::max(0.0, -overlapW);
    separation["y"] = std::max(0.0, -overlapH);
    o["separation"] = separation;

    const bool equal = A.left == B.left && A.right == B.right
        && A.bottom == B.bottom && A.top == B.top;
    const bool contains = A.left <= B.left && A.right >= B.right
        && A.bottom <= B.bottom && A.top >= B.top;
    const bool containedBy = B.left <= A.left && B.right >= A.right
        && B.bottom <= A.bottom && B.top >= A.top;
    std::string relation;
    if (equal) relation = "equal";
    else if (contains) relation = "contains";
    else if (containedBy) relation = "contained-by";
    else if (overlapW > 0 && overlapH > 0) relation = "intersects";
    else if (overlapW >= 0 && overlapH >= 0) relation = "touching";
    else relation = "disjoint";
    o["relation"] = relation;

    // 只有水平/垂直邻接才给 gap；斜向分离不冒充某条边距
    ordered_json gap;   // null
    if (overlapW < 0 && overlapH >= 0) {
        gap = ordered_json{{"axis", "horizontal"}, {"distance", -overlapW}};
    } else if (overlapH < 0 && overlapW >= 0) {
        gap = ordered_json{{"axis", "vertical"}, {"distance", -overlapH}};
    }
    o["gap"] = gap;

    ordered_json centerDelta = ordered_json::object();
    centerDelta["x"] = (B.left + B.right) / 2.0 - (A.left + A.right) / 2.0;
    centerDelta["y"] = (B.bottom + B.top) / 2.0 - (A.bottom + A.top) / 2.0;
    o["centerDelta"] = centerDelta;

    ordered_json sizeDelta = ordered_json::object();
    sizeDelta["width"] = (B.right - B.left) - (A.right - A.left);
    sizeDelta["height"] = (B.top - B.bottom) - (A.top - A.bottom);
    o["sizeDelta"] = sizeDelta;
    return o;
}

// ------------------------- F05 文本排版与溢出事实 -------------------------

bool endsWithLower(const std::string& s, const std::string& suffix) {
    if (s.size() < suffix.size()) return false;
    const size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); i++) {
        const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(s[off + i])));
        if (a != suffix[i]) return false;
    }
    return true;
}

bool ancestorInactive(const pr::Node* node) {
    for (const pr::Node* a = node != nullptr ? node->parent : nullptr; a != nullptr; a = a->parent) {
        if (!a->active) return true;
    }
    return false;
}

// 未计算排版时给出可核对的分类（只读组件字段，不重算排版）
std::string labelNotMeasuredReason(const pr::Node& node, const pr::Comp* label, const pr::AssetIndex& index) {
    const ordered_json& data = label->json();
    if (endsWithLower(pr::resolveLabelFontRefPath(node, data, index), ".fnt")) return "bitmap-font";
    const std::string text = node.displayedLabelText(*label);
    const double overflowRaw = pr::numOr(
        pr::firstNonNull(data, "_N$overflow", "_overflow"), 0.0);
    const int overflow = static_cast<int>(overflowRaw);
    if (text.empty() && (overflow == 1 || overflow == 2)) {
        return "empty-text-with-clamp-or-shrink";
    }
    return "unknown";
}

// 文本组件事实：声明值 + 字体解析（度量/绘制两条路径）+ 排版结果与溢出
ordered_json buildTextFacts(pr::Node* node, const ordered_json& stateEntry,
                            const pr::AssetIndex& index) {
    ordered_json out = ordered_json::object();
    ordered_json arr = ordered_json::array();
    const ordered_json& comps = pr::member(stateEntry, "components");
    if (!comps.is_array()) {
        out["components"] = arr;
        return out;
    }
    for (size_t k = 0; k < comps.size(); k++) {
        const ordered_json& cs = comps[k];
        const std::string type = pr::strOr(pr::member(cs, "type"), "");
        if (type != "cc.Label" && type != "cc.RichText") continue;
        const pr::Comp* comp =
            (node != nullptr && k < node->comps.size()) ? &node->comps[k] : nullptr;

        ordered_json item = ordered_json::object();
        item["type"] = type;
        item["componentIndex"] = static_cast<int>(k);
        item["enabled"] = pr::member(cs, "enabled");
        item["declaredString"] = pr::member(cs, "string");
        const auto* localizedText = node && comp ? node->localizedTextFor(*comp) : nullptr;
        item["effectiveString"] = localizedText ? ordered_json(*localizedText) : pr::member(cs, "string");

        if (type == "cc.Label") {
            if (node && comp && index.paths().isHd) {
                item["displayString"] = node->displayedLabelText(*comp);
                item["truncated"] = static_cast<bool>(node->labelEllipsis);
            }
            item["overflow"] = pr::member(cs, "overflow");
            item["enableWrapText"] = pr::member(cs, "enableWrapText");
            item["horizontalAlign"] = pr::member(cs, "horizontalAlign");
            item["verticalAlign"] = pr::member(cs, "verticalAlign");
            item["spacingX"] = pr::member(cs, "spacingX");
        } else {
            item["maxWidthDeclared"] = pr::member(cs, "maxWidth");
            item["horizontalAlign"] = pr::member(cs, "horizontalAlign");
        }
        item["fontSizeDeclared"] = pr::member(cs, "fontSize");
        item["lineHeightDeclared"] = pr::member(cs, "lineHeight");

        ordered_json font = ordered_json::object();
        font["useSystemFont"] = pr::member(cs, "useSystemFont");
        font["fontFamily"] = pr::member(cs, "fontFamily");
        const ordered_json& ref = pr::member(cs, "font");
        font["uuid"] = ref.is_object() ? pr::member(ref, "uuid") : ordered_json();
        if (comp != nullptr) {
            const ordered_json& data = comp->json();
            if (type == "cc.Label") {
                const std::string measureFile = node != nullptr ? node->labelFontFile : "";
                const std::string drawFile = pr::acquireFont(
                    node && !node->previewFontFile.empty() ? node->previewFontFile : pr::resolveTruetypeFontPath(data, index)).file;
                font["measureFile"] = measureFile.empty() ? ordered_json()
                                                          : ordered_json(measureFile);
                font["drawFile"] = drawFile.empty() ? ordered_json() : ordered_json(drawFile);
                font["filesDiffer"] = !measureFile.empty() && !drawFile.empty()
                    && measureFile != drawFile;
            } else {
                const std::string file = pr::acquireFont(
                    node && !node->previewFontFile.empty() ? node->previewFontFile : pr::textComponentFontFile(data, index, /*labelMode=*/false)).file;
                font["file"] = file.empty() ? ordered_json() : ordered_json(file);
            }
        }
        if (node && !node->previewFontFile.empty()) {
            font["previewOverrideFile"] = node->previewFontFile;
            font["previewOffsetY"] = node->previewFontOffsetY;
        }
        item["font"] = font;

        const bool isMeasuredComponent = node != nullptr
            && (type == "cc.Label" ? node->label() == comp : node->richText() == comp);

        if (type == "cc.Label") {
            if (node != nullptr && node->labelLayout != nullptr && isMeasuredComponent) {
                const pr::LabelLayout& L = *node->labelLayout;
                item["layoutStatus"] = "computed";
                ordered_json layout = ordered_json::object();
                layout["measured"] = L.measured;
                layout["fontSizeEffective"] = L.fontSize;
                layout["lineStep"] = L.lineStep;
                ordered_json lines = ordered_json::array();
                ordered_json lineWidths = ordered_json::array();
                ordered_json lineBoxes = ordered_json::array();
                for (size_t i = 0; i < L.lines.size(); i++) {
                    lines.push_back(L.lines[i]);
                    const double w = i < L.widths.size() ? L.widths[i] : 0.0;
                    lineWidths.push_back(w);
                    ordered_json box = ordered_json::object();
                    box["text"] = L.lines[i];
                    box["width"] = w;
                    if (i < L.positions.size()) {
                        box["x"] = L.positions[i].first;
                        box["baseline"] = L.positions[i].second;
                    }
                    lineBoxes.push_back(std::move(box));
                }
                layout["lines"] = lines;
                layout["lineWidths"] = lineWidths;
                layout["lineBoxes"] = lineBoxes;
                layout["canvas"] = ordered_json{{"width", L.canvasWidth},
                                                {"height", L.canvasHeight}};
                layout["padding"] = ordered_json{{"left", L.paddingLeft}, {"top", L.paddingTop},
                                                 {"right", L.paddingRight},
                                                 {"bottom", L.paddingBottom}};
                layout["drawOffset"] = ordered_json{{"left", L.left}, {"top", L.top}};
                layout["nodeBox"] = ordered_json{{"width", node->width}, {"height", node->height}};
                // 溢出比较的两个对象：排版占用框（canvas，含 padding）与节点内容框
                layout["overflow"] = ordered_json{{"x", L.canvasWidth - node->width},
                                                  {"y", L.canvasHeight - node->height}};
                layout["flags"] = L.flags;
                layout["outlineWidth"] = L.outlineWidth;
                layout["hasShadow"] = L.hasShadow;
                layout["underlineHeight"] = L.underlineHeight;
                item["layout"] = layout;
            } else {
                item["layoutStatus"] = "not-computed";
                item["notComputedReason"] = comp != nullptr
                    ? labelNotMeasuredReason(*node, comp, index) : "unknown";
                item["layout"] = nullptr;
            }
        } else {
            if (node != nullptr && node->richLayout != nullptr && isMeasuredComponent) {
                const pr::RichLayout& R = *node->richLayout;
                item["layoutStatus"] = "computed";
                ordered_json layout = ordered_json::object();
                layout["lineCount"] = static_cast<int>(R.lines.size());
                ordered_json lineWidths = ordered_json::array();
                for (double w : R.lineWidths) lineWidths.push_back(w);
                layout["lineWidths"] = lineWidths;
                layout["width"] = R.width;
                layout["height"] = R.height;
                layout["lineHeight"] = R.lineHeight;
                layout["horizontalAlign"] = R.horizontalAlign;
                ordered_json frags = ordered_json::array();
                for (size_t li = 0; li < R.lines.size(); li++) {
                    for (size_t fi = 0; fi < R.lines[li].size(); fi++) {
                        const pr::RichFragment& f = R.lines[li][fi];
                        ordered_json it = ordered_json::object();
                        it["line"] = static_cast<int>(li);
                        it["index"] = static_cast<int>(fi);
                        it["kind"] = f.isImage ? "image" : "text";
                        it["text"] = f.text;
                        it["width"] = f.width;
                        if (f.isImage) {
                            it["image"] = f.span.image;
                            it["imageWidth"] = f.span.imageWidth;
                            it["imageHeight"] = f.span.imageHeight;
                            it["align"] = f.span.align;
                        } else {
                            it["size"] = f.span.style.size;
                            it["bold"] = f.span.style.bold;
                            it["italic"] = f.span.style.italic;
                            it["underline"] = f.span.style.underline;
                            it["outlineWidth"] = f.span.style.outlineWidth;
                        }
                        frags.push_back(std::move(it));
                    }
                }
                layout["fragments"] = frags;
                layout["fragmentPositionNote"] = "片段位置在绘制阶段计算，本阶段未采集";
                item["layout"] = layout;
            } else {
                item["layoutStatus"] = "not-computed";
                item["notComputedReason"] = ancestorInactive(node) ? "inactive-ancestor" : "unknown";
                item["layout"] = nullptr;
            }
        }
        arr.push_back(std::move(item));
    }
    out["components"] = arr;
    return out;
}

// ------------------------- F06 资源解析与尺寸来源 -------------------------

// 与 sprite_frame.get_sprite_image 同规则：rawTextureUuid → 贴图；否则 plist 同名 .png
std::string frameTexturePath(const pr::SpriteMeta& meta, const pr::AssetIndex& index) {
    std::string path = index.resolveTexturePath(meta.rawTextureUuid);
    if (path.empty()) {
        const size_t dot = meta.plist.find_last_of('.');
        path = dot == std::string::npos ? meta.plist : meta.plist.substr(0, dot);
        path += ".png";
    }
    return path;
}

bool regularFile(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    return fs::is_regular_file(u8path(path), ec);
}

// 资源事实：组件源字段 → 原始 UUID → 解析链（元数据/图集/纹理各自状态）→ 尺寸与九宫格
ordered_json buildResourceFacts(const ordered_json& stateEntry, const pr::AssetIndex& index) {
    ordered_json out = ordered_json::object();
    ordered_json arr = ordered_json::array();
    const ordered_json& comps = pr::member(stateEntry, "components");
    if (!comps.is_array()) {
        out["components"] = arr;
        return out;
    }
    const ordered_json& size = pr::member(stateEntry, "contentSize");
    const ordered_json targetSize = ordered_json{
        {"width", pr::numOr(pr::member(size, "width"), 0.0)},
        {"height", pr::numOr(pr::member(size, "height"), 0.0)}};

    for (size_t k = 0; k < comps.size(); k++) {
        const ordered_json& cs = comps[k];
        const std::string type = pr::strOr(pr::member(cs, "type"), "");
        if (type == "cc.Sprite") {
            ordered_json item = ordered_json::object();
            item["type"] = "cc.Sprite";
            item["componentIndex"] = static_cast<int>(k);
            item["enabled"] = pr::member(cs, "enabled");
            item["typeValue"] = pr::member(cs, "typeValue");
            item["sizeMode"] = pr::member(cs, "sizeMode");
            item["trimmedMode"] = pr::member(cs, "trimmedMode");
            item["fillType"] = pr::member(cs, "fillType");
            item["fillStart"] = pr::member(cs, "fillStart");
            item["fillRange"] = pr::member(cs, "fillRange");
            item["sourceField"] = "_spriteFrame";

            const ordered_json& sf = pr::member(cs, "spriteFrame");
            const std::string uuid = sf.is_object() ? pr::strOr(pr::member(sf, "uuid"), "") : "";
            item["rawUuid"] = uuid.empty() ? ordered_json() : ordered_json(uuid);

            ordered_json res = ordered_json::object();
            const pr::SpriteMeta* meta = uuid.empty() ? nullptr : index.resolveSpriteFrame(uuid);
            if (uuid.empty()) {
                res["status"] = "empty-reference";
            } else if (meta == nullptr) {
                res["status"] = "missing-meta";
            } else {
                const std::string texturePath = frameTexturePath(*meta, index);
                const bool atlasExists = regularFile(meta->plist);
                const bool textureExists = regularFile(texturePath);
                res["frameName"] = meta->sprite;
                res["atlasPath"] = meta->plist;
                res["texturePath"] = texturePath;
                res["atlasExists"] = atlasExists;
                res["textureExists"] = textureExists;
                res["meta"] = ordered_json{
                    {"width", meta->width}, {"height", meta->height},
                    {"rawWidth", meta->rawWidth}, {"rawHeight", meta->rawHeight},
                    {"trimX", meta->trimX}, {"trimY", meta->trimY},
                    {"offsetX", meta->offsetX}, {"offsetY", meta->offsetY},
                    {"rotated", meta->rotated},
                    {"borders", ordered_json{{"top", meta->borderTop},
                                             {"bottom", meta->borderBottom},
                                             {"left", meta->borderLeft},
                                             {"right", meta->borderRight}}}};
                res["status"] = textureExists ? "resolved" : "missing-texture";
            }
            res["targetSize"] = targetSize;
            item["resolution"] = res;
            arr.push_back(std::move(item));
        } else if (type == "cc.RichText") {
            const ordered_json& atlas = pr::member(cs, "imageAtlas");
            const std::string atlasUuid = atlas.is_object()
                ? pr::strOr(pr::member(atlas, "uuid"), "") : "";
            ordered_json item = ordered_json::object();
            item["type"] = "cc.RichText";
            item["componentIndex"] = static_cast<int>(k);
            item["enabled"] = pr::member(cs, "enabled");
            item["imageAtlasUuid"] = atlasUuid.empty() ? ordered_json()
                                                       : ordered_json(atlasUuid);
            if (!atlasUuid.empty()) {
                const std::string atlasPath = index.resolveAtlasPath(atlasUuid);
                item["atlasPath"] = atlasPath.empty() ? ordered_json() : ordered_json(atlasPath);
                item["atlasExists"] = regularFile(atlasPath);
            }
            arr.push_back(std::move(item));
        }
    }
    out["components"] = arr;
    return out;
}

} // namespace

int cmdQuery(const Args& a) {
    const bool pretty = a.has("pretty");
    const std::string usage =
        "用法: prefab_render query <prefab> [--request 请求.json|-] [--canvas-w N] "
        "[--canvas-h N] [--scale F] [--pretty] [--strict]";

    std::string err;
    if (!validateOptions(a, err)) {
        return emitInvalid(a, a.pos.empty() ? "" : a.pos[0], err);
    }
    if (a.pos.size() != 1) {
        return emitInvalid(a, "", "需要恰好一个 <prefab> 参数；" + usage);
    }
    const std::string prefabPath = a.pos[0];

    double canvasW = 1600.0, canvasH = 900.0, scale = 1.0;
    if (!parseNumberOption(a, "canvas-w", 1600.0, canvasW, err)
        || !parseNumberOption(a, "canvas-h", 900.0, canvasH, err)
        || !parseNumberOption(a, "scale", 1.0, scale, err)) {
        return emitInvalid(a, prefabPath, err);
    }
    if (!(canvasW > 0.0) || !(canvasH > 0.0) || !(scale > 0.0)) {
        return emitInvalid(a, prefabPath, "画布尺寸与 scale 必须为正数");
    }

    // 请求体（可选）
    pr::QueryRequest request;
    if (a.optPresent("request")) {
        std::string bodyText;
        std::string message;
        if (!readRequestBody(a.get("request"), bodyText, message)) {
            return emitInvalid(a, prefabPath, message);
        }
        ordered_json body;
        try {
            body = ordered_json::parse(bodyText);
        } catch (const std::exception& e) {
            return emitInvalid(a, prefabPath, std::string("请求 JSON 解析失败: ") + e.what());
        }
        std::string code;
        if (!pr::parseQueryRequest(body, request, code, message)) {
            return emitInvalid(a, prefabPath, message);
        }
    }

    pr::InputIdentity input = pr::makeInputIdentity(prefabPath);
    if (!input.exists) {
        return emitFailure(a, 1, "input-unreadable",
                           input.error.empty() ? std::string("prefab 不存在") : input.error, input);
    }

    pr::PrefabTree tree;
    if (!pr::loadPrefabTree(u8path(prefabPath), tree, err)) {
        return emitFailure(a, 1, "prefab-parse-failed", err, input);
    }

    // 序列化对象（原始声明、未建模组件都用它；布局会改组件对象，必须先读）
    ordered_json raw;
    {
        std::string rawText;
        std::string readErr;
        if (readFileBin(u8path(prefabPath), rawText, readErr)) {
            try {
                raw = ordered_json::parse(rawText);
            } catch (const std::exception&) {
                raw = ordered_json();   // 解析失败已由 loadPrefabTree 报出
            }
        }
    }

    // 声明快照与写入链只在请求 layoutSources 时采集（开关采集不得改变计算：见测试
    // "开启采集时状态数值与 state 一致"）
    const bool traceNeeded = std::find(request.include.begin(), request.include.end(),
                                       std::string("layoutSources")) != request.include.end();

    std::map<int, ordered_json> declaredByIdx;
    if (traceNeeded) {
        const bool dxProject = !pr::hdProjectRoot(prefabPath).empty();
        for (const auto& kv : tree.byIdx) {
            pr::Node* node = kv.second;
            ordered_json d = ordered_json::object();
            d["width"] = node->width;
            d["height"] = node->height;
            d["x"] = node->posX;
            d["y"] = node->posY;
            d["anchorX"] = node->anchorX;
            d["anchorY"] = node->anchorY;
            bool contentSizeDeclared = false;
            bool anchorPointDeclared = false;
            if (raw.is_array() && node->idx >= 0 && node->idx < static_cast<int>(raw.size())
                && raw[node->idx].is_object()) {
                const ordered_json& obj = raw[node->idx];
                contentSizeDeclared = obj.find("_contentSize") != obj.end();
                anchorPointDeclared = obj.find("_anchorPoint") != obj.end();
            }
            d["contentSizeDeclared"] = contentSizeDeclared;
            d["anchorPointDeclared"] = anchorPointDeclared;
            pr::Comp* widget = node->getComponent("cc.Widget");
            d["hasWidget"] = widget != nullptr;
            if (widget != nullptr) {
                const ordered_json& wd = widget->json();
                d["widgetAlignFlags"] = static_cast<int>(pr::numOr(pr::member(wd, "_alignFlags"), 0.0));
                ordered_json margins = ordered_json::object();
                for (const char* key : {"_left", "_right", "_top", "_bottom",
                                        "_horizontalCenter", "_verticalCenter"}) {
                    auto it = wd.find(key);
                    margins[key] = it != wd.end() ? *it : ordered_json();
                }
                d["widgetMargins"] = margins;
                if (dxProject) {
                    for (const char* key : {pr::dxwidget::positionType, pr::dxwidget::sizeType, pr::dxwidget::target, pr::dxwidget::width, pr::dxwidget::height,
                                            pr::dxwidget::widthOffset, pr::dxwidget::heightOffset}) {
                        const auto field = wd.find(key);
                        if (field != wd.end()) d[key] = *field;
                    }
                }
            }
            declaredByIdx[node->idx] = std::move(d);
        }
    }

    pr::PipelineOptions popt;
    popt.canvasW = canvasW;
    popt.canvasH = canvasH;
    std::vector<pr::Diagnostic> diagnostics;
    popt.diagnostics = &diagnostics;
    pr::LayoutTrace trace;
    {
        pr::ScopedLayoutTrace capture(traceNeeded ? &trace : nullptr);
        pr::preparePrefabLayout(tree, prefabPath, popt);
    }

    // 写入链按源索引分组（与状态/像素无关，仅采集）
    std::map<int, ordered_json> writesByIdx;
    for (const pr::LayoutWrite& w : trace.writes) {
        ordered_json item = ordered_json::object();
        item["axis"] = w.axis;
        item["stage"] = w.stage;
        item["componentType"] = w.componentType;
        if (w.sourceComponentIndex >= 0) item["sourceComponentIndex"] = w.sourceComponentIndex;
        if (!w.field.empty()) item["field"] = w.field;
        item["before"] = w.before;
        item["after"] = w.after;
        item["changed"] = w.changed;
        auto it = writesByIdx.find(w.nodeIndex);
        if (it == writesByIdx.end()) {
            ordered_json arr = ordered_json::array();
            arr.push_back(item);
            writesByIdx[w.nodeIndex] = std::move(arr);
        } else {
            it->second.push_back(item);
        }
    }

    const ordered_json state = pr::buildPreviewState(tree.root, canvasW, canvasH, prefabPath);
    const ordered_json& stateNodes = state["nodes"];

    // 节点视图：顺序、身份与路径都取自 state，保证与 state 口径逐值一致
    std::vector<pr::QueryNodeView> views;
    views.reserve(stateNodes.size());
    std::map<int, std::string> idByIndex;
    std::map<std::string, std::vector<std::string>> childrenOf;   // 父节点 id → 子节点 id（按 state 顺序）
    pr::NodeIdentityMap identities;
    int textComponents = 0;
    int spriteComponents = 0;

    for (const ordered_json& n : stateNodes) {
        const int idx = std::atoi(n["sourceId"].get<std::string>().c_str());
        pr::QueryNodeView view;
        view.state = &n;
        view.sourceObjectIndex = idx;
        auto nodeIt = tree.byIdx.find(idx);
        view.node = nodeIt == tree.byIdx.end() ? nullptr : nodeIt->second;
        auto declaredIt = declaredByIdx.find(idx);
        if (declaredIt != declaredByIdx.end()) view.declared = &declaredIt->second;
        auto writesIt = writesByIdx.find(idx);
        if (writesIt != writesByIdx.end()) view.writes = &writesIt->second;
        views.push_back(view);

        const std::string id = n["id"].get<std::string>();
        idByIndex[idx] = id;
        const ordered_json& parentId = n["parentId"];
        if (parentId.is_string()) childrenOf[parentId.get<std::string>()].push_back(id);

        pr::NodeIdentity ident;
        ident.id = id;
        ident.uuid = n["uuid"].get<std::string>();
        ident.path = n["path"].get<std::string>();
        ident.pathOccurrence = n["pathOccurrence"].get<int>();
        ident.parentId = parentId.is_string() ? parentId.get<std::string>() : std::string();
        ident.siblingIndex = n["siblingIndex"].get<int>();
        identities[idx] = ident;

        for (const ordered_json& c : n["components"]) {
            const std::string type = c["type"].get<std::string>();
            if (type == "cc.Label" || type == "cc.RichText") textComponents++;
            if (type == "cc.Sprite") spriteComponents++;
        }
    }

    // 文本排版事实（F05）：只在请求 text 组时构造。容器必须活到投影阶段，
    // 不能放在 if 块内（否则 view.textFacts 会成为悬垂指针）。
    std::map<int, ordered_json> textFactsByIdx;
    if (std::find(request.include.begin(), request.include.end(), std::string("text"))
        != request.include.end()) {
        const std::shared_ptr<const pr::AssetIndex> indexRef =
            pr::AssetIndex::forPrefab(prefabPath);
        const pr::AssetIndex& index = *indexRef;
        for (pr::QueryNodeView& v : views) {
            auto it = textFactsByIdx.emplace(
                v.sourceObjectIndex, buildTextFacts(v.node, *v.state, index)).first;
            v.textFacts = &it->second;
        }
    }

    // 资源解析事实（F06）：只在请求 resource 组时构造（容器必须活到投影阶段）
    std::map<int, ordered_json> resourceFactsByIdx;
    if (std::find(request.include.begin(), request.include.end(), std::string("resource"))
        != request.include.end()) {
        const std::shared_ptr<const pr::AssetIndex> indexRef =
            pr::AssetIndex::forPrefab(prefabPath);
        const pr::AssetIndex& index = *indexRef;
        for (pr::QueryNodeView& v : views) {
            auto it = resourceFactsByIdx.emplace(
                v.sourceObjectIndex, buildResourceFacts(*v.state, index)).first;
            v.resourceFacts = &it->second;
        }
    }

    ordered_json unknowns = ordered_json::array();

    // 未建模组件：从序列化对象直接扫描（state 的 components 只含 cc.* 组件）
    collectUnmodeledComponents(raw, identities, unknowns);
    {
        ordered_json u = ordered_json::object();
        u["kind"] = "lua-not-executed";
        u["note"] = "Lua 未执行：脚本驱动的布局/显隐变化不在本结果内";
        unknowns.push_back(u);
    }
    {
        ordered_json u = ordered_json::object();
        u["kind"] = "runtime-not-simulated";
        u["note"] = "动画、交互态与动态注入未模拟";
        unknowns.push_back(u);
    }

    ordered_json data = ordered_json::object();
    data["nodeCount"] = static_cast<int>(views.size());

    // 显式端点测量（与 select 相互独立；缺端点/多义端点返回不可比较及 null 差值）
    if (!request.measures.empty()) {
        std::map<int, const ordered_json*> byIndex;
        std::map<std::string, const ordered_json*> byId;
        std::map<std::string, std::vector<const ordered_json*>> byPath;
        for (const pr::QueryNodeView& v : views) {
            byIndex[v.sourceObjectIndex] = v.state;
            byId[pr::strOr(pr::member(*v.state, "id"), "")] = v.state;
            byPath[pr::strOr(pr::member(*v.state, "path"), "")].push_back(v.state);
        }
        // 先解析端点，再只为 imageVisual 端点采集图片层（大画布采样很贵）
        std::vector<ResolvedEndpoint> resolvedA;
        std::vector<ResolvedEndpoint> resolvedB;
        std::set<std::pair<int, std::string>> visualNeeded;
        for (const pr::MeasureRequest& m : request.measures) {
            resolvedA.push_back(resolveEndpoint(m.a, byIndex, byId, byPath));
            resolvedB.push_back(resolveEndpoint(m.b, byIndex, byId, byPath));
            if (m.a.basis != "layout" && resolvedA.back().state != nullptr) {
                visualNeeded.insert({endpointSourceIndex(resolvedA.back()), m.a.basis});
            }
            if (m.b.basis != "layout" && resolvedB.back().state != nullptr) {
                visualNeeded.insert({endpointSourceIndex(resolvedB.back()), m.b.basis});
            }
        }
        VisualMap imageVisuals;
        if (!visualNeeded.empty()) {
            const std::shared_ptr<const pr::AssetIndex> visIndexRef =
                pr::AssetIndex::forPrefab(prefabPath);
            pr::AtlasCache visAtlas(*visIndexRef);
            pr::RenderOptions visOpts;
            visOpts.canvasWidth = static_cast<int>(canvasW);
            visOpts.canvasHeight = static_cast<int>(canvasH);
            visOpts.scale = scale;
            for (const auto& need : visualNeeded) {
                auto nodeIt = tree.byIdx.find(need.first);
                if (nodeIt == tree.byIdx.end() || nodeIt->second == nullptr) continue;
                imageVisuals[need] = collectVisual(*nodeIt->second, need.second, *visIndexRef,
                                                  visAtlas, visOpts);
            }
        }
        ordered_json measurements = ordered_json::array();
        for (size_t i = 0; i < request.measures.size(); i++) {
            measurements.push_back(measureJson(request.measures[i], resolvedA[i], resolvedB[i],
                                               imageVisuals));
        }
        data["measurements"] = measurements;
    }

    if (request.selectApplied) {
        // 目标：按 state 顺序
        std::vector<std::string> targetIds;
        std::map<std::string, std::vector<std::string>> reasonsById;
        for (const pr::QueryNodeView& v : views) {
            std::vector<std::string> reasons;
            if (pr::matchNode(v, request, reasons)) {
                const std::string id = idByIndex[v.sourceObjectIndex];
                targetIds.push_back(id);
                reasonsById[id] = std::move(reasons);
            }
        }

        // 上下文：一层扩展，不含引用关系（F10 未上线，不伪称覆盖）
        std::map<std::string, std::set<std::string>> contextRoles;
        if (request.context != "none" && !targetIds.empty()) {
            std::set<std::string> targetSet(targetIds.begin(), targetIds.end());
            for (const pr::QueryNodeView& v : views) {
                if (!targetSet.count(idByIndex[v.sourceObjectIndex])) continue;
                if (v.node == nullptr) continue;
                if (request.context == "ancestors" || request.context == "related") {
                    for (pr::Node* p = v.node->parent; p != nullptr; p = p->parent) {
                        contextRoles[idByIndex[p->idx]].insert("context:ancestor");
                    }
                }
                if (request.context == "related") {
                    for (pr::Node* c : v.node->children) {
                        contextRoles[idByIndex[c->idx]].insert("context:child");
                    }
                    if (v.node->parent != nullptr) {
                        for (pr::Node* s : v.node->parent->children) {
                            if (s != v.node) contextRoles[idByIndex[s->idx]].insert("context:sibling");
                        }
                    }
                }
            }
            for (const std::string& id : targetIds) contextRoles.erase(id);   // 目标优先，不重复
        }

        ordered_json nodes = ordered_json::array();
        for (const pr::QueryNodeView& v : views) {
            const std::string id = idByIndex[v.sourceObjectIndex];
            auto reasonIt = reasonsById.find(id);
            if (reasonIt == reasonsById.end()) continue;
            auto childIt = childrenOf.find(id);
            nodes.push_back(pr::projectNode(v, request, {"target"}, true, reasonIt->second,
                                            childIt == childrenOf.end()
                                                ? std::vector<std::string>()
                                                : childIt->second));
        }
        for (const pr::QueryNodeView& v : views) {
            const std::string id = idByIndex[v.sourceObjectIndex];
            if (reasonsById.count(id)) continue;
            auto roleIt = contextRoles.find(id);
            if (roleIt == contextRoles.end()) continue;
            const std::vector<std::string> roles(roleIt->second.begin(), roleIt->second.end());
            auto childIt = childrenOf.find(id);
            nodes.push_back(pr::projectNode(v, request, roles, false, {},
                                            childIt == childrenOf.end()
                                                ? std::vector<std::string>()
                                                : childIt->second));
        }

        ordered_json select = ordered_json::object();
        select["applied"] = true;
        ordered_json all = ordered_json::array();
        for (const pr::SelectCondition& c : request.all) all.push_back(pr::conditionJson(c));
        ordered_json any = ordered_json::array();
        for (const pr::SelectCondition& c : request.any) any.push_back(pr::conditionJson(c));
        select["all"] = all;
        select["any"] = any;
        data["select"] = select;
        data["context"] = request.context;
        data["include"] = request.include;
        data["matchedCount"] = static_cast<int>(targetIds.size());
        data["returnedCount"] = static_cast<int>(nodes.size());
        data["nodes"] = nodes;
    } else {
        ordered_json select = ordered_json::object();
        select["applied"] = false;
        data["select"] = select;
        // 未筛选：只给计数摘要；要全体节点必须显式给出 select 范围
    }

    pr::ResultEnvelope env;
    env.command = "query";
    env.ok = true;
    env.exitCode = 0;
    env.strict = a.has("strict");
    env.input = input;
    env.canvasW = canvasW;
    env.canvasH = canvasH;
    env.scale = scale;
    env.execution.layoutCalculated = true;
    env.execution.textMeasured = textComponents > 0;
    env.execution.resourceResolved = spriteComponents > 0;
    env.execution.textComponentCount = textComponents;
    env.execution.spriteComponentCount = spriteComponents;
    env.data = data;
    env.diagnostics = std::move(diagnostics);
    env.unknowns = unknowns;
    return pr::emitResultEnvelope(env, &identities, pretty);
}
