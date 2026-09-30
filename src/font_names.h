#pragma once
// font_names.h — 字体显示名（对应 slice_exporter._resolve_font_display_names）
//
// 参考实现以 PowerShell + WPF GlyphTypeface 读取 englishName / localizedName；
// 本实现按同等命令由 CreateProcess 调用，并保持同样的失败语义（超时/非 0/空输出 → 空结果）。
#include "prefab_cli.h"

namespace pr {

struct FontDisplayNames {
    std::string englishName;
    std::string localizedName;
    std::string postScriptName;
};

// font_path 为空、扩展名不在 ttf/otf/ttc/otc 内、或 PowerShell 失败时返回空结果。
// 结果按 normcase(abspath(font_path)) 缓存（与参考实现的 _FONT_NAME_CACHE 同语义）。
//
// 明示差异：参考实现未设置 PowerShell 输出编码，其 stdout 字节随宿主控制台代码页漂移
// （控制台非 UTF-8 时 Python 按 utf-8 解码会得到乱码）；本实现显式要求子进程以 UTF-8
// 输出，故在代码页非 UTF-8 的环境下可能比参考实现**更正确**（拿到真实字体名）。
FontDisplayNames resolveFontDisplayNames(const std::string& fontPath);

// 同上；queried 非空时回填「这次是否真的起了 PowerShell 查询」（缓存命中则为 false）。
FontDisplayNames resolveFontDisplayNames(const std::string& fontPath, bool* queried);

// 预热一批字体的显示名：已缓存/已落盘的直接跳过，其余逐个查询并落盘。
// 返回本次真正发起查询的个数。串行执行——每次查询都要起一个 PowerShell 进程，
// 并发开多个只会互相抢资源；调用方通常把它放到后台线程里跑。
size_t warmFontDisplayNames(const std::vector<std::string>& fontPaths);

} // namespace pr