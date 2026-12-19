// screenshot_structure.cpp — 对应 screenshot_search 的结构推断、结构打分与总入口
#include "screenshot_structure.h"

#include "json_util.h"
#include "ocr.h"
#include "search_index.h"
#include "screenshot_text.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace pr {
namespace {

// ---- numpy float32 归约口径（见 doc/archive/STAGE2_screenshot_structure.md 的取证）----
// 1-D 连续：n<8 顺序累加；8..128 八路展开 + 树形合并；>128 在 n/2 向下取整到 8 的倍数处二分。
// 轴 0（跨行、内存上跨步）归约：顺序单累加器。
float npPairwise8(const float* a, size_t n) {
    if (n == 0) return 0.0f;
    if (n < 8) {
        float s = 0.0f;
        for (size_t i = 0; i < n; i++) s = s + a[i];
        return s;
    }
    if (n <= 128) {
        float r[8] = {a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]};
        size_t i = 8;
        const size_t stop = n - (n % 8);
        for (; i < stop; i += 8) {
            for (int k = 0; k < 8; k++) r[k] = r[k] + a[i + static_cast<size_t>(k)];
        }
        float res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; i++) res = res + a[i];
        return res;
    }
    size_t n2 = n / 2;
    n2 -= n2 % 8;
    return npPairwise8(a, n2) + npPairwise8(a + n2, n - n2);
}

float npMeanPw8(const std::vector<float>& a) {
    if (a.empty()) return 0.0f;
    return npPairwise8(a.data(), a.size()) / static_cast<float>(a.size());
}

float npVarPw8(const std::vector<float>& a) {
    if (a.empty()) return 0.0f;
    const float mean = npMeanPw8(a);
    std::vector<float> dev(a.size());
    for (size_t i = 0; i < a.size(); i++) {
        const float d = a[i] - mean;
        dev[i] = d * d;
    }
    return npPairwise8(dev.data(), dev.size()) / static_cast<float>(a.size());
}

// 轴 0（跨行）均值：顺序累加
float npMeanAxis0Sequential(const std::vector<float>& column) {
    float s = 0.0f;
    for (float v : column) s = s + v;
    return s / static_cast<float>(column.size());
}

double round3(double value) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f", value);
    return std::strtod(buf, nullptr);
}

double strToDouble(const ordered_json& v, double def) {
    if (v.is_number()) return v.get<double>();
    if (v.is_boolean()) return v.get<bool>() ? 1.0 : 0.0;
    return def;
}

std::vector<std::string> stringList(const ordered_json& node) {
    std::vector<std::string> out;
    if (node.is_array()) {
        for (const ordered_json& v : node) {
            if (v.is_string()) out.push_back(v.get<std::string>());
        }
    }
    return out;
}

std::set<std::string> stringSet(const ordered_json& node) {
    std::set<std::string> out;
    for (const std::string& s : stringList(node)) out.insert(s);
    return out;
}

const std::map<std::string, std::string>& keywordOverrideMap() {
    static const std::map<std::string, std::string> kMap = {
        {"panel", "panel"}, {"面板", "panel"},
        {"widget", "widget"}, {"子界面", "widget"},
        {"fullscreen", "fullscreen"}, {"全屏", "fullscreen"},
        {"popup", "popup"}, {"弹窗", "popup"},
        {"left side", "left_side"}, {"left_side", "left_side"}, {"左侧", "left_side"},
        {"right side", "right_side"}, {"right_side", "right_side"}, {"右侧", "right_side"},
        {"middle content", "middle_content"}, {"center content", "middle_content"},
        {"middle_content", "middle_content"}, {"中部内容", "middle_content"},
        {"left nav", "left_nav"}, {"left_nav", "left_nav"}, {"左导航", "left_nav"},
        {"detail", "right_detail"}, {"right_detail", "right_detail"}, {"右详情", "right_detail"},
        {"bottom nav", "bottom_nav"}, {"bottom_nav", "bottom_nav"}, {"底部导航", "bottom_nav"},
        {"tab", "tab"}, {"页签", "tab"},
        {"list", "list"}, {"列表", "list"},
        {"tableview", "tableview"}, {"lua table view", "tableview"}, {"luatableview", "tableview"},
        {"表格视图", "tableview"},
        {"scrollview", "scrollview"}, {"scroll view", "scrollview"}, {"滚动区", "scrollview"},
        {"toggle", "toggle"}, {"单选切换", "toggle"},
        {"editbox", "editbox"}, {"edit box", "editbox"}, {"输入框", "editbox"},
        {"tree", "tree"}, {"树状", "tree"},
        {"progress", "progress"}, {"进度", "progress"},
        {"slider", "slider"}, {"滑动条", "slider"},
        {"pageview", "pageview"}, {"page view", "pageview"}, {"翻页", "pageview"},
        {"mask", "mask"}, {"蒙版", "mask"}, {"遮罩", "mask"},
        {"content shell", "content_shell"}, {"contentshell", "content_shell"}, {"内容壳", "content_shell"},
        {"safe area", "safe_area"}, {"safearea", "safe_area"}, {"安全区", "safe_area"},
    };
    return kMap;
}

