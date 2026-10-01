// slice_exporter.cpp — 切片导出（对应 slice_exporter.py 的 export_prefab_slices /
// export_prefab_node_slices 以及精灵 PNG / 九宫格 / 合成图 / stale 清理子系统）
//
// 明示边界（不静默降级）：
//   * `_build_slice_piece_specs` / `_export_slice_piece_assets` / `_clamp_slice_borders`
//     在参考实现中**无任何调用点**（九宫格 pieces 特性未启用），故未移植；
//     现网 slice9 只产出 renderedFile。
//   * 缺资源（SpriteFrame 解析不到、贴图缺失）按参考实现记入 warnings 并计数，
//     PNG 编码器与 PIL 不同（文件字节不同），对拍按解码后的 RGBA 像素比较。
#include "slice_exporter.h"

#include "asset_index.h"
#include "json_util.h"
#include "pipeline.h"
#include "prefab_tree.h"
#include "py_semantics.h"
#include "render_node.h"
#include "sha1.h"
#include "slice_manifest.h"
#include "slice_sprite_info.h"
#include "sprite_frame.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pr {
namespace {

// ---------------- Python os.path / 命名 小工具 ----------------

// UTF-8 字符串 → fs::path（Windows 下必须走 u8path，不能直接 fs::path(std::string)）
fs::path P(const std::string& utf8) { return u8path(utf8); }

// os.path.abspath 的等价：绝对化 + 本地分隔符
std::string absNativePath(const std::string& utf8) {
    std::error_code ec;
    fs::path p = fs::absolute(u8path(utf8), ec);
    if (ec) p = u8path(utf8);
    p.make_preferred();
    return p.u8string();
}

std::string basenameOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

// os.path.splitext 的去扩展名部分（basename 以点开头时视为无扩展名）
std::string splitextStemOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t baseStart = (slash == std::string::npos) ? 0 : slash + 1;
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || dot <= baseStart) return path;
    return path.substr(0, dot);
}

// os.path.splitext 的扩展名（含点；无扩展名返回空）
std::string splitextExtOf(const std::string& path) {
    const size_t slash = path.find_last_of("/\\");
    const size_t baseStart = (slash == std::string::npos) ? 0 : slash + 1;
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || dot <= baseStart) return "";
    return path.substr(dot);
}

// Windows os.path.normcase：小写化并把 "/" 换成 "\"
std::string normcasePath(const std::string& path) {
    std::string out = path;
    for (char& c : out) {
        if (c == '/') c = '\\';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string pyStrip(const std::string& s) {
    size_t b = 0, e = s.size();
    auto isWS = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
    };
    while (b < e && isWS(static_cast<unsigned char>(s[b]))) b++;
    while (e > b && isWS(static_cast<unsigned char>(s[e - 1]))) e--;
    return s.substr(b, e - b);
}

// INVALID_FILE_CHARS_RE = [<>:"/\\|?*\x00-\x1F]+ → 连续非法字符替换为单个 "_"
bool isInvalidFileChar(unsigned char c) {
    return c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|'
           || c == '?' || c == '*' || c <= 0x1F;
}

std::string sanitizeFileBaseName(const std::string& name, const std::string& fallback) {
    std::string s = pyStrip(name);
    std::string out;
    bool inRun = false;
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (isInvalidFileChar(c)) {
            if (!inRun) out.push_back('_');
            inRun = true;
        } else {
            out.push_back(ch);
            inRun = false;
        }
    }
    // rstrip(". ") 然后 strip()
    size_t e = out.size();
    while (e > 0 && (out[e - 1] == '.' || out[e - 1] == ' ')) e--;
    out.erase(e);
    out = pyStrip(out);
    return out.empty() ? fallback : out;
}

int pyRoundInt(double v) {
    return static_cast<int>(std::nearbyint(v));
}

std::string utcTimestamp() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[64];
    std::strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S GMT", &tm);
    return buf;
}

std::vector<std::string> listDirNames(const fs::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return names;
    for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        names.push_back(it->path().filename().u8string());
    }
    return names;
}

// ---------------- 导出状态 ----------------

struct SpriteExportResult {
    bool ok = false;
    std::string reason;
    std::string exportFile;
    bool isDeduped = false;
    std::string reusedFrom;
    int rawWidth = 0;
    int rawHeight = 0;
    std::string dedupeKey;
};

