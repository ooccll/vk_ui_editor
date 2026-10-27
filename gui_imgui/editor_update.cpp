#include "editor_context.h"
#include "editor_update.h"
#include "editor_test_driver.h"
#include "app_version.h"

namespace editor {
void drawUpdateMenu(Application& app, WorkspaceState& st) {
    auto& u = app.updater;
    if (!u.available && !u.errorVisible) return;
    const auto total = u.available ? u.available->size : 0;
    const auto percent = total ? std::min<uint64_t>(100, u.received.load() * 100 / total) : 0;
    std::string label = "更新";
    if (u.downloading) label += " " + std::to_string(percent) + "%";
    label += "###menu-update";
    ImGui::PushStyleColor(ImGuiCol_Text,ImVec4(1.0f,0.78f,0.30f,1.0f));
    bool open = ImGui::BeginMenu(label.c_str());
    recordUiControl(st,"menu-update");
    ImGui::PopStyleColor();
    if (!open) return;
    if (u.downloading) {
        auto cancel = "取消下载（" + std::to_string(percent) + "%）";
        if (ImGui::MenuItem(cancel.c_str())) {
            u.cancel = true;
#ifdef EDITOR_ENABLE_GUI_TESTS
            if (u.simulated) { u.busy = u.downloading = false; u.status = "下载已取消"; }
#endif
        }
        recordUiControl(st,"update-cancel");
    } else {
        if (ImGui::MenuItem("更新至最新版本",nullptr,false,u.available.has_value() && !u.busy && !u.installPending)) u.download();
        recordUiControl(st,"update-install");
    }
    const float contentWidth = std::max(120.0f, std::min(480.0f*app.theme.scale,ImGui::GetIO().DisplaySize.x-60.0f));
    bool notes = ImGui::BeginMenu("更新说明",u.available.has_value());
    recordUiControl(st,"update-notes");
    if (notes) {
        ImGui::Text("当前版本：%s",VK_EDITOR_VERSION);
        ImGui::Text("最新版本：%s",u.available->version.c_str());
        ImGui::Separator();
        const float height = std::max(70.0f,std::min(300.0f*app.theme.scale,ImGui::GetIO().DisplaySize.y-150.0f));
        ImGui::BeginChild("update-notes-content",ImVec2(contentWidth,height));
        ImGui::PushTextWrapPos(0);
        const auto displayNotes = u.available->notesSince(VK_EDITOR_VERSION);
        ImGui::TextUnformatted(displayNotes.c_str());
        recordUiControl(st,"update-notes-content");
        ImGui::PopTextWrapPos(); ImGui::EndChild(); recordUiControl(st,"update-notes-scroll"); ImGui::EndMenu();
    }
    const bool availableStatus = u.available && u.status == "可更新至 " + u.available->version;
    if (!u.status.empty() && !availableStatus) {
        ImGui::Separator(); ImGui::PushTextWrapPos(ImGui::GetCursorPosX()+contentWidth);
        ImGui::TextUnformatted(u.status.c_str()); ImGui::PopTextWrapPos();
    }
    ImGui::EndMenu();
}
}
