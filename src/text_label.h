#pragma once
// text_label.h — Label 断行与尺寸测量（对应 label_wrap.py + label_texture.measure_label）
#include "font_resolve.h"
#include "vertical_label_layout.h"

#include <optional>

namespace pr {

struct DxFontSchemeStyle;
struct Node;

struct WrapLabelLayout {
    struct Line {
        std::string text;
        double x, y, width;
    };
    double width, height;
    std::vector<Line> lines;
};

struct WrapLabelMetrics {
    double lineHeight;
    std::function<double(const std::string&)> measure;
};

struct DxLabelEllipsis {
    std::string displayText;
    std::optional<std::string> tip;
};

// Width fitting preserves grapheme boundaries and measures the marker with the prefix.
std::optional<std::string> ellipsizeLabel(const std::string& text, double width, const std::string& marker,
                                         const std::function<double(const std::string&)>& measure);
const std::string* dxLabelFullTextTip(const Node& node);

// 与"某个字号下的某套字体表"绑定的测宽器（对应 Python 的 lambda s: text_advance(font, s)）
struct FontMeasure {
    const FontTables* tables = nullptr;
    double size = 0.0;
    double operator()(const std::string& text) const {
        return tables == nullptr ? 0.0 : textAdvance(*tables, size, text);
    }
};

// label_wrap.wrap_label_text
std::vector<std::string> wrapLabelText(const std::string& text, const FontMeasure& measure,
                                      double width);

// 阴影（对应 LabelLayout.shadow 元组）
struct LabelShadow {
    double dx = 2.0;
    double dy = 2.0;
    double blur = 2.0;
    int color[4] = {0, 0, 0, 255};
};

// 对应 label_texture.LabelLayout（字段一一对应）
struct LabelLayout {
    std::vector<std::string> lines;
    std::vector<double> widths;
    double fontSize = 0.0;     // 实际使用的字号
    double lineStep = 0.0;     // 行距步进（引擎按 |0 截断）
    double width = 0.0;        // 写入节点 contentSize 的宽
    double height = 0.0;
    double canvasWidth = 0.0;  // 画布（含 padding）
    double canvasHeight = 0.0;
    double paddingLeft = 0.0;
    double paddingTop = 0.0;
    double paddingRight = 0.0;
    double paddingBottom = 0.0;
    std::vector<std::pair<double, double>> positions;   // 每行 (x, baseline)
    double left = 0.0;         // 绘制偏移（-extra_x）
    double top = 0.0;          // 绘制偏移（height + extra_y - pixel_h）
    int flags = 0;             // _styleFlags
    double outlineWidth = 0.0;
    int outlineColor[4] = {0, 0, 0, 255};
    bool hasShadow = false;
    LabelShadow shadow;
    double underlineHeight = 0.0;
    // Vertical layouts use one draw run per code point. Columns use content-box coordinates.
    bool vertical = false;
    bool clipVerticalContent = false;
    std::vector<VerticalLabelColumn> verticalColumns;
    double verticalContentWidth = 0.0;
    double verticalContentHeight = 0.0;
    bool measured = false;     // false 表示无可用字体表
};

void applyWrapLabelLayout(LabelLayout& label, const WrapLabelLayout& wrap);

// 完整移植 label_texture.measure_label（含绘制所需的字段）。
// outlineData/shadowData 为对应组件数据；hasOutline/hasShadow 表示组件存在且启用。
LabelLayout measureLabel(const ordered_json& labelData, const ordered_json& outlineData,
                         bool hasOutline, const ordered_json& shadowData, bool hasShadow,
                         double nodeWidth, double nodeHeight, const FontTables* tables,
                         const DxFontSchemeStyle* scheme = nullptr, const std::string* displayText = nullptr);

} // namespace pr
