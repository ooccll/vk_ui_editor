#pragma once
#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "app_icon_resource.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <map>

namespace ui {
// 只在节点拖动期间接管原生光标，不修改第三方 ImGui 后端。
class NodeDragCursor {
public:
    ~NodeDragCursor() { for (const auto& entry : cursors_) DestroyCursor(entry.second); }
    void newFrame() const {
        auto& io = ImGui::GetIO();
        const auto flags = io.ConfigFlags;
        if (cursor_) io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        ImGui_ImplWin32_NewFrame();
        io.ConfigFlags = flags;
    }
    void update(bool dragging, float scale) {
        if (!dragging) { reset(); return; }
        const bool prohibited = ImGui::GetMouseCursor() == ImGuiMouseCursor_NotAllowed;
        size_ = std::clamp(int(std::lround(32 * scale)), 24, 128);
        auto& grab = cursors_[size_];
        if (!grab) grab = static_cast<HCURSOR>(LoadImageW(GetModuleHandleW(nullptr),
            MAKEINTRESOURCEW(IDC_NODE_GRAB), IMAGE_CURSOR, size_, size_, 0));
        cursor_ = prohibited ? LoadCursor(nullptr, IDC_NO) : grab;
        // 资源加载失败仍给出移动反馈；测试会单独检查 grabLoaded。
        if (!cursor_) cursor_ = LoadCursor(nullptr, IDC_SIZEALL);
        mode_ = prohibited ? "not-allowed" : "grab";
        SetCursor(cursor_);
    }
    bool handleMessage(UINT msg, LPARAM param) {
        if (msg == WM_KILLFOCUS || msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED || msg == WM_LBUTTONUP)
            reset();
        if (msg == WM_SETCURSOR && LOWORD(param) == HTCLIENT && cursor_) {
            SetCursor(cursor_);
            return true;
        }
        return false;
    }
    const char* mode() const { return mode_; }
    int size() const { return cursor_ ? size_ : 0; }
    bool grabLoaded() const { auto it = cursors_.find(size_); return it != cursors_.end() && it->second; }
    bool nativeApplied() const { return cursor_ && GetCursor() == cursor_; }

private:
    void reset() {
        if (!cursor_) return;
        cursor_ = nullptr;
        mode_ = "default";
        if (!ImGui::GetCurrentContext()) return;
        // 后端缓存的枚举可能未变，退出接管时须主动恢复当前控件的光标。
        if (ImGui::GetIO().MouseDrawCursor || ImGui::GetMouseCursor() == ImGuiMouseCursor_None) {
            SetCursor(nullptr); return;
        }
        LPCTSTR id = IDC_ARROW;
        switch (ImGui::GetMouseCursor()) {
        case ImGuiMouseCursor_TextInput: id = IDC_IBEAM; break;
        case ImGuiMouseCursor_ResizeAll: id = IDC_SIZEALL; break;
        case ImGuiMouseCursor_ResizeNS: id = IDC_SIZENS; break;
        case ImGuiMouseCursor_ResizeEW: id = IDC_SIZEWE; break;
        case ImGuiMouseCursor_ResizeNESW: id = IDC_SIZENESW; break;
        case ImGuiMouseCursor_ResizeNWSE: id = IDC_SIZENWSE; break;
        case ImGuiMouseCursor_Hand: id = IDC_HAND; break;
        case ImGuiMouseCursor_Wait: id = IDC_WAIT; break;
        case ImGuiMouseCursor_Progress: id = IDC_APPSTARTING; break;
        case ImGuiMouseCursor_NotAllowed: id = IDC_NO; break;
        default: break;
        }
        SetCursor(LoadCursor(nullptr, id));
    }
    std::map<int, HCURSOR> cursors_;
    HCURSOR cursor_ = nullptr;
    const char* mode_ = "default";
    int size_ = 0;
};
} // namespace ui