struct ExportState {
    std::string outputDir;
    int canvasW = 1600;
    int canvasH = 900;
    bool showWireframe = false;
    bool showNames = false;
    bool showText = true;
    bool noSprites = false;
    std::string textRasterBackend = "skia";
    std::string spriteSampler = "engine-quad";
    const AssetIndex* index = nullptr;
    AtlasCache* atlas = nullptr;
    ordered_json warnings = ordered_json::array();
    std::map<std::string, int> nameRegistry;
    std::map<std::string, SpriteExportResult> dedupeRegistry;   // 签名 → 首次导出结果
    int nodeCounter = 0;
    int uniqueFiles = 0;
    int duplicateFiles = 0;
};

std::string reserveUniqueFileName(const std::string& baseName, ExportState& state) {
    int& count = state.nameRegistry[baseName];
    const int current = count;
    count = current + 1;
    if (current <= 0) return baseName + ".png";
    return baseName + "_" + std::to_string(current + 1) + ".png";
}

void appendWarning(ExportState& state, const std::string& type, const std::string& message,
                   Node* node, const std::vector<int>& pathIndices, bool hasNode) {
    ordered_json payload = ordered_json::object();
    payload["type"] = type;
    payload["severity"] = "warning";
    payload["message"] = message;
    if (hasNode && node != nullptr) {
        payload["nodeName"] = node->name;
        payload["nodeIndex"] = node->idx;
    }
    if (!pathIndices.empty()) payload["pathIndices"] = pathIndices;
    state.warnings.push_back(std::move(payload));
}

// ---------------- 精灵帧解析与图像读取 ----------------

// 对应 _resolve_node_sprite_frame：返回 SpriteFrame 元数据（未解析到返回 null），
// 并通过 spriteData 回传 cc.Sprite 组件数据（对应 Python 的 sprite_comp.data）
const SpriteMeta* spriteMetaForNode(Node* node, const AssetIndex& index,
                                    const ordered_json** spriteData) {
    Comp* spriteComp = node->getEnabledComponent("cc.Sprite");
    if (spriteComp == nullptr) {
        if (spriteData != nullptr) *spriteData = nullptr;
        return nullptr;
    }
    const ordered_json& data = spriteComp->json();
    if (spriteData != nullptr) *spriteData = &data;
    const ordered_json& ref = member(data, "_spriteFrame");
    if (!ref.is_object()) return nullptr;
    const ordered_json& uuidNode = member(ref, "__uuid__");
    const std::string uuid = uuidNode.is_string() ? uuidNode.get<std::string>() : "";
    if (uuid.empty()) return nullptr;
    return index.resolveSpriteFrame(uuid);
}

// _get_raw_sprite_node_image
bool getRawSpriteNodeImage(Node* node, const AssetIndex& index, AtlasCache& atlas, Image& out) {
    const SpriteMeta* info = spriteMetaForNode(node, index, nullptr);
    if (info == nullptr) return false;
    return atlas.getSpriteImage(*info, out);
}

// _export_sprite_image
SpriteExportResult exportSpriteImage(Node* node, ExportState& state) {
    SpriteExportResult result;
    Image img;
    if (!getRawSpriteNodeImage(node, *state.index, *state.atlas, img)) {
        result.ok = false;
        result.reason = "sprite-unresolved";
        return result;
    }
    const std::string signature = rgbaSignatureHex(img.width, img.height, img.pixels);
    auto existing = state.dedupeRegistry.find(signature);
    if (existing != state.dedupeRegistry.end()) {
        state.duplicateFiles += 1;
        result.ok = true;
        result.exportFile = existing->second.exportFile;
        result.isDeduped = true;
        result.reusedFrom = existing->second.exportFile;
        result.rawWidth = img.width;
        result.rawHeight = img.height;
        result.dedupeKey = signature;
        return result;
    }

    const std::string fallback = "node_" + std::to_string(node->idx);
    std::string spriteName;
    const SpriteMeta* info = spriteMetaForNode(node, *state.index, nullptr);
    if (info != nullptr) spriteName = info->sprite;
    if (!spriteName.empty()) spriteName = splitextStemOf(spriteName);
    const std::string baseName = sanitizeFileBaseName(spriteName.empty() ? node->name : spriteName,
                                                      fallback);
    const std::string exportFile = reserveUniqueFileName(baseName, state);
    const std::string exportPath = (P(state.outputDir) / P(exportFile)).u8string();
    std::string err;
    if (!writePngRgba(exportPath, img, err)) {
        // 参考实现在此处 img.save 失败会抛异常；本实现显式报告（不静默降级）
        result.ok = false;
        result.reason = "sprite-save-failed: " + err;
        return result;
    }

    SpriteExportResult stored;
    stored.ok = true;
    stored.exportFile = exportFile;
    state.dedupeRegistry[signature] = stored;
    state.uniqueFiles += 1;
    result.ok = true;
    result.exportFile = exportFile;
    result.isDeduped = false;
    result.rawWidth = img.width;
    result.rawHeight = img.height;
    result.dedupeKey = signature;
    return result;
}