const std::set<std::string>& structureOverrideTags() {
    static const std::set<std::string> kTags = {
        "panel", "widget", "fullscreen", "popup", "left_side", "right_side", "middle_content",
        "left_nav", "right_detail", "bottom_nav", "tab", "list", "scrollview", "toggle",
        "editbox", "tree", "progress", "slider", "pageview", "mask", "tableview",
        "content_shell", "safe_area",
    };
    return kTags;
}

std::string lowerAsciiCopy(const std::string& s) {
    return asciiLower(s);
}

} // namespace

ContentMask makeContentMask(const Image& img) {
    ContentMask out;
    out.width = img.width;
    out.height = img.height;
    if (img.empty()) return out;
    out.values.assign(static_cast<size_t>(img.width) * img.height, 0);

    const int padH = std::max(1, std::min(img.height / 10, 16));
    const int padW = std::max(1, std::min(img.width / 10, 16));

    double sumR = 0.0, sumG = 0.0, sumB = 0.0;
    long long count = 0;
    // numpy 负索引切片在 pad 大于尺寸时夹到整幅（start 夹到 0）
    auto addBlock = [&](int y0, int y1, int x0, int x1) {
        y0 = std::max(0, y0);
        x0 = std::max(0, x0);
        y1 = std::min(img.height, y1);
        x1 = std::min(img.width, x1);
        for (int y = y0; y < y1; y++) {
            for (int x = x0; x < x1; x++) {
                const uint8_t* p = img.at(x, y);
                sumR += p[0];
                sumG += p[1];
                sumB += p[2];
                count++;
            }
        }
    };
    addBlock(0, padH, 0, padW);
    addBlock(0, padH, img.width - padW, img.width);
    addBlock(img.height - padH, img.height, 0, padW);
    addBlock(img.height - padH, img.height, img.width - padW, img.width);

    const double bgR = count > 0 ? sumR / count : 0.0;
    const double bgG = count > 0 ? sumG / count : 0.0;
    const double bgB = count > 0 ? sumB / count : 0.0;

    const Mask gray = toGrayL(img);
    int corners[4] = {gray.at(0, 0), gray.at(img.width - 1, 0), gray.at(0, img.height - 1),
                      gray.at(img.width - 1, img.height - 1)};
    std::sort(corners, corners + 4);
    // numpy.median（偶数个取中间两数平均，float64）→ int() 截断
    const double med = (static_cast<double>(corners[1]) + corners[2]) / 2.0;
    const int bgGray = static_cast<int>(med);

    bool alphaBelow250 = false;
    for (int i = 3; i < static_cast<int>(img.pixels.size()); i += 4) {
        if (img.pixels[i] < 250) { alphaBelow250 = true; break; }
    }

    for (int y = 0; y < img.height; y++) {
        for (int x = 0; x < img.width; x++) {
            const uint8_t* p = img.at(x, y);
            const double dr = static_cast<double>(p[0]) - bgR;
            const double dg = static_cast<double>(p[1]) - bgG;
            const double db = static_cast<double>(p[2]) - bgB;
            const double diff = std::sqrt(dr * dr + dg * dg + db * db);
            const int grayDiff = std::abs(static_cast<int>(gray.at(x, y)) - bgGray);
            bool m = (diff > 28.0) || (grayDiff > 18);
            if (alphaBelow250) m = m || (p[3] > 10);
            out.values[static_cast<size_t>(y) * img.width + x] = m ? 1 : 0;
        }
    }
    return out;
}

