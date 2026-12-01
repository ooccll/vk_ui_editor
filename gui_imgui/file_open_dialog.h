#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <filesystem>

namespace editor {
std::filesystem::path pickOpenFileDialog(HWND owner, const wchar_t* title, std::filesystem::path initialDir,
                                        const COMDLG_FILTERSPEC* filters, UINT filterCount);
}