// _export_rendered_slice_asset
ordered_json exportRenderedSliceAsset(const Image& rendered, const std::string& baseName,
                                      int targetW, int targetH, ExportState& state) {
    const fs::path sliceDir = P(state.outputDir) / P("_slice9");
    std::error_code ec;
    fs::create_directories(sliceDir, ec);
    const std::string fileBase = sanitizeFileBaseName(
        baseName + "__s9_" + std::to_string(targetW) + "x" + std::to_string(targetH),
        baseName + "__s9");
    const std::string exportFile = reserveUniqueFileName(fileBase, state);
    std::string err;
    if (!writePngRgba((sliceDir / P(exportFile)).u8string(), rendered, err)) {
        return ordered_json();
    }
    state.uniqueFiles += 1;
    ordered_json out = ordered_json::object();
    out["file"] = "_slice9/" + exportFile;
    out["width"] = rendered.width;
    out["height"] = rendered.height;
    return out;
}

// _collect_slice9_payload
ordered_json collectSlice9Payload(Node* node, ExportState& state) {
    Comp* spriteComp = node->getEnabledComponent("cc.Sprite");
    if (spriteComp == nullptr) return ordered_json();
    const ordered_json spriteInfo = collectSpriteInfo(spriteComp->json(), *state.index);
    if (!spriteInfo.is_object() || !truthy(member(spriteInfo, "resolved"))) return ordered_json();
    if (intOr(member(spriteInfo, "spriteType"), 0) != 1) return ordered_json();

    const ordered_json& borders = member(spriteInfo, "borders");
    const int borderTop = intOr(member(borders, "top"), 0);
    const int borderBottom = intOr(member(borders, "bottom"), 0);
    const int borderLeft = intOr(member(borders, "left"), 0);
    const int borderRight = intOr(member(borders, "right"), 0);
    if (borderTop + borderBottom + borderLeft + borderRight <= 0) return ordered_json();

    Image spriteImg;
    if (!getRawSpriteNodeImage(node, *state.index, *state.atlas, spriteImg)) return ordered_json();

    double rawW = node->worldRenderWidth;
    if (rawW == 0.0) rawW = spriteImg.width != 0 ? static_cast<double>(spriteImg.width) : 1.0;
    double rawH = node->worldRenderHeight;
    if (rawH == 0.0) rawH = spriteImg.height != 0 ? static_cast<double>(spriteImg.height) : 1.0;
    const int targetW = std::max(1, pyRoundInt(rawW));
    const int targetH = std::max(1, pyRoundInt(rawH));

    const ordered_json& spriteNameNode = member(spriteInfo, "spriteName");
    const std::string spriteName = spriteNameNode.is_string() ? spriteNameNode.get<std::string>() : "";
    const std::string fallback = "node_" + std::to_string(node->idx);
    const std::string nameSeed = !spriteName.empty() ? spriteName : node->name;
    const std::string baseName = sanitizeFileBaseName(nameSeed.empty() ? fallback : nameSeed, fallback);

    const Image rendered = renderNineSlice(spriteImg, targetW, targetH, borderTop, borderBottom,
                                           borderLeft, borderRight);
    const ordered_json renderedFile = exportRenderedSliceAsset(rendered, baseName, targetW, targetH, state);
    if (renderedFile.is_null()) return ordered_json();

    ordered_json targetBox = ordered_json::object();
    targetBox["left"] = 0;
    targetBox["top"] = 0;
    targetBox["width"] = targetW;
    targetBox["height"] = targetH;
    ordered_json sourceSize = ordered_json::object();
    sourceSize["width"] = spriteImg.width;
    sourceSize["height"] = spriteImg.height;
    ordered_json renderedSize = ordered_json::object();
    renderedSize["width"] = renderedFile["width"];
    renderedSize["height"] = renderedFile["height"];
    ordered_json bordersOut = ordered_json::object();
    bordersOut["top"] = borderTop;
    bordersOut["bottom"] = borderBottom;
    bordersOut["left"] = borderLeft;
    bordersOut["right"] = borderRight;

    ordered_json out = ordered_json::object();
    out["mode"] = "nine";
    out["targetBox"] = std::move(targetBox);
    out["sourceSize"] = std::move(sourceSize);
    out["renderedSize"] = std::move(renderedSize);
    out["borders"] = std::move(bordersOut);
    out["renderedFile"] = renderedFile["file"];
    return out;
}