CroppedContent cropToContent(const Image& img) {
    CroppedContent result;
    result.image = img;
    if (img.empty()) return result;

    // alpha > 10 的外包盒（PIL point + getbbox）
    int bl = img.width, bt = img.height, br = -1, bb = -1;
    for (int y = 0; y < img.height; y++) {
        for (int x = 0; x < img.width; x++) {
            if (img.at(x, y)[3] <= 10) continue;
            if (x < bl) bl = x;
            if (x > br) br = x;
            if (y < bt) bt = y;
            if (y > bb) bb = y;
        }
    }
    Image rgba = img;
    if (br >= 0) rgba = cropImage(img, bl, bt, br + 1, bb + 1);

    ContentMask mask = makeContentMask(rgba);
    result.image = rgba;
    result.mask = mask;

    int minX = rgba.width, maxX = -1, minY = rgba.height, maxY = -1;
    for (int y = 0; y < mask.height; y++) {
        for (int x = 0; x < mask.width; x++) {
            if (!mask.values[static_cast<size_t>(y) * mask.width + x]) continue;
            if (x < minX) minX = x;
            if (x > maxX) maxX = x;
            if (y < minY) minY = y;
            if (y > maxY) maxY = y;
        }
    }
    if (maxX < 0) return result;

    const int x1 = std::max(0, minX - 4);
    const int y1 = std::max(0, minY - 4);
    const int x2 = std::min(rgba.width, maxX + 5);
    const int y2 = std::min(rgba.height, maxY + 5);

    Image cropped = cropImage(rgba, x1, y1, x2, y2);
    ContentMask croppedMask;
    croppedMask.width = x2 - x1;
    croppedMask.height = y2 - y1;
    croppedMask.values.assign(static_cast<size_t>(croppedMask.width) * croppedMask.height, 0);
    for (int y = 0; y < croppedMask.height; y++) {
        for (int x = 0; x < croppedMask.width; x++) {
            croppedMask.values[static_cast<size_t>(y) * croppedMask.width + x] =
                mask.values[static_cast<size_t>(y + y1) * mask.width + (x + x1)];
        }
    }

    const int minCropArea =
        std::max(64, static_cast<int>(static_cast<double>(rgba.width) * rgba.height * 0.02));
    if (cropped.width * cropped.height < minCropArea) return result;
    result.image = cropped;
    result.mask = croppedMask;
    return result;
}

std::pair<double, double> findProfilePeak(const std::vector<float>& profile, double startRatio,
                                          double endRatio) {
    std::vector<float> arr = profile;
    if (arr.size() < 8) return {0.0, 0.0};

    int start = static_cast<int>(arr.size() * startRatio);
    start = std::max(0, std::min(static_cast<int>(arr.size()) - 1, start));
    int end = static_cast<int>(arr.size() * endRatio);
    end = std::max(start + 1, std::min(static_cast<int>(arr.size()), end));
    if (end <= start) return {0.0, 0.0};

    int argMax = start;
    for (int i = start + 1; i < end; i++) {
        if (arr[i] > arr[argMax]) argMax = i;
    }
    const double peak = static_cast<double>(arr[argMax]);

    const float mean = npMeanPw8(arr);
    const float stddev = std::sqrt(npVarPw8(arr));
    const float baselineF = mean + stddev * 1.15f;
    const double baseline = static_cast<double>(baselineF);
    const double prominence = peak / std::max(baseline, 1e-6);
    const double ratio =
        static_cast<double>(argMax) / static_cast<double>(std::max<int>(static_cast<int>(arr.size()) - 1, 1));
    return {ratio, prominence};
}

