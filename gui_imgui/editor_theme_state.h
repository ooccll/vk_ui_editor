#pragma once
#include "editor_common.h"

namespace editor {
// ---- 参考实现 gui.py 的配色（ttk clam 主题）----
namespace palette {
const ImU32 kWindowBg = IM_COL32(0x1e, 0x1e, 0x24, 0xff);   // 主底色
const ImU32 kPanelBg = IM_COL32(0x1a, 0x1a, 0x22, 0xff);    // 列表/树 底色
const ImU32 kFieldBg = IM_COL32(0x2b, 0x2b, 0x35, 0xff);    // 输入框/表头
const ImU32 kButton = IM_COL32(0x3a, 0x3a, 0x48, 0xff);
const ImU32 kButtonHover = IM_COL32(0x50, 0x50, 0x68, 0xff);
const ImU32 kCheckboxBg = IM_COL32(0x3a, 0x3a, 0x48, 0xff); // 未勾选方框
const ImU32 kAccent = IM_COL32(0x2a, 0x64, 0x96, 0xff);     // 强调/选中
const ImU32 kAccentHover = IM_COL32(0x35, 0x80, 0xb8, 0xff);
const ImU32 kText = IM_COL32(0xd4, 0xdc, 0xe8, 0xff);
const ImU32 kTextStrong = IM_COL32(0xe0, 0xe8, 0xf0, 0xff);
const ImU32 kTextDim = IM_COL32(0xa0, 0xb0, 0xc0, 0xff);
const ImU32 kTextFaint = IM_COL32(0x70, 0x88, 0x9c, 0xff);
const ImU32 kBorder = IM_COL32(0x2e, 0x2e, 0x3a, 0xff);
}

// ---------------- 字体 ----------------
// 图集基准字号（= 原 16px × 1.2，用户要求默认字大一点）：实际像素 = 它 × 界面缩放。
// 它不参与界面缩放，只是让各缩放档位下的字都大 20%（窗口与控件尺寸不受影响）。
const float kBaseFontPx = 16.0f * 1.2f;

// 用户微调倍数（Ctrl+`+` / Ctrl+`-`）
const float kUiScaleUserMin = 0.5f;

const float kUiScaleUserMax = 4.0f;

const float kUiScaleUserStep = 1.1f;

// ---------------- 默认窗口尺寸：让预览画布区 = 渲染画布大小 ----------------
// 渲染画布默认 1600x900（renderPrefab 的 po.canvasW/H）；运行时可从预览工具栏调整，
// 所以这里仍以默认尺寸计算启动窗口，实际预览尺寸由当前分页的临时设置决定。
// 窗口尺寸不再是「基准尺寸×缩放」，而是「目标画布区 + 界面占用×缩放」——这样在任意 DPI/缩放档
// 打开，画布区都 = 目标大小（屏幕放不下时由下面的工作区夹取收窄）。
// 注：适配窗口留 2% 边距（min(...)×0.98），故画布区取 1600/0.98=1634、900/0.98=920，适配缩放
// 即为 1.00——预览按原始像素显示（正好 1600x900），四周留约 2% 余量。
// kStageOverhead* 是 96 DPI 下「窗口客户区 → 画布区」除窗框外的占用合计（实测校准）：
//   宽度 = 左右面板各 300 + 两侧内边距/分隔条/间距；高度沿用原菜单栏/搜索行 + 画布工具条 + 底部预留。
//   搜索栏移入列表后保留默认窗口尺寸，原顶部搜索行释放的高度归预览区。
// 改了面板宽度、kFooterBaseH 或顶部行数后需要重新校准这两个值。
constexpr float kPreviewCanvasW = 1634.0f;

// ≈1600/0.98：适配留 2% 边距(×0.98)、画布区放大 2% 相抵，
constexpr float kPreviewCanvasH = 920.0f;

// ≈900/0.98  适配缩放落在 1.00（实测 1.0008），预览按原始像素显示
constexpr float kStageOverheadW = 648.0f;

constexpr float kStageOverheadH = 203.0f;

// 保留原默认窗口高度，移除信息行释放的高度归预览区
constexpr float kFrameEstimateW = 22.0f;

// 窗框估算；窗口已存在时用实测值（见 windowSizeForScale）
constexpr float kFrameEstimateH = 56.0f;
}