// ---------------- 完整节点收集（含导出字段） ----------------

ordered_json collectNodeInfo(Node* node, std::vector<int> pathIndices, int siblingIndex,
                             ExportState& state, double inheritedOpacity, bool parentVisible) {
    state.nodeCounter += 1;
    const bool localVisible = node->active;
    const bool effectiveVis = parentVisible && localVisible;
    const double localOpacity = std::max(0.0, std::min(255.0, node->opacity));
    const double effectiveOpacity = inheritedOpacity * (localOpacity / 255.0);
    const bool visibleInOutput = effectiveVis && effectiveOpacity > 0.5;

    ordered_json entry = sliceNodeEntry(node, pathIndices, siblingIndex,
                                        static_cast<double>(state.canvasH), state.index,
                                        "node_" + std::to_string(state.nodeCounter), visibleInOutput,
                                        localOpacity, effectiveOpacity);

    Comp* spriteComp = node->getEnabledComponent("cc.Sprite");
    if (spriteComp != nullptr) {
        ordered_json slice9 = collectSlice9Payload(node, state);
        if (slice9.is_object()) entry["slice9"] = std::move(slice9);

        if (hasMaskAncestor(node) && visibleInOutput) {
            appendWarning(state, "masked-sprite",
                          "Sprite exported without applying ancestor Mask clipping.", node,
                          pathIndices, true);
        }
        const SpriteExportResult exportResult = exportSpriteImage(node, state);
        if (exportResult.ok) {
            if (entry.contains("slice9") && entry["slice9"].is_object()) {
                entry["slice9"]["sourceFile"] = exportResult.exportFile;
                ordered_json rawSize = ordered_json::object();
                rawSize["width"] = exportResult.rawWidth;
                rawSize["height"] = exportResult.rawHeight;
                entry["sourceRawExportSize"] = std::move(rawSize);
                const std::string renderedFile = strOr(member(entry["slice9"], "renderedFile"), "");
                if (!renderedFile.empty()) {
                    entry["exportFile"] = renderedFile;
                    entry["isDeduped"] = false;
                    entry["rawExportSize"] = member(entry["slice9"], "renderedSize");
                } else {
                    entry["exportFile"] = exportResult.exportFile;
                    entry["isDeduped"] = exportResult.isDeduped;
                    if (!exportResult.reusedFrom.empty()) entry["reusedFrom"] = exportResult.reusedFrom;
                    entry["dedupeKey"] = exportResult.dedupeKey;
                    ordered_json rawSize2 = ordered_json::object();
                    rawSize2["width"] = exportResult.rawWidth;
                    rawSize2["height"] = exportResult.rawHeight;
                    entry["rawExportSize"] = std::move(rawSize2);
                }
            } else {
                entry["exportFile"] = exportResult.exportFile;
                entry["isDeduped"] = exportResult.isDeduped;
                if (!exportResult.reusedFrom.empty()) entry["reusedFrom"] = exportResult.reusedFrom;
                entry["dedupeKey"] = exportResult.dedupeKey;
                ordered_json rawSize = ordered_json::object();
                rawSize["width"] = exportResult.rawWidth;
                rawSize["height"] = exportResult.rawHeight;
                entry["rawExportSize"] = std::move(rawSize);
            }
        } else {
            entry["exportSkippedReason"] = exportResult.reason;
            appendWarning(state, "sprite-unresolved",
                          "Sprite frame could not be resolved for export.", node, pathIndices, true);
        }
    } else if (entry.contains("text")) {
        entry["exportSkippedReason"] = "text-metadata-only";
    } else if (!visibleInOutput) {
        entry["exportSkippedReason"] = "hidden";
    }

    ordered_json children = ordered_json::array();
    for (size_t childIndex = 0; childIndex < node->children.size(); childIndex++) {
        std::vector<int> childPath = pathIndices;
        childPath.push_back(static_cast<int>(childIndex));
        children.push_back(collectNodeInfo(node->children[childIndex], std::move(childPath),
                                           static_cast<int>(childIndex), state, effectiveOpacity,
                                           effectiveVis));
    }
    if (!children.empty()) entry["children"] = std::move(children);
    return entry;
}

// ---------------- 合成图 ----------------