ordered_json inferStructureFromImage(const Image& queryImage, const ordered_json& ocrSignature,
                                     const std::string& extraQuery) {
    const CroppedContent cropped = cropToContent(queryImage);
    const int cropW = cropped.image.width;
    const int cropH = cropped.image.height;
    const int origW = queryImage.width;
    const int origH = queryImage.height;
    const double cropArea = static_cast<double>(std::max(cropW * cropH, 1));
    const double origArea = static_cast<double>(std::max(origW * origH, 1));
    const double fillRatio = cropArea / origArea;
    const double aspect = static_cast<double>(cropW) / static_cast<double>(std::max(cropH, 1));

    // gray = convert("L").resize((96,96), BILINEAR) / 255.0（float32）
    const Mask gray96 = resizeL(toGrayL(cropped.image), 96, 96, 0);
    std::vector<float> gray(static_cast<size_t>(96) * 96, 0.0f);
    for (int y = 0; y < 96; y++) {
        for (int x = 0; x < 96; x++) {
            gray[static_cast<size_t>(y) * 96 + x] =
                static_cast<float>(gray96.at(x, y)) / 255.0f;
        }
    }

    // gx = |diff(gray, axis=1)|.mean(axis=0) → 95 个（跨 96 行、顺序累加）
    std::vector<float> gx(95, 0.0f);
    for (int j = 0; j < 95; j++) {
        std::vector<float> column(96);
        for (int i = 0; i < 96; i++) {
            const float d = gray[static_cast<size_t>(i) * 96 + (j + 1)]
                            - gray[static_cast<size_t>(i) * 96 + j];
            column[i] = std::fabs(d);
        }
        gx[j] = npMeanAxis0Sequential(column);
    }
    // gy = |diff(gray, axis=0)|.mean(axis=1) → 95 个（行内 96 个元素，pairwise8）
    std::vector<float> gy(95, 0.0f);
    for (int i = 0; i < 95; i++) {
        std::vector<float> row(96);
        for (int j = 0; j < 96; j++) {
            const float d = gray[static_cast<size_t>(i + 1) * 96 + j]
                            - gray[static_cast<size_t>(i) * 96 + j];
            row[j] = std::fabs(d);
        }
        gy[i] = npMeanPw8(row);
    }

    const auto left = findProfilePeak(gx, 0.10, 0.38);
    const auto right = findProfilePeak(gx, 0.62, 0.90);
    const auto bottom = findProfilePeak(gy, 0.62, 0.92);
    const auto top = findProfilePeak(gy, 0.08, 0.30);

    std::vector<std::string> termParts;
    const std::string compactText = strOr(member(ocrSignature, "compact_text"), "");
    if (!compactText.empty()) termParts.push_back(compactText);
    if (!extraQuery.empty()) termParts.push_back(extraQuery);
    std::string joined;
    for (size_t i = 0; i < termParts.size(); i++) {
        if (i > 0) joined += " ";
        joined += termParts[i];
    }
    const std::string textForTerms = normalizeOcrSpaces(joined);
    const std::vector<std::string> aliasTags = queryTagTerms(textForTerms);
    const std::string flatCjk = strOr(member(ocrSignature, "flat_cjk"), "");

    std::set<std::string> tags(aliasTags.begin(), aliasTags.end());
    if (fillRatio <= 0.82) tags.insert("popup");
    else if (fillRatio >= 0.93 && aspect >= 1.35) tags.insert("fullscreen");

    std::string queryType = "panel";
    if (cropArea <= 130000 && fillRatio <= 0.55) queryType = "widget";
    tags.insert(queryType);

    if (left.second >= 1.45 && left.first >= 0.12 && left.first <= 0.36) {
        tags.insert("left_side");
        tags.insert("left_nav");
    }
    if (right.second >= 1.45 && right.first >= 0.64 && right.first <= 0.90) {
        tags.insert("right_side");
        tags.insert("right_detail");
    }
    if (bottom.second >= 1.45 && bottom.first >= 0.65 && bottom.first <= 0.92) {
        tags.insert("bottom_nav");
    }
    if (top.second >= 1.35 && top.first >= 0.10 && top.first <= 0.28) tags.insert("tab");

    auto has = [](const std::string& hay, const char* needle) {
        return hay.find(needle) != std::string::npos;
    };
    if (has(flatCjk, "导航") || has(flatCjk, "左侧导航") || has(flatCjk, "左导航")) {
        tags.insert("left_side");
        tags.insert("left_nav");
    }
    if (has(flatCjk, "详情") || has(flatCjk, "右侧详情")) {
        tags.insert("right_side");
        tags.insert("right_detail");
    }
    if (has(flatCjk, "列表") || has(flatCjk, "清单")) tags.insert("list");
    int blueprintCount = 0;
    for (size_t pos = flatCjk.find("蓝图"); pos != std::string::npos; pos = flatCjk.find("蓝图", pos + 6)) {
        blueprintCount++;
    }
    if (blueprintCount >= 2 || has(flatCjk, "页签") || has(flatCjk, "标签")) {
        tags.insert("tab");
        tags.insert("toggle");
    }
    for (const char* kw : {"操作", "按钮", "前往", "确认", "取消", "保存", "应用"}) {
        if (has(flatCjk, kw)) { tags.insert("button"); break; }
    }
    for (const char* t : {"left_nav", "right_detail", "bottom_nav", "tab"}) {
        if (tags.count(t)) { tags.insert("content_shell"); break; }
    }

    ordered_json bandSplits = ordered_json::object();
    bandSplits["left"] = left.second >= 1.45 ? round3(left.first) : 0.0;
    bandSplits["right"] = right.second >= 1.45 ? round3(right.first) : 0.0;
    bandSplits["bottom"] = bottom.second >= 1.45 ? round3(bottom.first) : 0.0;
    bandSplits["top"] = top.second >= 1.35 ? round3(top.first) : 0.0;

    auto splitHint = [](double ratio, double strength) {
        ordered_json out = ordered_json::object();
        out["ratio"] = round3(ratio);
        out["strength"] = round3(strength);
        return out;
    };
    ordered_json splitHints = ordered_json::object();
    splitHints["left"] = splitHint(left.first, left.second);
    splitHints["right"] = splitHint(right.first, right.second);
    splitHints["bottom"] = splitHint(bottom.first, bottom.second);
    splitHints["top"] = splitHint(top.first, top.second);

    const std::string buttonZone =
        (tags.count("bottom_nav") && tags.count("button")) ? "bottom" : "";
    const std::string toggleZone =
        (tags.count("left_nav") && (tags.count("toggle") || tags.count("tab"))) ? "left" : "";
    const std::string scrollZone = tags.count("left_nav") ? "left" : "";

    ordered_json tagArray = ordered_json::array();
    for (const std::string& t : tags) tagArray.push_back(t);   // std::set → 已排序

    ordered_json cropSize = ordered_json::array();
    cropSize.push_back(cropW);
    cropSize.push_back(cropH);

    ordered_json out = ordered_json::object();
    out["type"] = queryType;
    out["tags"] = std::move(tagArray);
    out["aspect"] = aspect;
    out["fill_ratio"] = fillRatio;
    out["crop_size"] = std::move(cropSize);
    out["band_splits"] = std::move(bandSplits);
    out["button_zone"] = buttonZone;
    out["toggle_zone"] = toggleZone;
    out["scroll_zone"] = scrollZone;
    out["split_hints"] = std::move(splitHints);
    return out;
}

