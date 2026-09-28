#pragma once
// font_tables.h — TTF/TTC 裸表测量（对应参考实现的 font_metrics.py）
//
// 测量模型是"无 hinting 的字面 advance"：hmtx 表按 cmap 取字形宽，
// scale = ppem / unitsPerEm，相邻字形 kern 用 kern 表（coverage 位 1）。
// 不使用 FreeType/Skia 的栅格化度量——它们的测量与引擎 canvas 不等价。
#include "render_cli.h"

namespace pr {

struct FontTables {
    std::map<uint32_t, uint16_t> cmap;    // 码点 → GID
    std::vector<uint16_t> advances;       // GID → advance（字体设计单位）
    std::map<uint64_t, int32_t> kern;     // (leftGID<<16)|rightGID → kern（设计单位）
    uint32_t unitsPerEm = 1000;
    bool valid = false;
};

// 解析 TTC/TTF 的 index 0；结果按绝对路径缓存。失败返回 nullptr（调用方须报告）
const FontTables* loadFontTables(const std::string& filePath);

// 无 hinting 的 advance（像素）；空文本为 0
double textAdvance(const FontTables& tables, double size, const std::string& utf8Text);

// 一个 grapheme 簇的绘制起点（对应 font_metrics.advances 的 placements 元素）
struct TextCluster {
    double offset = 0.0;
    std::string cluster;
};

// font_metrics.advances(font, text)[0]：每个簇的起点（像素，相对串首）。
// 参考实现的绘制是逐簇调用 ImageDraw.text，故绘制必须用同一套位次。
std::vector<TextCluster> textPlacements(const FontTables& tables, double size,
                                        const std::string& utf8Text);

// 文本中每个码点在该字体都有字形（换行/制表符豁免）
bool fontCoversText(const FontTables& tables, const std::string& utf8Text);

// JS toFixed(2) 的平局规则：精确 .xx5 远离零（floor(v*100+0.5)/100）
double roundHalfUp2(double value);

std::vector<uint32_t> utf8ToCodepoints(const std::string& text);
std::string codepointsToUtf8(const std::vector<uint32_t>& codepoints);
// graphemes 聚类：组合字符、变体选择符、ZWJ 及其后继并入前一簇
std::vector<std::string> graphemes(const std::string& text);

} // namespace pr