bool renderComposite(Node* root, const std::string& outputPath, ExportState& state, std::string& err) {
    RenderOptions opt;
    opt.canvasWidth = state.canvasW;
    opt.canvasHeight = state.canvasH;
    opt.scale = 1.0;
    opt.showBackground = false;
    opt.showText = state.showText;
    opt.sprites = !state.noSprites;
    opt.textRasterBackend = state.textRasterBackend;
    opt.spriteSampler = state.spriteSampler;
    Image image;
    RenderStats stats;
    if (!renderPreview(root, *state.index, *state.atlas, opt, image, stats, err)) return false;
    return writePngRgba(outputPath, image, err);
}

// ---------------- stale 清理 ----------------

void collectReferencedExportFiles(const ordered_json& layers, std::set<std::string>& result) {
    for (const ordered_json& layer : layers) {
        const std::string exportFile = strOr(member(layer, "exportFile"), "");
        if (!exportFile.empty()) result.insert(exportFile);
        const ordered_json& slice9 = member(layer, "slice9");
        if (slice9.is_object()) {
            const std::string rendered = strOr(member(slice9, "renderedFile"), "");
            if (!rendered.empty()) result.insert(rendered);
            const std::string source = strOr(member(slice9, "sourceFile"), "");
            if (!source.empty()) result.insert(source);
            const ordered_json& pieces = member(slice9, "pieces");
            if (pieces.is_array()) {
                for (const ordered_json& piece : pieces) {
                    const std::string f = strOr(member(piece, "file"), "");
                    if (!f.empty()) result.insert(f);
                }
            }
        }
        const ordered_json& children = member(layer, "children");
        if (children.is_array()) collectReferencedExportFiles(children, result);
    }
}

bool endsWithPngLower(const std::string& name) {
    if (name.size() < 4) return false;
    std::string tail = name.substr(name.size() - 4);
    for (char& c : tail) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return tail == ".png";
}

void cleanupStalePngFiles(const std::string& outputDir, const std::set<std::string>& referenced) {
    const fs::path dir = P(outputDir);
    for (const std::string& name : listDirNames(dir)) {
        if (!endsWithPngLower(name)) continue;
        if (referenced.count(name)) continue;
        const fs::path p = dir / P(name);
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) fs::remove(p, ec);
    }
}

void cleanupStaleSlice9PngFiles(const std::string& outputDir, const std::set<std::string>& referenced) {
    const fs::path sliceDir = P(outputDir) / P("_slice9");
    if (!fs::is_directory(sliceDir)) return;
    for (const std::string& name : listDirNames(sliceDir)) {
        if (!endsWithPngLower(name)) continue;
        const std::string rel = "_slice9/" + name;
        if (referenced.count(rel)) continue;
        const fs::path p = sliceDir / P(name);
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) fs::remove(p, ec);
    }
}

// ---------------- node 导出（export_prefab_node_slices） ----------------

std::map<std::string, Node*> mapStaticNodesById(Node* root) {
    std::map<std::string, Node*> nodes;
    std::vector<Node*> stack;
    stack.push_back(root);
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        nodes[std::to_string(node->idx)] = node;
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) {
            stack.push_back(*it);
        }
    }
    return nodes;
}

std::vector<Node*> iterStaticSubtree(Node* node) {
    std::vector<Node*> out;
    std::vector<Node*> stack;
    stack.push_back(node);
    while (!stack.empty()) {
        Node* current = stack.back();
        stack.pop_back();
        out.push_back(current);
        for (auto it = current->children.rbegin(); it != current->children.rend(); ++it) {
            stack.push_back(*it);
        }
    }
    return out;
}