ordered_json applyStructureKeywordOverride(const ordered_json& structureSignature,
                                           const std::vector<std::string>& structureKeywords) {
    std::vector<std::string> keywords;
    for (const std::string& raw : structureKeywords) {
        std::string value = raw;
        size_t b = 0, e = value.size();
        auto isWS = [](unsigned char c) {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
        };
        while (b < e && isWS(static_cast<unsigned char>(value[b]))) b++;
        while (e > b && isWS(static_cast<unsigned char>(value[e - 1]))) e--;
        value = value.substr(b, e - b);
        if (!value.empty()) keywords.push_back(value);
    }
    if (keywords.empty()) return structureSignature;

    std::set<std::string> overrideTags;
    for (const std::string& value : keywords) {
        const auto& map = keywordOverrideMap();
        auto it = map.find(value);
        if (it == map.end()) it = map.find(lowerAsciiCopy(value));
        if (it != map.end()) overrideTags.insert(it->second);
    }
    if (overrideTags.empty()) return structureSignature;

    ordered_json signature = structureSignature;
    if (!signature.is_object()) signature = ordered_json::object();
    std::set<std::string> tags = stringSet(member(signature, "tags"));
    std::set<std::string> preserved;
    for (const std::string& tag : tags) {
        if (!structureOverrideTags().count(tag)) preserved.insert(tag);
    }
    tags = preserved;
    for (const std::string& t : overrideTags) tags.insert(t);

    if (overrideTags.count("panel") && !overrideTags.count("widget")) {
        signature["type"] = "panel";
        tags.erase("widget");
    } else if (overrideTags.count("widget") && !overrideTags.count("panel")) {
        signature["type"] = "widget";
        tags.erase("panel");
        tags.erase("popup");
        tags.erase("fullscreen");
    } else {
        const std::string currentType = strOr(member(signature, "type"), "");
        if (currentType == "panel" || currentType == "widget") {
            tags.insert(currentType);
            if (currentType == "panel") tags.erase("widget");
            else tags.erase("panel");
        }
    }

    if (overrideTags.count("popup") && !overrideTags.count("fullscreen")) tags.erase("fullscreen");
    else if (overrideTags.count("fullscreen") && !overrideTags.count("popup")) tags.erase("popup");
    if (overrideTags.count("left_side") && !overrideTags.count("right_side")) tags.erase("right_side");
    else if (overrideTags.count("right_side") && !overrideTags.count("left_side")) tags.erase("left_side");
    if (overrideTags.count("left_nav") && !overrideTags.count("right_detail")) tags.erase("right_detail");
    else if (overrideTags.count("right_detail") && !overrideTags.count("left_nav")) tags.erase("left_nav");

    std::string buttonZone = strOr(member(signature, "button_zone"), "");
    const bool hasLeftSide = tags.count("left_nav") || tags.count("left_side");
    const bool hasRightSide = tags.count("right_detail") || tags.count("right_side");
    if (buttonZone == "bottom" && !tags.count("bottom_nav")) buttonZone = "";
    else if (buttonZone == "left" && !hasLeftSide) buttonZone = "";
    else if (buttonZone == "right" && !hasRightSide) buttonZone = "";

    std::string toggleZone = strOr(member(signature, "toggle_zone"), "");
    if (!(tags.count("toggle") || tags.count("tab"))) toggleZone = "";
    else if (toggleZone == "left" && !tags.count("left_nav")) toggleZone = "";

    std::string scrollZone = strOr(member(signature, "scroll_zone"), "");
    if (scrollZone == "left" && !tags.count("left_nav")) scrollZone = "";
    else if (scrollZone == "right" && !tags.count("right_detail")) scrollZone = "";

    ordered_json tagArray = ordered_json::array();
    for (const std::string& t : tags) tagArray.push_back(t);
    ordered_json manualTags = ordered_json::array();
    for (const std::string& t : overrideTags) manualTags.push_back(t);
    signature["tags"] = std::move(tagArray);
    signature["button_zone"] = buttonZone;
    signature["toggle_zone"] = toggleZone;
    signature["scroll_zone"] = scrollZone;
    signature["manual_structure_tags"] = std::move(manualTags);
    return signature;
}

