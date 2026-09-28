#pragma once
// win_process.h — Windows 子进程捕获（供 font_names / ocr 共用）
#include <string>

namespace pr {

#ifdef _WIN32
// UTF-8 → 宽字符
std::wstring utf8ToWide(const std::string& s);
#endif

// 运行命令行（UTF-8）并捕获 stdout+stderr，按 utf-8 errors="ignore" 解码；
// 超时或非 0 退出返回 false。
bool runCaptureCommand(const std::string& commandLineUtf8, int timeoutMs, std::string& out);

} // namespace pr