std::string nodeExportFileName(Node* node, const SpriteMeta& spriteInfo) {
    const std::string spriteName = basenameOf(spriteInfo.sprite);
    const std::string fallback = "node_" + std::to_string(node->idx) + ".png";
    std::string fileName = sanitizeFileBaseName(spriteName.empty() ? node->name : spriteName, fallback);
    const std::string ext = splitextExtOf(fileName);
    std::string extLower = ext;
    for (char& c : extLower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (extLower != ".png") {
        const std::string stem = splitextStemOf(fileName);
        fileName = stem.empty() ? fileName : stem;
        fileName += ".png";
    }
    return fileName;
}

int nodeSpriteType(const ordered_json& spriteData) {
    return intFieldOr(spriteData, "_type", "_N$type", 0);
}

void nodeSpriteBorders(const SpriteMeta& info, int& top, int& bottom, int& left, int& right) {
    // _to_int: max(0, int(round(float(value or 0))))
    top = std::max(0, pyRoundInt(info.borderTop));
    bottom = std::max(0, pyRoundInt(info.borderBottom));
    left = std::max(0, pyRoundInt(info.borderLeft));
    right = std::max(0, pyRoundInt(info.borderRight));
}

void nodeRenderTargetSize(Node* node, const Image& spriteImg, int& targetW, int& targetH) {
    double rawW = node->worldRenderWidth;
    if (rawW == 0.0) rawW = node->width;
    if (rawW == 0.0) rawW = spriteImg.width != 0 ? static_cast<double>(spriteImg.width) : 1.0;
    double rawH = node->worldRenderHeight;
    if (rawH == 0.0) rawH = node->height;
    if (rawH == 0.0) rawH = spriteImg.height != 0 ? static_cast<double>(spriteImg.height) : 1.0;
    targetW = std::max(1, pyRoundInt(rawW));
    targetH = std::max(1, pyRoundInt(rawH));
}

bool nodeIsStretched9Slice(Node* node, const SpriteMeta& spriteInfo, const ordered_json& spriteData,
                           const Image& spriteImg) {
    if (nodeSpriteType(spriteData) != 1) return false;
    int bt = 0, bb = 0, bl = 0, br = 0;
    nodeSpriteBorders(spriteInfo, bt, bb, bl, br);
    if (bt + bb + bl + br <= 0) return false;
    int targetW = 0, targetH = 0;
    nodeRenderTargetSize(node, spriteImg, targetW, targetH);
    return targetW != spriteImg.width || targetH != spriteImg.height;
}

struct NodeExportEntry {
    Node* node = nullptr;
    std::string file;
    Image image;
    bool hasImage = false;
};

std::vector<NodeExportEntry> collectNodeExportEntries(Node* target, const std::string& mode,
                                                      const AssetIndex& index, AtlasCache& atlas) {
    std::vector<NodeExportEntry> entries;
    for (Node* current : iterStaticSubtree(target)) {
        const ordered_json* spriteData = nullptr;
        const SpriteMeta* info = spriteMetaForNode(current, index, &spriteData);
        if (info == nullptr) continue;
        Image spriteImg;
        if (!atlas.getSpriteImage(*info, spriteImg)) continue;

        NodeExportEntry entry;
        entry.node = current;
        entry.file = nodeExportFileName(current, *info);
        entry.image = spriteImg;
        entry.hasImage = true;
        if (mode == "raw") {
            entries.push_back(std::move(entry));
            continue;
        }
        const ordered_json empty = ordered_json::object();
        const ordered_json& data = spriteData != nullptr ? *spriteData : empty;
        if (mode == "stretched_9slice" && nodeIsStretched9Slice(current, *info, data, spriteImg)) {
            int bt = 0, bb = 0, bl = 0, br = 0;
            nodeSpriteBorders(*info, bt, bb, bl, br);
            int targetW = 0, targetH = 0;
            nodeRenderTargetSize(current, spriteImg, targetW, targetH);
            entry.image = renderNineSlice(spriteImg, targetW, targetH, bt, bb, bl, br);
            entries.push_back(std::move(entry));
        }
    }
    return entries;
}

std::set<std::string> nodeExportUniqueFileNames(const std::vector<NodeExportEntry>& entries) {
    std::set<std::string> result;
    for (const NodeExportEntry& entry : entries) {
        if (!entry.file.empty()) result.insert(normcasePath(entry.file));
    }
    return result;
}

std::string nodeExportDirectoryName(Node* node, const std::string& nodeId, bool includeNodeId) {
    const std::string safeNode = sanitizeFileBaseName(node->name, "node_" + nodeId);
    if (!includeNodeId) return safeNode;
    const std::string safeId = sanitizeFileBaseName(nodeId, "node");
    return safeNode + "_" + safeId;
}

std::string resolveNodeExportOutputDir(const std::string& baseOutputDir, Node* node,
                                       const std::string& nodeId,
                                       const std::set<std::string>& uniqueFileNames) {
    if (uniqueFileNames.size() <= 1) return baseOutputDir;
    const fs::path base = P(baseOutputDir);
    fs::path nodeDir = base / P(nodeExportDirectoryName(node, nodeId, false));
    std::error_code ec;
    if (fs::exists(nodeDir, ec)) {
        nodeDir = base / P(nodeExportDirectoryName(node, nodeId, true));
    }
    return nodeDir.u8string();
}

void clearNodeExportOutputDir(const std::string& outputDir) {
    std::error_code ec;
    if (!fs::is_directory(P(outputDir), ec)) return;
    for (fs::directory_iterator it(outputDir, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        std::error_code ec2;
        if (fs::is_directory(it->path(), ec2)) fs::remove_all(it->path(), ec2);
        else fs::remove(it->path(), ec2);
    }
}

} // namespace

// ---------------- 入口：export_prefab_slices ----------------

ordered_json exportPrefabSlices(const SliceExportOptions& opt) {
    std::string err;
    // wireframe / 名字标签属 GUI 预览绘制，本实现未移植（不静默降级）
    if (opt.showWireframe || opt.showNames) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "show_wireframe / show_names 未移植（属 GUI 预览绘制）";
        return out;
    }
    const std::string prefabPath = absNativePath(opt.prefabPath);
    std::error_code ec;
    if (!fs::is_regular_file(P(prefabPath), ec)) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "File not found: " + prefabPath;
        return out;
    }
    const std::string outputDir = absNativePath(opt.outputDir);
    fs::create_directories(P(outputDir), ec);

    PrefabTree tree;
    if (!(opt.document ? parsePrefabTreeData(*opt.document, tree, err) : loadPrefabTree(u8path(prefabPath), tree, err))) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = err;
        return out;
    }
    PipelineOptions pipeline;
    pipeline.canvasW = static_cast<double>(opt.canvasW);
    pipeline.canvasH = static_cast<double>(opt.canvasH);
    pipeline.cocosCanvas = false;   // 与 slice_exporter.export_prefab_slices 一致
    preparePrefabLayout(tree, prefabPath, pipeline);

    const std::shared_ptr<const AssetIndex> indexRef = AssetIndex::forPrefab(prefabPath);
    const AssetIndex& index = *indexRef;
    AtlasCache atlas(index);

    ExportState state;
    state.outputDir = outputDir;
    state.canvasW = opt.canvasW;
    state.canvasH = opt.canvasH;
    state.showWireframe = opt.showWireframe;
    state.showNames = opt.showNames;
    state.showText = opt.showText;
    state.textRasterBackend = opt.textRasterBackend;
    state.spriteSampler = opt.spriteSampler;
    state.index = &index;
    state.atlas = &atlas;
    state.noSprites = opt.noSprites;

    const ordered_json rootLayer = collectNodeInfo(tree.root, {0}, 0, state, 255.0, true);

    const std::string compositeFileName = "_full_composite.png";
    const std::string warningsFileName = "warnings.json";
    const std::string manifestFileName = "manifest.json";
    const std::string compositePath = (P(outputDir) / P(compositeFileName)).u8string();
    if (!renderComposite(tree.root, compositePath, state, err)) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "合成图渲染失败: " + err;
        return out;
    }

    ordered_json generator = ordered_json::object();
    generator["name"] = "prefab_preview.slice_exporter";
    generator["dynamicWidgetsExpanded"] = false;
    generator["dedupedBy"] = "pixel-rgba-sha1";
    generator["spriteExportMode"] = "raw-sprite-frame";
    generator["figmaImportMode"] = "prefab";

    ordered_json document = ordered_json::object();
    document["name"] = basenameOf(prefabPath);
    document["baseName"] = splitextStemOf(basenameOf(prefabPath));
    document["path"] = prefabPath;
    document["width"] = opt.canvasW;
    document["height"] = opt.canvasH;
    document["type"] = "prefab";
    document["rootNode"] = tree.root != nullptr ? tree.root->name : "";

    ordered_json exports = ordered_json::object();
    exports["folderName"] = basenameOf(outputDir);
    exports["manifestFile"] = manifestFileName;
    exports["compositeFile"] = compositeFileName;
    exports["warningsFile"] = warningsFileName;
    exports["dedupedBy"] = "pixel-rgba-sha1";
    exports["uniqueFileCount"] = state.uniqueFiles;
    exports["duplicateReferenceCount"] = state.duplicateFiles;

    ordered_json layers = ordered_json::array();
    layers.push_back(rootLayer);
    ordered_json manifest = ordered_json::object();
    manifest["schemaVersion"] = 2;
    manifest["exportedAt"] = utcTimestamp();
    manifest["generator"] = std::move(generator);
    manifest["document"] = std::move(document);
    manifest["exports"] = std::move(exports);
    manifest["layers"] = std::move(layers);

    std::set<std::string> referenced;
    collectReferencedExportFiles(manifest["layers"], referenced);
    referenced.insert(compositeFileName);
    cleanupStalePngFiles(outputDir, referenced);
    cleanupStaleSlice9PngFiles(outputDir, referenced);

    if (!writeFileBin(u8path((P(outputDir) / P(manifestFileName)).u8string()),
                      manifest.dump(2, ' ', false), err)) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = err;
        return out;
    }
    ordered_json warningsDoc = ordered_json::object();
    warningsDoc["schemaVersion"] = 1;
    warningsDoc["generatedAt"] = utcTimestamp();
    warningsDoc["warnings"] = state.warnings;
    if (!writeFileBin(u8path((P(outputDir) / P(warningsFileName)).u8string()),
                      warningsDoc.dump(2, ' ', false), err)) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = err;
        return out;
    }

    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["output_dir"] = outputDir;
    out["manifest_path"] = (P(outputDir) / P(manifestFileName)).u8string();
    out["warnings_path"] = (P(outputDir) / P(warningsFileName)).u8string();
    out["composite_path"] = compositePath;
    out["unique_files"] = state.uniqueFiles;
    out["duplicate_files"] = state.duplicateFiles;
    return out;
}