std::pair<double, std::vector<std::string>> scoreStructureSignatureAgainstItem(
    const ordered_json& structureSignature, const ordered_json& item) {
    const std::set<std::string> itemTags = stringSet(member(item, "tags"));
    const std::string itemKind = strOr(member(item, "prefab_kind"), strOr(member(item, "type"), ""));
    const ordered_json& compCounts = member(item, "component_counts");
    const ordered_json& itemSize = member(item, "size");
    const ordered_json& fingerprint = member(item, "structure_fingerprint");
    const ordered_json& itemBands = member(fingerprint, "bands");

    double score = 0.0;
    std::vector<std::string> reasons;

    const std::string queryType = strOr(member(structureSignature, "type"), "");
    if (!queryType.empty() && queryType == itemKind) {
        score += 24.0;
        reasons.push_back("type:" + queryType);
    }

    static const std::map<std::string, double> kTagWeights = {
        {"popup", 18.0}, {"fullscreen", 18.0}, {"left_nav", 18.0}, {"right_detail", 16.0},
        {"middle_content", 12.0}, {"left_side", 12.0}, {"right_side", 12.0}, {"bottom_nav", 12.0},
        {"tab", 10.0}, {"toggle", 10.0}, {"list", 10.0}, {"scrollview", 8.0}, {"mask", 8.0},
        {"tableview", 10.0}, {"button", 8.0}, {"content_shell", 8.0}, {"panel", 10.0},
        {"widget", 10.0},
    };
    const std::vector<std::string> queryTags = stringList(member(structureSignature, "tags"));
    const std::set<std::string> queryTagSet(queryTags.begin(), queryTags.end());
    for (const std::string& tag : queryTags) {
        if (itemTags.count(tag)) {
            auto it = kTagWeights.find(tag);
            score += it != kTagWeights.end() ? it->second : 6.0;
            if (reasons.size() < 6) reasons.push_back("tag:" + tag);
        }
    }

    auto compCount = [&](const char* key) -> int {
        return intOr(member(compCounts, key), 0);
    };
    if (queryTagSet.count("left_nav")) {
        if (itemTags.count("toggle") || compCount("cc.Toggle") > 0) {
            score += 8.0;
            reasons.push_back("left_nav:toggle");
        }
        if (itemTags.count("scrollview") || compCount("cc.ScrollView") > 0) {
            score += 6.0;
            reasons.push_back("left_nav:scroll");
        }
    }
    if (queryTagSet.count("bottom_nav")) {
        const int buttonCount = compCount("cc.Button");
        if (buttonCount >= 2) {
            score += std::min(8.0, static_cast<double>(buttonCount));
            reasons.push_back("bottom:buttons");
        }
    }

    const ordered_json& queryBandSplits = member(structureSignature, "band_splits");
    static const char* kZones[4] = {"left", "right", "bottom", "top"};
    static const char* kRequiredTags[4] = {"left_nav", "right_detail", "bottom_nav", "tab"};
    for (int i = 0; i < 4; i++) {
        const std::string zone = kZones[i];
        const std::string requiredTag = kRequiredTags[i];
        const bool queryHasZone = queryTagSet.count(requiredTag) > 0;
        const ordered_json& itemBand = member(itemBands, zone.c_str());
        const bool itemHasZone = truthy(member(itemBand, "present"));
        if (queryHasZone && itemHasZone) {
            score += 12.0;
            reasons.push_back("band:" + zone);
            const double querySplit = strToDouble(member(queryBandSplits, zone.c_str()), 0.0);
            const double itemSplit = strToDouble(member(itemBand, "split_ratio"), 0.0);
            if (querySplit > 0.0 && itemSplit > 0.0) {
                const double closeness = std::max(0.0, 1.0 - std::fabs(querySplit - itemSplit) / 0.18);
                if (closeness > 0.0) {
                    score += closeness * 10.0;
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "%.2f", closeness);
                    reasons.push_back(zone + "_split:" + buf);
                }
            }
        } else if (queryHasZone && !itemHasZone) {
            score -= 8.0;
            reasons.push_back("miss_band:" + zone);
        }
    }

    const std::string queryButtonZone = strOr(member(structureSignature, "button_zone"), "");
    const std::string fpButtonZone = strOr(member(fingerprint, "button_zone"), "");
    if (!queryButtonZone.empty() && queryButtonZone == fpButtonZone) {
        score += 8.0;
        reasons.push_back("button_zone:" + queryButtonZone);
    } else if (!queryButtonZone.empty() && !fpButtonZone.empty()) {
        score -= 4.0;
    }

    const std::string queryToggleZone = strOr(member(structureSignature, "toggle_zone"), "");
    const std::string fpToggleZone = strOr(member(fingerprint, "toggle_zone"), "");
    if (!queryToggleZone.empty() && queryToggleZone == fpToggleZone) {
        score += 8.0;
        reasons.push_back("toggle_zone:" + queryToggleZone);
    } else if (!queryToggleZone.empty() && !fpToggleZone.empty()) {
        score -= 4.0;
    }

    const std::string queryScrollZone = strOr(member(structureSignature, "scroll_zone"), "");
    const std::string fpScrollZone = strOr(member(fingerprint, "scroll_zone"), "");
    if (!queryScrollZone.empty() && queryScrollZone == fpScrollZone) {
        score += 6.0;
        reasons.push_back("scroll_zone:" + queryScrollZone);
    } else if (!queryScrollZone.empty() && !fpScrollZone.empty()) {
        score -= 3.0;
    }

    if (queryTagSet.count("content_shell") && truthy(member(fingerprint, "center_content"))) {
        score += 6.0;
        reasons.push_back("center_content");
    }

    double itemAspect = 0.0;
    if (itemSize.is_array() && itemSize.size() >= 2) {
        const double w = strToDouble(itemSize[0], 0.0);
        double h = strToDouble(itemSize[1], 0.0);
        if (h < 1.0) h = 1.0;
        itemAspect = w / h;
    }
    const double queryAspect = strToDouble(member(structureSignature, "aspect"), 0.0);
    if (queryAspect > 0.0 && itemAspect > 0.0) {
        const double aspectScore = std::min(queryAspect, itemAspect) / std::max(queryAspect, itemAspect);
        if (aspectScore >= 0.92) {
            score += 8.0;
            reasons.push_back("aspect:close");
        } else if (aspectScore >= 0.80) {
            score += 4.0;
            reasons.push_back("aspect:near");
        }
    }

    if (reasons.size() > 10) reasons.resize(10);
    return {score, reasons};
}

