// commands_incr_selftest.cpp — incr-selftest 子命令：验证增量重绘（脏矩形局部重绘）与全量重绘
// 逐字节一致。
//
// 这是开发期验证工具（不参与产品逻辑）：
//   1) 裁剪精确性：对同一棵树用随机矩形裁剪重渲染，结果必须与全量结果逐字节相同
//      （矩形外保持原值、矩形内数值一致），直接验证渲染器 ClipRect 的正确性。
//   2) 增量等价性：对若干真实编辑（移动/改尺寸/旋转/改颜色/改文本），按 GUI 的脏区算法
//      （脏节点子树包围盒 ∪ 所有包围盒变化节点的旧盒∪新盒）做局部重绘，结果必须与全量重绘
//      逐字节相同。
//
// 用法: prefab_render incr-selftest <prefab> [--canvas-w N] [--canvas-h N] [--rects N] [--pretty]
// 退出码：全部通过 0，任一不一致 1，参数错误 2。
#include "pipeline.h"
#include "render_cli.h"
#include "render_node.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

struct R4 {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

bool sameRect(const R4& a, const R4& b) {
    return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1;
}

void unionInto(R4& acc, bool& any, const R4& r) {
    if (!any) { acc = r; any = true; return; }
    acc.x0 = std::min(acc.x0, r.x0); acc.y0 = std::min(acc.y0, r.y0);
    acc.x1 = std::max(acc.x1, r.x1); acc.y1 = std::max(acc.y1, r.y1);
}

void collectRects(const pr::Node& node, const pr::Viewport& vp,
                  const std::map<int, pr::Node*>& byIdx, std::map<int, R4>& out) {
    const auto it = byIdx.find(node.idx);
    if (it != byIdx.end() && it->second == &node) {
        R4 r;
        pr::nodeScreenBounds(node, vp, r.x0, r.y0, r.x1, r.y1);
        out[node.idx] = r;
    }
    for (const pr::Node* child : node.children) collectRects(*child, vp, byIdx, out);
}

R4 subtreeBounds(const pr::Node& node, const pr::Viewport& vp) {
    R4 r;
    pr::nodeScreenBounds(node, vp, r.x0, r.y0, r.x1, r.y1);
    for (const pr::Node* child : node.children) {
        const R4 c = subtreeBounds(*child, vp);
        r.x0 = std::min(r.x0, c.x0); r.y0 = std::min(r.y0, c.y0);
        r.x1 = std::max(r.x1, c.x1); r.y1 = std::max(r.y1, c.y1);
    }
    return r;
}

bool imagesEqual(const pr::Image& a, const pr::Image& b) {
    return a.width == b.width && a.height == b.height && a.pixels == b.pixels;
}

std::string diffSummary(const pr::Image& a, const pr::Image& b, int& px, R4& bbox) {
    px = 0;
    bbox = R4{};
    bool any = false;
    if (a.width != b.width || a.height != b.height)
        return "尺寸不同: " + std::to_string(a.width) + "x" + std::to_string(a.height) + " vs " +
               std::to_string(b.width) + "x" + std::to_string(b.height);
    for (int y = 0; y < a.height; y++) {
        for (int x = 0; x < a.width; x++) {
            const uint8_t* pa = a.at(x, y);
            const uint8_t* pb = b.at(x, y);
            if (pa[0] == pb[0] && pa[1] == pb[1] && pa[2] == pb[2] && pa[3] == pb[3]) continue;
            px++;
            unionInto(bbox, any, R4{x, y, x + 1, y + 1});
        }
    }
    if (any)
        return std::to_string(px) + " 像素不同，范围 [" + std::to_string(bbox.x0) + "," +
               std::to_string(bbox.y0) + "]-[" + std::to_string(bbox.x1) + "," +
               std::to_string(bbox.y1) + "]";
    return "";
}

// 找一个带可用精灵帧的节点 id：优先「非根、叶子、尺寸较小」的节点，
// 以代表真实的“编辑某个小控件”场景（编辑根节点会让整棵树变化，退化为全量）。
int findSpriteNode(const ordered_json& arr) {
    const int root = rootId(arr);
    int best = -1;
    long long bestScore = -1;
    for (int id = 0; id < int(arr.size()); ++id) {
        if (!isNode(arr[id]) || id == root) continue;
        bool hasFrame = false;
        for (int cid : compIds(arr, id)) {
            const auto& c = arr[cid];
            if (c.value("__type__", "") != "cc.Sprite") continue;
            if (c.contains("_spriteFrame") && c["_spriteFrame"].is_object() &&
                c["_spriteFrame"].value("__uuid__", "") != "") { hasFrame = true; break; }
        }
        if (!hasFrame) continue;
        const long long childCount = static_cast<long long>(childIds(arr, id).size());
        long long area = 0;
        if (arr[id].contains("_contentSize") && arr[id]["_contentSize"].is_object()) {
            const auto& cs = arr[id]["_contentSize"];
            const double w = cs.value("width", 0.0), h = cs.value("height", 0.0);
            const double s = w * h;
            if (s > 0 && s < 4e6) area = static_cast<long long>(s);
            else area = 4000000;   // 缺尺寸/超大：排到后面
        } else {
            area = 4000000;
        }
        const long long score = childCount * 100000000LL + area;
        if (best < 0 || score < bestScore) { best = id; bestScore = score; }
    }
    return best;
}

int findLabelNode(const ordered_json& arr, int& compId) {
    compId = -1;
    const int root = rootId(arr);
    int best = -1;
    long long bestScore = -1;
    for (int id = 0; id < int(arr.size()); ++id) {
        if (!isNode(arr[id]) || id == root) continue;
        for (int cid : compIds(arr, id)) {
            const auto& c = arr[cid];
            if (c.value("__type__", "") != "cc.Label" || !c.contains("_string") ||
                !c["_string"].is_string()) continue;
            const long long childCount = static_cast<long long>(childIds(arr, id).size());
            const auto& s = c["_string"].get_ref<const std::string&>();
            const long long score = childCount * 100000000LL + static_cast<long long>(s.size());
            if (best < 0 || score < bestScore) { best = id; compId = cid; bestScore = score; }
            break;
        }
    }
    return best;
}

} // namespace