// ---------------- 入口：export_prefab_node_slices ----------------

ordered_json exportPrefabNodeSlices(const SliceExportOptions& opt, const std::string& nodeId,
                                    const std::string& rawMode) {
    std::string mode = rawMode.empty() ? "raw" : rawMode;
    mode = pyStrip(mode);
    for (char& c : mode) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (mode != "raw" && mode != "stretched_9slice") {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "Unsupported node export mode: " + rawMode;
        return out;
    }

    std::string err;
    const std::string prefabPath = absNativePath(opt.prefabPath);
    std::error_code ec;
    if (!fs::is_regular_file(P(prefabPath), ec)) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "File not found: " + prefabPath;
        return out;
    }
    const std::string nodeIdText = pyStrip(nodeId);
    if (nodeIdText.empty()) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "Node id is empty";
        return out;
    }
    const std::string outputDir = absNativePath(opt.outputDir);

    PrefabTree tree;
    if (!(opt.document ? parsePrefabTreeData(*opt.document, tree, err) : loadPrefabTree(u8path(prefabPath), tree, err))) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = err;
        return out;
    }
    PipelineOptions pipeline;
    pipeline.canvasW = static_cast<double>(opt.canvasW);
    pipeline.canvasH = static_cast<double>(opt.canvasH);
    pipeline.cocosCanvas = false;
    preparePrefabLayout(tree, prefabPath, pipeline);

    const std::shared_ptr<const AssetIndex> indexRef = AssetIndex::forPrefab(prefabPath);
    const AssetIndex& index = *indexRef;
    AtlasCache atlas(index);

    std::map<std::string, Node*> nodesById = mapStaticNodesById(tree.root);
    auto found = nodesById.find(nodeIdText);
    if (found == nodesById.end()) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "Node not found: " + nodeIdText;
        return out;
    }
    Node* targetNode = found->second;

    std::vector<NodeExportEntry> entries = collectNodeExportEntries(targetNode, mode, index, atlas);
    if (entries.empty()) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = mode == "stretched_9slice" ? "节点不包含被拉伸的9宫图"
                                                  : "节点不包含可导出的图片";
        return out;
    }

    const std::string baseOutputDir = outputDir;
    const std::set<std::string> uniqueFileNames = nodeExportUniqueFileNames(entries);
    const std::string finalOutputDir =
        resolveNodeExportOutputDir(baseOutputDir, targetNode, nodeIdText, uniqueFileNames);
    fs::create_directories(P(finalOutputDir), ec);
    if (uniqueFileNames.size() > 1) clearNodeExportOutputDir(finalOutputDir);

    std::set<std::string> savedFiles;
    ordered_json outputFiles = ordered_json::array();
    for (const NodeExportEntry& entry : entries) {
        if (entry.file.empty() || !entry.hasImage) continue;
        const std::string exportPath =
            (P(finalOutputDir) / P(entry.file)).u8string();
        if (!writePngRgba(exportPath, entry.image, err)) continue;
        savedFiles.insert(normcasePath(exportPath));
        outputFiles.push_back(exportPath);
    }
    if (savedFiles.empty()) {
        ordered_json out = ordered_json::object();
        out["ok"] = false;
        out["error"] = "节点不包含可导出的图片";
        return out;
    }

    const int duplicateFiles =
        std::max<int>(0, static_cast<int>(entries.size()) - static_cast<int>(savedFiles.size()));
    ordered_json out = ordered_json::object();
    out["ok"] = true;
    out["output_dir"] = finalOutputDir;
    out["node_id"] = nodeIdText;
    out["node_name"] = targetNode->name;
    out["mode"] = mode;
    out["unique_files"] = static_cast<int>(savedFiles.size());
    out["duplicate_files"] = duplicateFiles;
    out["exported_files"] = static_cast<int>(savedFiles.size());
    out["output_files"] = std::move(outputFiles);
    return out;
}

} // namespace pr