bool searchPrefabsByImage(const std::string& imagePath, const ordered_json& indexData, int limit,
                          const std::string& extraQuery,
                          const std::vector<std::string>& structureKeywords, ordered_json& results,
                          ordered_json& meta, std::string& err) {
    std::error_code ec;
    if (imagePath.empty() || !fs::is_regular_file(u8path(imagePath), ec)) {
        err = "Image file not found: " + imagePath;
        return false;
    }
    Image queryImage;
    std::string decodeErr;
    if (!decodePng(imagePath, queryImage, decodeErr)) {
        err = "图片解码失败（需要 PNG）: " + decodeErr;
        return false;
    }

    std::string ocrErr;
    const std::string rawOcrText = extractOcrText(imagePath, ocrErr);
    const ordered_json ocrSignature = buildOcrSignature(rawOcrText, extraQuery);
    ordered_json structureSignature = inferStructureFromImage(queryImage, ocrSignature, extraQuery);
    structureSignature = applyStructureKeywordOverride(structureSignature, structureKeywords);

    const std::vector<std::string> structureTerms = makeStructureTerms(stringList(member(structureSignature, "tags")));

    std::vector<std::string> combinedParts;
    if (!extraQuery.empty()) combinedParts.push_back(extraQuery);
    std::vector<std::string> termsHead;
    for (size_t i = 0; i < structureTerms.size() && i < 8; i++) termsHead.push_back(structureTerms[i]);
    std::string termsJoined;
    for (size_t i = 0; i < termsHead.size(); i++) {
        if (i > 0) termsJoined += " ";
        termsJoined += termsHead[i];
    }
    if (!termsJoined.empty()) combinedParts.push_back(termsJoined);
    const std::string compactText = strOr(member(ocrSignature, "compact_text"), "");
    if (!compactText.empty()) combinedParts.push_back(compactText);
    std::string combinedJoined;
    for (size_t i = 0; i < combinedParts.size(); i++) {
        if (i > 0) combinedJoined += " ";
        combinedJoined += combinedParts[i];
    }
    const std::string combinedQuery = normalizeOcrSpaces(combinedJoined);

    struct RawScore {
        ordered_json item;
        double structureScore = 0.0;
        std::vector<std::string> structureReasons;
        double textScore = 0.0;
        std::vector<std::string> textReasons;
    };
    std::vector<RawScore> rawScores;
    const ordered_json& items = member(indexData, "items");
    if (items.is_array()) {
        for (const ordered_json& item : items) {
            RawScore s;
            const auto st = scoreStructureSignatureAgainstItem(structureSignature, item);
            const auto tx = scoreTextSignatureAgainstItem(ocrSignature, extraQuery, item);
            s.structureScore = st.first;
            s.structureReasons = st.second;
            s.textScore = tx.first;
            s.textReasons = tx.second;
            if (s.structureScore <= 0.0 && s.textScore <= 0.0) continue;
            s.item = item;
            rawScores.push_back(std::move(s));
        }
    }

    double maxStructure = 0.0;
    double maxText = 0.0;
    for (const RawScore& s : rawScores) {
        maxStructure = std::max(maxStructure, s.structureScore);
        maxText = std::max(maxText, s.textScore);
    }

    struct Scored {
        ordered_json result;
        double scoreFloat = 0.0;
        std::string bucket;
        std::string relPath;
    };
    std::vector<Scored> scored;
    const std::string structureTagsJoined = [&]() {
        std::string out;
        for (const std::string& t : stringList(member(structureSignature, "tags"))) {
            if (!out.empty()) out += ",";
            out += t;
        }
        return out;
    }();
    (void)structureTagsJoined;

    for (const RawScore& s : rawScores) {
        const double structureNorm = maxStructure > 0 ? (s.structureScore / maxStructure) : 0.0;
        const double textNorm = maxText > 0 ? (s.textScore / maxText) : 0.0;
        double finalScore = 72.0 * structureNorm + 28.0 * textNorm;
        if (s.structureScore > 0.0 && s.textScore > 0.0) finalScore += 6.0;
        else if (s.structureScore <= 0.0 && s.textScore > 0.0) finalScore *= 0.65;

        std::vector<std::string> reasons;
        for (size_t i = 0; i < s.structureReasons.size() && i < 5; i++) reasons.push_back(s.structureReasons[i]);
        for (size_t i = 0; i < s.textReasons.size() && i < 5; i++) reasons.push_back(s.textReasons[i]);
        if (!compactText.empty()) {
            std::string head = compactText;
            // compact_ocr[:20]（按码点截断）
            size_t cps = 0, idx = 0;
            while (idx < head.size() && cps < 20) {
                const unsigned char c = static_cast<unsigned char>(head[idx]);
                size_t len = 1;
                if (c >= 0xF0) len = 4;
                else if (c >= 0xE0) len = 3;
                else if (c >= 0xC0) len = 2;
                if (idx + len > head.size()) len = 1;
                idx += len;
                cps++;
            }
            reasons.push_back("ocr:" + head.substr(0, idx));
        }
        std::vector<std::string> uniqueReasons = uniquePreserveOrder(reasons);
        if (uniqueReasons.size() > 10) uniqueReasons.resize(10);

        ordered_json result = s.item;
        result["score"] = static_cast<int>(std::nearbyint(finalScore));
        const double scoreFloat = round3(finalScore);
        result["score_float"] = scoreFloat;
        result["preview_path"] = "";
        ordered_json reasonArray = ordered_json::array();
        for (const std::string& r : uniqueReasons) reasonArray.push_back(r);
        result["reasons"] = std::move(reasonArray);

        Scored entry;
        entry.scoreFloat = scoreFloat;
        entry.bucket = strOr(member(s.item, "bucket"), "");
        entry.relPath = strOr(member(s.item, "rel_path"), "");
        entry.result = std::move(result);
        scored.push_back(std::move(entry));
    }

    std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) {
        if (a.scoreFloat != b.scoreFloat) return a.scoreFloat > b.scoreFloat;
        if (a.bucket != b.bucket) return a.bucket < b.bucket;
        return a.relPath < b.relPath;
    });

    results = ordered_json::array();
    const int count = limit >= 0 ? std::min<int>(limit, static_cast<int>(scored.size()))
                                 : static_cast<int>(scored.size());
    for (int i = 0; i < count; i++) results.push_back(scored[i].result);

    const ordered_json& allItems = member(indexData, "items");
    const int itemCount = allItems.is_array() ? static_cast<int>(allItems.size()) : 0;

    ordered_json tagsArray = ordered_json::array();
    for (const std::string& t : stringList(member(structureSignature, "tags"))) tagsArray.push_back(t);
    ordered_json manualArray = ordered_json::array();
    for (const std::string& t : stringList(member(structureSignature, "manual_structure_tags"))) {
        manualArray.push_back(t);
    }

    meta = ordered_json::object();
    meta["ocr_text"] = !compactText.empty() ? compactText : rawOcrText;
    meta["combined_query"] = combinedQuery;
    meta["usable_preview_count"] = itemCount;
    meta["candidate_count"] = static_cast<int>(scored.size());
    meta["search_mode"] = "index_only";
    meta["structure_tags"] = std::move(tagsArray);
    meta["manual_structure_tags"] = std::move(manualArray);
    meta["fill_ratio"] = round3(strToDouble(member(structureSignature, "fill_ratio"), 0.0));
    return true;
}

} // namespace pr