int cmdIncrSelftest(const Args& a) {
    if (a.pos.empty()) {
        printErr("用法: prefab_render incr-selftest <prefab> [--canvas-w N] [--canvas-h N] "
                 "[--rects N]");
        return 2;
    }
    const std::string prefabPath = a.pos[0];
    int canvasW = 1600, canvasH = 900, rectCount = 40;
    if (a.optPresent("canvas-w")) canvasW = std::atoi(a.get("canvas-w").c_str());
    if (a.optPresent("canvas-h")) canvasH = std::atoi(a.get("canvas-h").c_str());
    if (a.optPresent("rects")) rectCount = std::atoi(a.get("rects").c_str());
    if (canvasW <= 0 || canvasH <= 0 || rectCount < 0) { printErr("参数非法"); return 2; }

    PrefabDoc doc;
    std::string err = doc.load(u8path(prefabPath));
    if (!err.empty()) { printErr(err); return 1; }

    const std::shared_ptr<const pr::AssetIndex> indexRef = pr::AssetIndex::forPrefab(prefabPath);
    const pr::AssetIndex& index = *indexRef;
    pr::AtlasCache atlas(index);

    pr::PipelineOptions po;
    po.canvasW = canvasW;
    po.canvasH = canvasH;
    po.centerContentByBounds = true;   // 与 GUI 预览同口径

    pr::RenderOptions ro;
    ro.canvasWidth = canvasW;
    ro.canvasHeight = canvasH;
    ro.scale = 1.0;
    ro.showBackground = true;
    ro.showText = true;
    ro.sprites = true;
    ro.textRasterBackend = "freetype";

    pr::Viewport vp;
    vp.imgW = canvasW; vp.imgH = canvasH; vp.scale = 1.0; vp.offsetX = 0.0; vp.offsetY = 0.0;

    auto buildTree = [&](const ordered_json& arr, pr::PrefabTree& tree) -> std::string {
        std::string e;
        if (!pr::parsePrefabTreeData(arr, tree, e)) return e;
        pr::preparePrefabLayout(tree, prefabPath, po);
        return "";
    };

    // 基准：全量渲染
    pr::PrefabTree base;
    if (!(err = buildTree(doc.arr, base)).empty()) { printErr(err); return 1; }
    pr::Image baseImg;
    pr::RenderStats baseStats;
    if (!pr::renderPreview(base.root, index, atlas, ro, baseImg, baseStats, err)) {
        printErr(err);
        return 1;
    }
    std::map<int, R4> baseRects;
    collectRects(*base.root, vp, base.byIdx, baseRects);

    ordered_json report = ordered_json::object();
    report["prefab"] = prefabPath;
    report["canvas"] = {canvasW, canvasH};
    report["image"] = {baseImg.width, baseImg.height};
    bool allPass = true;

    // ---- 1) 裁剪精确性：随机矩形裁剪重渲染必须与全量逐字节一致 ----
    ordered_json clipCases = ordered_json::array();
    int clipFail = 0;
    {
        std::mt19937 rng(12345u);
        std::uniform_int_distribution<int> dx(0, canvasW - 1), dy(0, canvasH - 1);
        std::uniform_int_distribution<int> dw(1, std::max(1, canvasW / 4));
        std::uniform_int_distribution<int> dh(1, std::max(1, canvasH / 4));
        for (int k = 0; k < rectCount; k++) {
            const int x0 = dx(rng), y0 = dy(rng);
            const int x1 = std::min(canvasW, x0 + dw(rng));
            const int y1 = std::min(canvasH, y0 + dh(rng));
            pr::RenderOptions rc = ro;
            rc.clip.active = true;
            rc.clip.x0 = x0; rc.clip.y0 = y0; rc.clip.x1 = x1; rc.clip.y1 = y1;
            rc.reuseTarget = true;
            pr::Image img = baseImg;
            pr::RenderStats st;
            if (!pr::renderPreview(base.root, index, atlas, rc, img, st, err)) {
                printErr(err);
                return 1;
            }
            int px = 0; R4 bbox;
            const std::string d = imagesEqual(img, baseImg) ? "" : diffSummary(img, baseImg, px, bbox);
            if (!d.empty()) {
                clipFail++;
                ordered_json c = ordered_json::object();
                c["rect"] = {x0, y0, x1, y1};
                c["diff"] = d;
                clipCases.push_back(std::move(c));
            }
        }
    }
    report["clip_exactness"] = ordered_json{{"cases", rectCount}, {"failed", clipFail}};
    if (!clipCases.empty()) report["clip_failures"] = clipCases;
    if (clipFail != 0) allPass = false;

    // ---- 2) 增量等价性：编辑 → 脏区局部重绘 vs 全量重绘 ----
    ordered_json editCases = ordered_json::array();
    ordered_json detail = ordered_json::array();
    int editFail = 0, editRun = 0, editSkipped = 0;

    const int spriteId = findSpriteNode(doc.arr);
    int labelComp = -1;
    const int labelId = findLabelNode(doc.arr, labelComp);

    struct Edit {
        std::string name;
        int id;
        std::function<void(ordered_json&)> apply;
    };
    std::vector<Edit> edits;

    auto addEdit = [&](const std::string& name, int id,
                       const std::function<void(ordered_json&, int)>& fn) {
        if (id < 0) return;
        edits.push_back({name, id, [id, fn](ordered_json& arr) { fn(arr, id); }});
    };
    if (spriteId >= 0) {
        addEdit("move", spriteId, [](ordered_json& arr, int id) {
            if (arr[id].contains("_trs") && arr[id]["_trs"].contains("array") &&
                arr[id]["_trs"]["array"].size() >= 1) {
                double v = arr[id]["_trs"]["array"][0].get<double>();
                arr[id]["_trs"]["array"][0] = v + 17.0;
            }
        });
        addEdit("size", spriteId, [](ordered_json& arr, int id) {
            if (arr[id].contains("_contentSize") && arr[id]["_contentSize"].is_object()) {
                auto& cs = arr[id]["_contentSize"];
                if (cs.contains("width")) cs["width"] = cs["width"].get<double>() + 13.0;
                if (cs.contains("height")) cs["height"] = cs["height"].get<double>() + 7.0;
            }
        });
        addEdit("rotate", spriteId, [](ordered_json& arr, int id) {
            if (arr[id].contains("_trs") && arr[id]["_trs"].contains("array") &&
                arr[id]["_trs"]["array"].size() >= 7) {
                const double deg = 20.0, half = deg * 3.14159265358979323846 / 360.0;
                auto& t = arr[id]["_trs"]["array"];
                t[3] = 0.0; t[4] = 0.0; t[5] = std::sin(half); t[6] = std::cos(half);
                arr[id]["_eulerAngles"] = ordered_json{{"__type__", "cc.Vec3"}, {"x", 0.0}, {"y", 0.0}, {"z", deg}};
            }
        });
        addEdit("color", spriteId, [](ordered_json& arr, int id) {
            if (arr[id].contains("_color") && arr[id]["_color"].is_object()) {
                auto& c = arr[id]["_color"];
                if (c.contains("r")) c["r"] = (c["r"].get<int>() + 40) % 256;
            }
        });
    }
    if (labelId >= 0 && labelComp >= 0) {
        addEdit("text", labelId, [labelComp](ordered_json& arr, int) {
            if (arr[labelComp].contains("_string") && arr[labelComp]["_string"].is_string())
                arr[labelComp]["_string"] = arr[labelComp]["_string"].get<std::string>() + "X";
        });
    }

    for (const Edit& e : edits) {
        ordered_json arr2 = doc.arr;
        e.apply(arr2);
        pr::PrefabTree t2;
        if (!(err = buildTree(arr2, t2)).empty()) {
            ordered_json c = ordered_json::object();
            c["edit"] = e.name; c["error"] = err;
            editCases.push_back(std::move(c));
            editFail++;
            continue;
        }
        std::map<int, R4> rects2;
        collectRects(*t2.root, vp, t2.byIdx, rects2);

        R4 dirty{};
        bool any = false;
        const auto chIt = t2.byIdx.find(e.id);
        if (chIt != t2.byIdx.end()) unionInto(dirty, any, subtreeBounds(*chIt->second, vp));
        for (const auto& kv : rects2) {
            const auto it = baseRects.find(kv.first);
            if (it == baseRects.end() || !sameRect(it->second, kv.second)) {
                unionInto(dirty, any, kv.second);
                if (it != baseRects.end()) unionInto(dirty, any, it->second);
            }
        }
        const int pad = 4;
        dirty.x0 = std::max(0, dirty.x0 - pad);
        dirty.y0 = std::max(0, dirty.y0 - pad);
        dirty.x1 = std::min(canvasW, dirty.x1 + pad);
        dirty.y1 = std::min(canvasH, dirty.y1 + pad);
        const long long area = static_cast<long long>(std::max(0, dirty.x1 - dirty.x0)) *
                               std::max(0, dirty.y1 - dirty.y0);
        const long long canvas = static_cast<long long>(canvasW) * canvasH;
        if (!any || dirty.x1 <= dirty.x0 || dirty.y1 <= dirty.y0 || area * 10 >= canvas * 9) {
            editSkipped++;   // 脏区为空或接近整幅 → GUI 会退回全量，此处不适用增量
            ordered_json c = ordered_json::object();
            c["edit"] = e.name; c["node"] = e.id; c["status"] = "skip-degenerate";
            c["dirty_area_pct"] = canvas > 0 ? (100.0 * static_cast<double>(area) / canvas) : 0.0;
            detail.push_back(std::move(c));
            continue;
        }

        pr::RenderOptions ri = ro;
        ri.clip.active = true;
        ri.clip.x0 = dirty.x0; ri.clip.y0 = dirty.y0;
        ri.clip.x1 = dirty.x1; ri.clip.y1 = dirty.y1;
        ri.reuseTarget = true;
        pr::Image inc = baseImg;
        pr::RenderStats sti;
        if (!pr::renderPreview(t2.root, index, atlas, ri, inc, sti, err)) {
            printErr(err);
            return 1;
        }
        pr::Image full;
        pr::RenderStats stf;
        if (!pr::renderPreview(t2.root, index, atlas, ro, full, stf, err)) {
            printErr(err);
            return 1;
        }
        editRun++;
        int px = 0; R4 bbox;
        const std::string d = imagesEqual(inc, full) ? "" : diffSummary(inc, full, px, bbox);
        {
            ordered_json c = ordered_json::object();
            c["edit"] = e.name; c["node"] = e.id;
            c["status"] = d.empty() ? "pass" : "fail";
            c["dirty"] = {dirty.x0, dirty.y0, dirty.x1, dirty.y1};
            c["dirty_area_pct"] = 100.0 * static_cast<double>(area) / canvas;
            if (!d.empty()) c["diff"] = d;
            detail.push_back(std::move(c));
        }
        if (!d.empty()) {
            editFail++;
            ordered_json c = ordered_json::object();
            c["edit"] = e.name; c["node"] = e.id;
            c["dirty"] = {dirty.x0, dirty.y0, dirty.x1, dirty.y1};
            c["diff"] = d;
            editCases.push_back(std::move(c));
        }
    }
    report["incremental"] = ordered_json{{"cases", editRun}, {"failed", editFail}, {"skipped", editSkipped}};
    report["incremental_cases"] = detail;
    if (!editCases.empty()) report["incremental_failures"] = editCases;
    if (editFail != 0) allPass = false;

    report["ok"] = allPass;
    printJson(report, a.has("pretty"));
    return allPass ? 0 : 1;
}