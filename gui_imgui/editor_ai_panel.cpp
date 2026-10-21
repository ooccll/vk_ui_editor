#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_persistence.h"
#include "editor_test_driver.h"
#include "editor_ai_controller.h"
#include "editor_ai_panel.h"
#include "editor_preview.h"
#include "editor_ai_context_usage.h"
#include <fstream>

namespace editor {

static int aiResizeText(ImGuiInputTextCallbackData* data);
static bool aiTextField(const char* label, std::string& text);
static float aiMenuButtonWidth(const char* label);
static bool aiMenuButton(const std::string& label, const char* id, float width = 0);
static std::string aiAllText(const AiConversation& conversation);
static void aiSelectableMessage(Application& app, WorkspaceState& st, AiMessage& message, AiConversation& conversation, bool addSpacing = true);
static void aiDrawHumanInteraction(Application& app, WorkspaceState& st, AiConversation& conversation);
static void aiScanSkills(Application& app);
static std::string aiSkillName(Application& app, const std::string& path);
static void aiDrawSkillMenu(Application& app, WorkspaceState& st, AiConversation& conversation);
static void aiDrawModelMenu(Application& app, WorkspaceState& st, const ImVec2* restorePosition);
static void aiReleaseAttachmentPreview(Application& app);

static std::string aiAttachmentMime(const std::string& path) {
    auto ext = u8path(path).extension().u8string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (ext == ".png") return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".webp") return "image/webp";
    if (ext == ".gif") return "image/gif";
    if (ext == ".bmp") return "image/bmp";
    return "application/octet-stream";
}

static void aiAppendFileAttachment(AiConversation& conversation, const std::string& path) {
    if (path.empty() || conversation.draftAttachments.size() >= 16) return;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(u8path(path), ec)) return;
    for (const auto& item : conversation.draftAttachments) if (item.path == path) return;
    AiAttachment attachment;
    attachment.id = conversation.nextAttachment++;
    attachment.path = path; attachment.name = u8path(path).filename().u8string();
    attachment.mime = aiAttachmentMime(path); attachment.image = attachment.mime.rfind("image/", 0) == 0;
    if (attachment.image) {
        pr::Image image; std::string error;
        if (pr::decodeImage(path, image, error) && !image.empty()) {
            attachment.width = image.width; attachment.height = image.height;
            const float scale = std::min(1.0f, std::min(112.0f / std::max(1, image.width), 78.0f / std::max(1, image.height)));
            const pr::Image thumbnail = scale < 0.999f
                ? pr::resizeBilinear(image, std::max(1, int(std::round(image.width * scale))), std::max(1, int(std::round(image.height * scale))))
                : image;
            std::string thumbnailPng;
            if (pr::encodePngRgba(thumbnail, thumbnailPng, error)) {
                attachment.thumbnailData.assign(thumbnailPng.begin(), thumbnailPng.end());
                attachment.thumbnailWidth = thumbnail.width; attachment.thumbnailHeight = thumbnail.height;
            }
        }
    }
    conversation.draftAttachments.push_back(std::move(attachment));
}

static bool aiAppendImageAttachment(AiConversation& conversation, const pr::Image& image, const std::string& name) {
    if (image.empty() || conversation.draftAttachments.size() >= 16) return false;
    std::string png, error;
    if (!pr::encodePngRgba(image, png, error)) return false;
    AiAttachment attachment;
    attachment.id = conversation.nextAttachment++; attachment.name = name; attachment.mime = "image/png";
    attachment.data.assign(png.begin(), png.end()); attachment.width = image.width; attachment.height = image.height; attachment.image = true;
    const float scale = std::min(1.0f, std::min(112.0f / std::max(1, image.width), 78.0f / std::max(1, image.height)));
    const pr::Image thumbnail = scale < 0.999f
        ? pr::resizeBilinear(image, std::max(1, int(std::round(image.width * scale))), std::max(1, int(std::round(image.height * scale))))
        : image;
    std::string thumbnailPng;
    if (pr::encodePngRgba(thumbnail, thumbnailPng, error)) {
        attachment.thumbnailData.assign(thumbnailPng.begin(), thumbnailPng.end());
        attachment.thumbnailWidth = thumbnail.width; attachment.thumbnailHeight = thumbnail.height;
    }
    conversation.draftAttachments.push_back(std::move(attachment)); return true;
}

static ID3D11ShaderResourceView* aiUploadAttachmentTexture(Application& app, const std::vector<uint8_t>& png, int& width, int& height) {
    if (!app.platform.device || png.empty()) return nullptr;
    std::string bytes(reinterpret_cast<const char*>(png.data()), png.size()), error;
    pr::Image image;
    if (!pr::decodeImageBytes(bytes, image, error) || image.empty()) return nullptr;
    D3D11_TEXTURE2D_DESC desc{}; desc.Width = image.width; desc.Height = image.height; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = image.pixels.data(); data.SysMemPitch = image.width * 4;
    ID3D11Texture2D* texture = nullptr; ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(app.platform.device->CreateTexture2D(&desc, &data, &texture))) return nullptr;
    if (FAILED(app.platform.device->CreateShaderResourceView(texture, nullptr, &view))) view = nullptr;
    texture->Release(); width = image.width; height = image.height; return view;
}

static void aiReleaseAttachmentTexture(AiConversation& conversation, uint64_t id) {
    auto it = conversation.attachmentTextures.find(id);
    if (it == conversation.attachmentTextures.end()) return;
    if (it->second) it->second->Release(); conversation.attachmentTextures.erase(it);
}

static void aiReleaseAllAttachmentTextures(AiConversation& conversation) {
    for (auto& item : conversation.attachmentTextures) if (item.second) item.second->Release();
    conversation.attachmentTextures.clear();
}

void releaseAiAttachmentTextures(Application& app, AiConversation& conversation) {
    aiReleaseAllAttachmentTextures(conversation);
    if (app.ai.attachmentPreviewConversation == &conversation) aiReleaseAttachmentPreview(app);
}

static uint64_t aiDrawAttachmentRow(Application& app, WorkspaceState& st, AiConversation& conversation) {
    if (conversation.draftAttachments.empty()) return 0;
    uint64_t previewId = 0;
    ImGui::BeginChild("ai-attachments", ImVec2(0, 104.0f * app.theme.scale), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    for (size_t i = 0; i < conversation.draftAttachments.size(); ++i) {
        if (i) ImGui::SameLine(0, 8.0f * app.theme.scale);
        auto& item = conversation.draftAttachments[i]; ImGui::PushID(static_cast<int>(item.id));
        if (!item.thumbnailData.empty() && !conversation.attachmentTextures.count(item.id)) {
            int w = 0, h = 0; if (auto* view = aiUploadAttachmentTexture(app, item.thumbnailData, w, h)) conversation.attachmentTextures[item.id] = view;
        }
        ImGui::BeginGroup();
        const auto cardStart = ImGui::GetCursorScreenPos();
        const ImVec2 cardSize(112.0f * app.theme.scale, 84.0f * app.theme.scale);
        const auto texture = conversation.attachmentTextures.count(item.id) ? conversation.attachmentTextures.at(item.id) : nullptr;
        bool clicked = false;
        bool openPreview = false;
        if (texture) clicked = ImGui::ImageButton("##attachment-image", reinterpret_cast<ImTextureID>(texture), ImVec2(cardSize.x, 66.0f * app.theme.scale));
        else clicked = ImGui::Button("图片", ImVec2(cardSize.x, 66.0f * app.theme.scale));
        const auto imageMin = ImGui::GetItemRectMin(), imageMax = ImGui::GetItemRectMax();
        recordUiControl(st, "ai-attachment:" + std::to_string(item.id));
        ImGui::SetCursorScreenPos(ImVec2(imageMax.x - 20.0f * app.theme.scale, imageMin.y + 2.0f * app.theme.scale));
        const bool removeButton = ImGui::InvisibleButton("##remove", ImVec2(18.0f * app.theme.scale, 18.0f * app.theme.scale));
        const auto removeMin = ImGui::GetItemRectMin(), removeMax = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddText(ImVec2(removeMin.x + 3.0f * app.theme.scale, removeMin.y),
            ImGui::GetColorU32(ImGuiCol_Text), "×");
        const bool remove = removeButton || (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsMouseHoveringRect(removeMin, removeMax));
        recordUiControl(st, "ai-attachment-remove:" + std::to_string(item.id));
        if (remove) {
            if (app.ai.attachmentPreviewConversation == &conversation && app.ai.attachmentPreviewId == item.id) aiReleaseAttachmentPreview(app);
            aiReleaseAttachmentTexture(conversation, item.id);
            conversation.draftAttachments.erase(conversation.draftAttachments.begin() + i);
            ImGui::PopID(); ImGui::EndGroup(); break;
        }
        ImGui::SetCursorScreenPos(ImVec2(cardStart.x, imageMax.y + 2.0f * app.theme.scale));
        ImGui::Dummy(ImVec2(cardSize.x, ImGui::GetTextLineHeight()));
        const auto nameMin = ImGui::GetItemRectMin();
        const auto nameMax = ImGui::GetItemRectMax();
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),
            ImVec2(nameMin.x + 2.0f * app.theme.scale, nameMin.y),
            ImVec2(nameMax.x - 2.0f * app.theme.scale, nameMax.y),
            nameMax.x - 2.0f * app.theme.scale, item.name.c_str(), nullptr, nullptr);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", item.name.c_str());
        if (clicked) { app.ai.attachmentPreviewConversation = &conversation; app.ai.attachmentPreviewId = item.id; app.ai.attachmentPreviewLoaded = false; openPreview = true; }
        ImGui::EndGroup(); ImGui::PopID();
        if (openPreview) previewId = item.id;
    }
    ImGui::EndChild();
    recordUiControl(st, "ai-attachments");
    return previewId;
}

bool aiHandleDropFiles(Application& app, HDROP drop, POINT point) {
    const auto bounds = app.ai.composerBounds;
    if (app.ai.composerWorkspace == 0 || point.x < bounds.x || point.y < bounds.y ||
        point.x > bounds.z || point.y > bounds.w) return false;
    WorkspaceState* workspace = nullptr;
    for (const auto& item : app.session.workspaces) if (item && item->workspaceId == app.ai.composerWorkspace) { workspace = item.get(); break; }
    if (!workspace) return false;
    auto& conversation = aiConversation(app, *workspace);
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    std::vector<wchar_t> buffer(32768);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, buffer.data(), static_cast<UINT>(buffer.size()));
        if (length == 0 || length >= buffer.size()) continue;
        aiAppendFileAttachment(conversation, std::filesystem::path(std::wstring(buffer.data(), length)).u8string());
    }
    return count != 0;
}

bool aiHandlePaste(Application& app) {
    if (!app.ai.composerWorkspace || ImGui::GetCurrentContext() == nullptr) return false;
    if (app.ai.pasteConsumedFrame == ImGui::GetFrameCount()) return true;
    WorkspaceState* workspace = nullptr;
    for (const auto& item : app.session.workspaces)
        if (item && item->workspaceId == app.ai.composerWorkspace) { workspace = item.get(); break; }
    if (!workspace) return false;
    auto& conversation = aiConversation(app, *workspace);
    if (ImGui::GetActiveID() != conversation.inputId) return false;
    pr::Image image; std::string error;
    if (!captureClipboardImage(image, error) || image.empty()) return false;
    const bool added = aiAppendImageAttachment(conversation, image, "剪贴板截图.png");
    if (added) app.ai.pasteConsumedFrame = ImGui::GetFrameCount();
    return added;
}

static const AiAttachment* aiDraftAttachment(const AiConversation& conversation, uint64_t id) {
    for (const auto& attachment : conversation.draftAttachments) if (attachment.id == id) return &attachment;
    return nullptr;
}

static void aiReleaseAttachmentPreview(Application& app) {
    if (app.ai.attachmentPreviewSrv) { app.ai.attachmentPreviewSrv->Release(); app.ai.attachmentPreviewSrv = nullptr; }
    app.ai.attachmentPreviewConversation = nullptr; app.ai.attachmentPreviewId = 0;
    app.ai.attachmentPreviewWidth = app.ai.attachmentPreviewHeight = 0; app.ai.attachmentPreviewLoaded = false;
}

static void aiDrawAttachmentPreview(Application& app) {
    auto* conversation = app.ai.attachmentPreviewConversation;
    if (!conversation) return;
    bool open = true;
    const auto* viewport = ImGui::GetMainViewport();
    const ImVec2 work = viewport ? viewport->WorkSize : ImVec2(1280.0f, 720.0f);
    const ImVec2 minSize(std::min(520.0f, work.x * 0.9f), std::min(380.0f, work.y * 0.9f));
    const ImVec2 maxSize(std::max(minSize.x, work.x * 0.95f), std::max(minSize.y, work.y * 0.95f));
    const ImVec2 initialSize(std::clamp(work.x * 0.75f, minSize.x, maxSize.x), std::clamp(work.y * 0.75f, minSize.y, maxSize.y));
    ImGui::SetNextWindowSize(initialSize, ImGuiCond_Appearing);
    if (viewport) ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + viewport->WorkSize.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(minSize, maxSize);
    if (!ImGui::BeginPopupModal("ai-attachment-preview", &open, ImGuiWindowFlags_NoScrollbar)) {
        return;
    }
    const auto* attachment = aiDraftAttachment(*conversation, app.ai.attachmentPreviewId);
    if (!attachment) {
        ImGui::TextUnformatted("图片附件已移除");
    } else {
        ImGui::Text("原图：%s", attachment->name.c_str());
        if (!app.ai.attachmentPreviewLoaded) {
            std::string bytes, error;
            pr::Image image;
            if (!attachment->data.empty()) {
                bytes.assign(reinterpret_cast<const char*>(attachment->data.data()), attachment->data.size());
                pr::decodeImageBytes(bytes, image, error);
            } else if (!attachment->path.empty()) pr::decodeImage(attachment->path, image, error);
            if (!image.empty()) {
                std::string png; if (!pr::encodePngRgba(image, png, error)) png.clear();
                std::vector<uint8_t> encoded(png.begin(), png.end());
                app.ai.attachmentPreviewSrv = aiUploadAttachmentTexture(app, encoded, app.ai.attachmentPreviewWidth, app.ai.attachmentPreviewHeight);
                if (!app.ai.attachmentPreviewSrv) ImGui::TextWrapped("原图纹理创建失败");
            } else ImGui::TextWrapped("无法读取原图：%s", error.empty() ? "文件不存在或格式不支持" : error.c_str());
            app.ai.attachmentPreviewLoaded = true;
        }
        if (app.ai.attachmentPreviewSrv) {
            const ImVec2 avail = ImGui::GetContentRegionAvail();
            const float maxWidth = std::max(1.0f, avail.x - 8.0f);
            const float maxHeight = std::max(1.0f, avail.y - 8.0f);
            const float scale = std::min(maxWidth / std::max(1, app.ai.attachmentPreviewWidth), maxHeight / std::max(1, app.ai.attachmentPreviewHeight));
            const ImVec2 imageSize(app.ai.attachmentPreviewWidth * scale, app.ai.attachmentPreviewHeight * scale);
            const ImVec2 imageOrigin = ImGui::GetCursorPos();
            ImGui::SetCursorPos(ImVec2(imageOrigin.x + std::max(0.0f, (maxWidth - imageSize.x) * 0.5f),
                                       imageOrigin.y + std::max(0.0f, (maxHeight - imageSize.y) * 0.5f)));
            ImGui::Image(reinterpret_cast<ImTextureID>(app.ai.attachmentPreviewSrv), imageSize);
            ImGui::SetCursorPos(ImVec2(imageOrigin.x, imageOrigin.y + maxHeight));
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) open = false;
    if (!open) { ImGui::CloseCurrentPopup(); aiReleaseAttachmentPreview(app); }
    ImGui::EndPopup();
}

// Chat presentation and composer; document dispatch lives in editor_ai_controller.cpp.

static int aiResizeText(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto& text = *static_cast<std::string*>(data->UserData);
        text.resize(data->BufTextLen); data->Buf = text.data();
    }
    return 0;
}

static bool aiTextField(const char* label, std::string& text) {
    return ImGui::InputText(label, text.data(), text.capacity() + 1, ImGuiInputTextFlags_CallbackResize, aiResizeText, &text);
}

static float aiMenuButtonWidth(const char* label) {
    return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetFontSize();
}

static bool aiMenuButton(const std::string& label, const char* id, float width ) {
    const float arrow = ImGui::GetFontSize();
    if (width <= 0) width = aiMenuButtonWidth(label.c_str());
    const bool pressed = ImGui::Button(("##" + std::string(id)).c_str(), ImVec2(width, 0));
    const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const auto pad = ImGui::GetStyle().FramePadding;
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(min.x + pad.x, min.y + pad.y), ImVec2(max.x - arrow - pad.x, max.y), max.x - arrow - pad.x, label.c_str(), nullptr, nullptr);
    const float arrowScale = 0.65f;
    const float arrowY = (min.y + max.y - arrow * arrowScale) * 0.5f;
    ImGui::RenderArrow(ImGui::GetWindowDrawList(), ImVec2(max.x - arrow - pad.x, arrowY), ImGui::GetColorU32(ImGuiCol_Text), ImGuiDir_Down, arrowScale);
    return pressed;
}

static std::string aiAllText(const AiConversation& conversation) {
    std::string text;
    for (const auto& message : conversation.messages) text += message.role + "\n" + message.text + "\n\n";
    return text;
}

static void aiSelectableMessage(Application& app, WorkspaceState& st, AiMessage& message, AiConversation& conversation, bool addSpacing ) {
    // Streaming may emit separators without a response before a tool call.
    // Keep those chunks for subsequent deltas, but do not render an empty card.
    if (message.role == "AI" && message.text.find_first_not_of(" \t\r\n") == std::string::npos) return;
    ImGui::PushID(int(message.id));
    const bool human = message.role == "你";
    const float width = ImGui::GetContentRegionAvail().x;
    const ImVec2 padding(2 * app.theme.scale, addSpacing ? 3 * app.theme.scale : 0);
    if (human) {
        ImGui::PushStyleColor(ImGuiCol_FrameBg, palette::kAccent);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, palette::kAccentHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, palette::kAccentHover);
        ImGui::PushStyleColor(ImGuiCol_Border, palette::kAccentHover);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f * app.theme.scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f * app.theme.scale);
    } else ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    if (!addSpacing) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, padding);
    aiHistoryTextDraw(conversation, message, width);
    ImGui::PopStyleVar();
    if (!addSpacing) ImGui::PopStyleVar();
    if (human) { ImGui::PopStyleVar(2); ImGui::PopStyleColor(4); }
    else ImGui::PopStyleColor();
    recordUiControl(st, "ai-message:" + std::to_string(message.id));
    const auto rectMin = ImGui::GetItemRectMin(), rectMax = ImGui::GetItemRectMax();
    if (ImGui::IsMouseHoveringRect(rectMin, rectMax) && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) ImGui::OpenPopup("message-menu");
    if (ImGui::BeginPopup("message-menu")) {
        conversation.textSelection.contextMenu = true;
        const auto selected = aiHistorySelectedText(conversation);
        if (ImGui::MenuItem("复制选中文字", nullptr, false, !selected.empty())) ImGui::SetClipboardText(selected.c_str());
        recordUiControl(st, "ai-copy-selection");
        if (ImGui::MenuItem("复制本条消息")) ImGui::SetClipboardText(message.text.c_str());
        if (ImGui::MenuItem("复制整段对话")) ImGui::SetClipboardText(aiAllText(conversation).c_str());
        ImGui::EndPopup();
    }
    if (!message.attachments.empty()) {
        ImGui::TextDisabled("附件：%s", [&] { std::string names; for (size_t i = 0; i < message.attachments.size(); ++i) { if (i) names += "、"; names += message.attachments[i]; } return names; }().c_str());
    }
    if (message.canRestore) {
        const bool occupied = !conversation.input.empty() || !conversation.draftAttachments.empty();
        ImGui::BeginDisabled(occupied);
        if (ImGui::SmallButton("恢复上次需求")) aiRestoreFailedDraft(app, conversation, message);
        recordUiControl(st, "ai-restore:" + std::to_string(message.id));
        ImGui::EndDisabled();
        if (occupied) ImGui::TextDisabled("先清空草稿和附件即可恢复");
    }
    if (!message.documents.empty()) {
        const bool opened = ImGui::TreeNode("查看改动");
        recordUiControl(st, "ai-changes:" + std::to_string(message.id));
        if (opened) {
            for (size_t d = 0; d < message.documents.size(); ++d) {
                const auto& document = message.documents[d]; ImGui::PushID(int(d));
                ImGui::TextWrapped("%s", document.label.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", document.name.c_str());
                if (document.batches.empty()) ImGui::TextDisabled("本轮未修改此文档");
                size_t rowIndex = 0, batchIndex = 0;
                for (const auto& batch : document.batches) {
                    ImGui::TextDisabled("第 %d 批", int(++batchIndex));
                    for (const auto& change : batch["changes"]) {
                        ImGui::PushID(int(rowIndex));
                        const auto kind = change.value("kind", "");
                        const auto path = change.value("nodePath", "");
                        ImGui::TextWrapped("%s · %s · %s", kind == "added" ? "新增" : kind == "removed" ? "删除" : "修改",
                            path.c_str(), change.value("type", "").c_str());
                        const auto oldPath = change.value("beforeNodePath", path);
                        if (oldPath != path) ImGui::TextWrapped("原路径：%s", oldPath.c_str());
                        if (kind == "property") {
                            const std::string before = change.value("beforePresent", false) ? change["before"].dump() : "（不存在）";
                            const std::string after = change.value("afterPresent", false) ? change["after"].dump() : "（不存在）";
                            const auto values = change.value("property", "") + "：" + before + " → " + after;
                            // Large array values stay available without flooding the summary.
                            if (values.size() > 512) {
                                if (ImGui::TreeNode("属性前后值", "%s · 查看完整前后值", change.value("property", "").c_str())) {
                                    ImGui::TextWrapped("%s", values.c_str()); ImGui::TreePop();
                                }
                            } else ImGui::TextWrapped("%s", values.c_str());
                        }
                        const auto reason = aiLocateChange(app, document, change, false);
                        ImGui::BeginDisabled(!reason.empty());
                        if (ImGui::SmallButton("定位节点")) aiLocateChange(app, document, change, true);
                        recordUiControl(st, "ai-change-locate:" + std::to_string(message.id) + ":" + std::to_string(d) + ":" + std::to_string(rowIndex));
                        ImGui::EndDisabled();
                        if (!reason.empty()) ImGui::TextDisabled("%s", reason.c_str());
                        ImGui::PopID(); ++rowIndex;
                    }
                }
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
    }
    if (addSpacing) ImGui::Spacing(); ImGui::PopID();
}

static void aiDrawHumanInteraction(Application& app, WorkspaceState& st, AiConversation& conversation) {
    if (app.ai.active != &conversation) return;
    if (!app.ai.approval.empty()) {
        ImGui::SeparatorText("等待确认修改");
        ImGui::TextWrapped("目标：%s", app.ai.targetName.c_str());
        const auto operations = app.ai.approval.value("operations", ordered_json::array());
        for (size_t i = 0; i < operations.size(); ++i) {
            const auto& op = operations[i];
            if (!op.is_object() || !op.contains("op") || !op["op"].is_string()) { ImGui::TextWrapped("第 %d 项格式无效：%s", int(i + 1), op.dump().c_str()); continue; }
            static const std::map<std::string, std::string> names = {{"set_property", "修改属性"}, {"create_node", "新增节点"}, {"delete_node", "删除节点"}, {"move_node", "移动节点"}, {"add_component", "新增组件"}, {"remove_component", "删除组件"}};
            const auto kind = op.value("op", ""); std::string line = std::to_string(i + 1) + ". " + (names.count(kind) ? names.at(kind) : kind);
            for (const char* field : {"object", "node", "parent", "component"}) if (op.contains(field) && op[field].is_object() && op[field].contains("id") && op[field]["id"].is_number_integer()) {
                int id = op[field].value("id", -1); std::string name = std::to_string(id);
                if (app.ai.target && app.ai.target->validObject(id)) name = app.ai.target->doc.arr[id].value("_name", name);
                line += " · " + name; break;
            }
            if (op.contains("path") && op["path"].is_string()) line += " · " + op["path"].get<std::string>();
            if (op.contains("value")) line += " → " + op["value"].dump();
            if (op.contains("name") && op["name"].is_string()) line += " · " + op["name"].get<std::string>();
            ImGui::TextWrapped("%s", line.c_str());
        }
        if (ImGui::TreeNode("完整修改内容")) { const auto json = operations.dump(2); ImGui::TextWrapped("%s", json.c_str()); ImGui::TreePop(); }
        if (ImGui::Button("允许这批修改")) aiApprove(app, true);
        recordUiControl(st, "ai-approve"); ImGui::SameLine();
        if (ImGui::Button("拒绝")) aiApprove(app, false);
        recordUiControl(st, "ai-reject");
    }
    if (!app.ai.question.empty()) {
        ImGui::SeparatorText("请补充信息"); bool ready = true;
        for (const auto& question : app.ai.question.value("questions", ordered_json::array())) {
            const auto id = question.value("id", "answer"); ImGui::PushID(id.c_str());
            ImGui::TextWrapped("%s", question.value("question", "").c_str());
            auto& answer = app.ai.answers[id];
            for (const auto& option : question.value("options", ordered_json::array())) {
                const auto label = option.value("label", "");
                if (ImGui::RadioButton(label.c_str(), answer == label)) answer = label;
                if (ImGui::IsItemHovered() && !option.value("description", "").empty()) ImGui::SetTooltip("%s", option["description"].get<std::string>().c_str());
            }
            ImGui::SetNextItemWidth(-1); aiTextField("##answer", answer); recordUiControl(st, "ai-answer:" + id);
            ready = ready && answer.find_first_not_of(" \r\n\t") != std::string::npos; ImGui::PopID();
        }
        ImGui::BeginDisabled(!ready);
        if (ImGui::Button("提交回答")) aiAnswerQuestion(app);
        recordUiControl(st, "ai-answer-submit"); ImGui::EndDisabled();
    }
}

static void aiScanSkills(Application& app) {
    if (!app.ai.skillsDirty) return;
    app.ai.skills = app.ai.catalog.scan(app.ai.skillDirectories); app.ai.skillsDirty = false;
}

static std::string aiSkillName(Application& app, const std::string& path) {
    for (const auto& entry : app.ai.skills) if (entry.path == path) return entry.name;
    return u8path(path).parent_path().filename().u8string();
}

static void aiDrawSkillMenu(Application& app, WorkspaceState& st, AiConversation& conversation) {
    if (!ImGui::BeginPopup("ai-plus-menu")) return;
    ImGui::TextUnformatted("添加附件");
    if (ImGui::Button("选择文件…")) {
        for (const auto& path : pickAiAttachmentFiles(app.platform.window, app.ai.cwd)) aiAppendFileAttachment(conversation, path);
        ImGui::CloseCurrentPopup();
    }
    recordUiControl(st, "ai-attachment-file");
    ImGui::SameLine();
    if (ImGui::Button("当前预览截图")) {
        const bool stale = st.editDocument && (st.preview.renderedRevision != st.editDocument->revision || st.preview.previewInvalidated);
        if (stale && !renderPrefab(app, st, st.currentAbs, true)) aiMessage(app, conversation, "状态", "当前预览渲染失败，无法生成截图");
        else if (!ensurePreviewPixels(st) || !st.preview.hasImage || st.preview.lastImage.empty()) aiMessage(app, conversation, "状态", "当前预览尚未生成截图");
        else if (!aiAppendImageAttachment(conversation, st.preview.lastImage, "当前预览.png")) aiMessage(app, conversation, "状态", "当前预览截图编码失败");
        ImGui::CloseCurrentPopup();
    }
    recordUiControl(st, "ai-attachment-preview");
    ImGui::Separator();
    aiScanSkills(app);
    ImGui::TextUnformatted("选择 SKILL"); ImGui::SetNextItemWidth(280 * app.theme.scale);
    aiTextField("##skill-search", app.ai.skillSearch); recordUiControl(st, "ai-skill-search");
    ImGui::BeginChild("skill-list", ImVec2(300 * app.theme.scale, 180 * app.theme.scale));
    for (const auto& skill : app.ai.skills) {
        if (!app.ai.skillSearch.empty() && (skill.name + skill.description + skill.path).find(app.ai.skillSearch) == std::string::npos) continue;
        auto selected = std::find(conversation.skills.begin(), conversation.skills.end(), skill.path);
        ImGui::PushID(skill.path.c_str());
        if (ImGui::Selectable(skill.name.c_str(), selected != conversation.skills.end(), ImGuiSelectableFlags_DontClosePopups)) {
            if (selected == conversation.skills.end()) conversation.skills.push_back(skill.path); else conversation.skills.erase(selected);
        }
        recordUiControl(st, "ai-skill:" + skill.path);
        if (ImGui::IsItemHovered()) { ImGui::BeginTooltip(); ImGui::PushTextWrapPos(380 * app.theme.scale); ImGui::TextUnformatted(skill.description.c_str()); ImGui::TextDisabled("%s", skill.path.c_str()); ImGui::PopTextWrapPos(); ImGui::EndTooltip(); }
        ImGui::PopID();
    }
    if (app.ai.skills.empty()) ImGui::TextWrapped("尚无技能，请在下方添加技能目录。");
    ImGui::EndChild();
    ImGui::TextWrapped("技能可使用预制工具与文本资料；脚本、外部服务和插件执行暂不可用。");
    if (ImGui::TreeNode("管理技能目录")) {
        for (size_t i = 0; i < app.ai.skillDirectories.size(); ++i) {
            ImGui::PushID(int(i)); ImGui::TextWrapped("%s", app.ai.skillDirectories[i].c_str());
            if (ImGui::SmallButton("移除目录")) { app.ai.skillDirectories.erase(app.ai.skillDirectories.begin() + i); app.ai.skillsDirty = true; saveGuiState(app, st); ImGui::PopID(); break; }
            ImGui::PopID();
        }
        ImGui::SetNextItemWidth(280 * app.theme.scale); aiTextField("##skill-directory", app.ai.directoryInput);
        if (ImGui::Button("浏览目录")) { auto path = pickFolderDialog(app.platform.window, app.ai.directoryInput); if (!path.empty()) app.ai.directoryInput = path; }
        ImGui::SameLine(); ImGui::BeginDisabled(app.ai.directoryInput.empty());
        if (ImGui::Button("添加")) {
            if (std::find(app.ai.skillDirectories.begin(), app.ai.skillDirectories.end(), app.ai.directoryInput) == app.ai.skillDirectories.end()) app.ai.skillDirectories.push_back(app.ai.directoryInput);
            app.ai.directoryInput.clear(); app.ai.skillsDirty = true; saveGuiState(app, st);
        }
        ImGui::EndDisabled();
        if (ImGui::Button("刷新技能")) app.ai.skillsDirty = true;
        for (const auto& error : app.ai.catalog.errors()) ImGui::TextWrapped("%s", error.c_str());
        ImGui::TreePop();
    }
    ImGui::Separator();
    if (ImGui::TreeNode("连接与输入设置")) {
        auto& pref = app.ai.preferences[app.ai.provider];
        ImGui::TextUnformatted("CLI 路径（留空自动查找）"); ImGui::SetNextItemWidth(280 * app.theme.scale);
        if (aiTextField("##ai-executable", pref.executable)) { pref.discoveredFor.clear(); saveGuiState(app, st); }
        recordUiControl(st, "ai-executable");
        if (ImGui::Checkbox("Ctrl+Enter 发送，Enter 换行", &app.ai.ctrlEnter)) saveGuiState(app, st);
        recordUiControl(st, "ai-ctrl-enter"); ImGui::TreePop();
    }
    if (ImGui::MenuItem("复制整段对话", nullptr, false, !conversation.messages.empty())) ImGui::SetClipboardText(aiAllText(conversation).c_str());
    ImGui::EndPopup();
}

static void aiDrawModelMenu(Application& app, WorkspaceState& st, const ImVec2* restorePosition) {
    if (restorePosition) ImGui::SetNextWindowPos(*restorePosition);
    if (!ImGui::BeginPopup("ai-model-menu")) return;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup(); ImGui::EndPopup(); return;
    }
    // Model/effort discovery can grow an already open popup near the screen edge.
    const auto* viewport = ImGui::GetWindowViewport();
    const auto pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    ImGui::SetWindowPos(ImVec2(
        std::max(viewport->WorkPos.x, std::min(pos.x, viewport->WorkPos.x + viewport->WorkSize.x - size.x)),
        std::max(viewport->WorkPos.y, std::min(pos.y, viewport->WorkPos.y + viewport->WorkSize.y - size.y))));
    const char* names[] = {"kscc", "Codex", "Grok"};
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine();
        if (ImGui::RadioButton(names[i], app.ai.provider == i) && app.ai.provider != i) {
            app.ai.provider = i;
            // The composer/popup ID belongs to the conversation. Transfer the
            // open menu once to the new provider's conversation on the next frame.
            auto& next = aiConversation(app, st);
            next.reopenModelMenu = true;
            next.modelMenuPosition = ImGui::GetWindowPos();
            saveGuiState(app, st); aiDiscover(app, st);
        }
        recordUiControl(st, "ai-provider:" + std::to_string(i));
    }
    auto& pref = app.ai.preferences[app.ai.provider];
    ImGui::SeparatorText("模型");
    if (ImGui::Selectable("CLI 默认", pref.model.empty(), ImGuiSelectableFlags_DontClosePopups)) { pref.model.clear(); pref.effort.clear(); saveGuiState(app, st); }
    recordUiControl(st, "ai-model-default");
    ImGui::BeginChild("model-list", ImVec2(300 * app.theme.scale, 150 * app.theme.scale));
    for (const auto& model : pref.models) {
        if (ImGui::Selectable((model.label + "##" + model.id).c_str(), model.id == pref.model, ImGuiSelectableFlags_DontClosePopups)) {
            pref.model = model.id; pref.effort = model.defaultEffort; saveGuiState(app, st);
        }
        recordUiControl(st, "ai-model-option:" + model.id);
    }
    ImGui::EndChild();
    for (const auto& model : pref.models) if (model.id == pref.model && !model.efforts.empty()) {
        ImGui::SeparatorText("推理档位");
        if (ImGui::Selectable("默认档位", pref.effort.empty(), ImGuiSelectableFlags_DontClosePopups)) { pref.effort.clear(); saveGuiState(app, st); }
        for (const auto& effort : model.efforts) {
            if (ImGui::Selectable(effort.c_str(), pref.effort == effort, ImGuiSelectableFlags_DontClosePopups)) { pref.effort = effort; saveGuiState(app, st); }
            recordUiControl(st, "ai-effort-option:" + effort);
        }
        recordUiControl(st, "ai-effort"); break;
    }
    if (pref.discovery && pref.discovery->busy()) ImGui::TextDisabled("正在加载…");
    if (!pref.discoveryError.empty()) ImGui::TextWrapped("%s", pref.discoveryError.c_str());
    const ui::DialogButton buttons[] = {
        {"确定", "ai-model-confirm", ui::kPrimaryButton, true,
         ImGui::CalcTextSize("确认模型选择").x + ImGui::GetStyle().FramePadding.x * 2}};
    if (ui::dialogButtons([&](const char* key) { recordUiControl(st, key); }, buttons) == 0)
        ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void drawAiPanel(Application& app, WorkspaceState& st) {
    aiDiscover(app, st);
    auto& conversation = aiConversation(app, st);
    ImGui::PushID(conversation.key.c_str());
    const bool busy = app.ai.active != nullptr;
    const float line = ImGui::GetFrameHeightWithSpacing(), available = ImGui::GetContentRegionAvail().x;
    const float newWidth = ImGui::CalcTextSize("新对话").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetNextItemWidth(std::max(30.0f, available - newWidth - ImGui::GetStyle().ItemSpacing.x));
    if (ImGui::BeginCombo("##ai-history-selector", conversation.title.c_str())) {
        for (const auto& entry : app.ai.conversations) if (entry.second->base == conversation.base) {
            if (ImGui::Selectable((entry.second->title + "##" + entry.first).c_str(), entry.first == conversation.key)) app.ai.selectedConversations[conversation.base] = entry.first;
        }
        ImGui::EndCombo();
    }
    recordUiControl(st, "ai-history-selector"); ImGui::SameLine();
    if (ImGui::Button("新对话")) { aiNewConversation(app, st); ImGui::PopID(); return; }
    recordUiControl(st, "ai-new-chat");
    if (busy) {
        ImGui::TextWrapped("%s", app.ai.active == &conversation ? (aiStopAfterEditing(app) ? "编辑已完成，正在结束本轮" : app.ai.status.c_str()) : "另一对话正在处理，可继续准备草稿");
        if (app.ai.active != &conversation && ImGui::SmallButton("查看任务")) {
            if (auto* view = aiTargetView(app)) { app.ai.provider = app.ai.activeProvider; app.ai.selectedConversations[app.ai.active->base] = app.ai.active->key; requestWorkspace(app, "activate", view->workspaceId); }
        }
    } else ImGui::TextDisabled("%s", conversation.session.connected() ? "已连接 · 可继续对话" : "发送时自动连接");
    const float wrap = std::max(30.0f, available - 30 * app.theme.scale);
    const float textH = ImGui::CalcTextSize(conversation.input.empty() ? " " : conversation.input.c_str(), nullptr, false, wrap).y;
    const float desiredInputH = std::clamp(textH, ImGui::GetTextLineHeight() * 3, ImGui::GetTextLineHeight() * 10) + ImGui::GetStyle().FramePadding.y * 2;
    const auto& style = ImGui::GetStyle();
    const float sendWidth = std::max(ImGui::CalcTextSize("发送").x, ImGui::CalcTextSize("停止").x) + style.FramePadding.x * 2;
    const float modelMinWidth = aiMenuButtonWidth("模型");
    const float plusWidth = ImGui::CalcTextSize("＋").x + style.FramePadding.x * 2;
    const float usageWidth = ImGui::GetFrameHeight();
    const float toolbarMinWidth = plusWidth + modelMinWidth + usageWidth + sendWidth + style.ItemSpacing.x * 3;
    const bool narrow = available - style.WindowPadding.x * 2 < toolbarMinWidth;
    const float selectedHeight = conversation.skills.empty() ? 0 : line;
    const float attachmentHeight = conversation.draftAttachments.empty() ? 0 : 104.0f * app.theme.scale;
    const float panelBottom = ImGui::GetCursorPosY() + ImGui::GetContentRegionAvail().y;
    const float composerChromeH = (narrow ? line * 2 : line) + selectedHeight + attachmentHeight + 18 * app.theme.scale;
    // Reserve only the composer, context and history-navigation rows. Anchor the
    // composer to the content bottom instead of leaving a padded footer beneath it.
    const float fixedBottomH = composerChromeH + 2 * ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
    const float inputH = std::min(desiredInputH, std::max(line, ImGui::GetContentRegionAvail().y - fixedBottomH - 40 * app.theme.scale));
    conversation.inputHeight = inputH;
    const float composerH = inputH + composerChromeH;
    const float bottomH = inputH + fixedBottomH;
    const float historyH = std::max(40 * app.theme.scale, ImGui::GetContentRegionAvail().y - bottomH);
    ImGui::BeginChild("##ai-history", ImVec2(0, historyH));
    aiHistoryTextBegin(conversation, st.workspaceId);
    const float bottomTolerance = 2 * app.theme.scale;
    // A scrollbar drag or keyboard scroll can move upward without a wheel event.
    if (ImGui::GetScrollY() < conversation.historyScrollY - bottomTolerance ||
        (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::GetIO().MouseWheel > 0)) conversation.follow = false;
    if (conversation.messages.empty()) ImGui::TextWrapped("描述你的需求，AI 将读取上下文并按要求回答或修改当前预制。修改后由你保存。");
    for (size_t i = 0; i < conversation.messages.size(); ++i) {
        auto& message = conversation.messages[i];
        const bool operation = message.role == "操作";
        aiSelectableMessage(app, st, message, conversation, !operation);
        if (operation && (i + 1 == conversation.messages.size() || conversation.messages[i + 1].role != "操作")) ImGui::Spacing();
    }
    aiHistoryTextEnd(conversation);
    aiDrawHumanInteraction(app, st, conversation);
    // GetScrollMaxY() uses the previous frame's content size. Use this frame's
    // laid-out content, including images and pending questions/approvals.
    const auto* historyWindow = ImGui::GetCurrentWindow();
    const float contentHeight = std::floor(historyWindow->DC.CursorMaxPos.y - historyWindow->DC.CursorStartPos.y);
    const float scrollMaxY = std::max(0.0f, contentHeight + historyWindow->WindowPadding.y * 2 - historyWindow->InnerRect.GetHeight());
    const bool atBottom = ImGui::GetScrollY() >= scrollMaxY - bottomTolerance;
    const bool holdingText = aiHistoryTextFocused(app, st) || conversation.textSelection.contextMenu;
    if (atBottom && !holdingText && !conversation.deferredText) conversation.follow = true;
    const bool scrollToLatest = conversation.follow && (conversation.scroll || !atBottom);
    if (scrollToLatest) ImGui::SetScrollHereY(1);
    conversation.scroll = false;
    // Pausing follow for selection does not imply that anything remains unseen.
    // A requested automatic scroll is applied next frame; do not flash the button.
    const bool hadUnseenContent = conversation.unread;
    conversation.unread = conversation.deferredText || (!atBottom && !scrollToLatest);
    conversation.historyScrollY = ImGui::GetScrollY();
    conversation.historyScrollMaxY = scrollMaxY;
    ImGui::EndChild();
    recordUiControl(st, "ai-history");
    // Mouse-down on this button blurs the text selection and may immediately
    // reveal all pending text. Keep the button alive until its release is handled.
    const auto latestOrigin = ImGui::GetCursorScreenPos();
    const ImVec2 latestEnd(latestOrigin.x + ImGui::CalcTextSize("回到最新").x + ImGui::GetStyle().FramePadding.x * 2,
                           latestOrigin.y + ImGui::GetTextLineHeight());
    const bool pressingLatest = hadUnseenContent && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
        ImGui::IsMouseHoveringRect(latestOrigin, latestEnd) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (conversation.unread || pressingLatest || ImGui::GetActiveID() == ImGui::GetID("回到最新")) {
        if (ImGui::SmallButton("回到最新")) { conversation.follow = true; conversation.scroll = true; ImGui::ClearActiveID(); }
        recordUiControl(st, "ai-back-to-latest");
    } else ImGui::Dummy(ImVec2(0, ImGui::GetTextLineHeight()));
    recordUiControl(st, "ai-latest-navigation");
    const std::string target = st.currentName.empty() ? "请先打开或新建 Prefab" : st.currentName;
    std::string context = target + " · " + (st.selection.selectedNodeId >= 0 ? "已选 " + std::to_string(std::max<size_t>(1, st.selection.selectedNodes.size())) + " 个节点" : "整个预制");
    ImGui::TextUnformatted(context.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("目标：%s\n工作目录：%s", target.c_str(), st.prefabRoot.c_str());
    ImGui::SetCursorPosY(panelBottom - composerH);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 10 * app.theme.scale);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImColor(palette::kFieldBg).Value);
    ImGui::BeginChild("##ai-composer", ImVec2(0, composerH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const auto composerMin = ImGui::GetWindowPos();
    const auto composerMax = ImVec2(composerMin.x + ImGui::GetWindowSize().x, composerMin.y + ImGui::GetWindowSize().y);
    app.ai.composerBounds = ImVec4(composerMin.x, composerMin.y, composerMax.x, composerMax.y);
    app.ai.composerWorkspace = st.workspaceId;
    // Honour an intervening Escape/outside click instead of reopening a closed menu.
    const bool reopenModelMenu = conversation.reopenModelMenu && ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    conversation.reopenModelMenu = false;
    if (reopenModelMenu) ImGui::OpenPopup("ai-model-menu");
    if (!conversation.skills.empty()) {
        ImGui::BeginChild("selected-skills", ImVec2(0, line), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
        for (size_t i = 0; i < conversation.skills.size(); ++i) {
            if (i) ImGui::SameLine(); ImGui::PushID(int(i));
            if (ImGui::SmallButton((aiSkillName(app, conversation.skills[i]) + " ×").c_str())) { conversation.skills.erase(conversation.skills.begin() + i); ImGui::PopID(); break; }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    const uint64_t previewId = aiDrawAttachmentRow(app, st, conversation);
    if (previewId) {
        app.ai.attachmentPreviewConversation = &conversation;
        app.ai.attachmentPreviewId = previewId;
        app.ai.attachmentPreviewLoaded = false;
        ImGui::OpenPopup("ai-attachment-preview");
    }
    aiDrawAttachmentPreview(app);
    if (conversation.focusInput && !ImGui::IsPopupOpen("ai-model-menu")) { ImGui::SetKeyboardFocusHere(); conversation.focusInput = false; }
    const auto inputId = ImGui::GetID("##ai-input");
    conversation.inputId = inputId;
    const bool wasActive = ImGui::GetActiveID() == inputId;
    if (wasActive && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) aiHandlePaste(app);
    const bool imeBlocked = aiImeEnterBlocked(app);
    if (imeBlocked && wasActive) {
        ImGui::SetKeyOwner(ImGuiKey_Enter, ImGui::GetID("ime-enter-guard"), ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, ImGui::GetID("ime-enter-guard"), ImGuiInputFlags_LockThisFrame);
    }
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_EnterReturnsTrue;
    if (!app.ai.ctrlEnter && !busy) flags |= ImGuiInputTextFlags_CtrlEnterForNewLine;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    const bool validated = ImGui::InputTextMultiline("##ai-input", conversation.input.data(), conversation.input.capacity() + 1, ImVec2(-1, inputH), flags, aiResizeText, &conversation.input);
    ImGui::PopStyleColor(); recordUiControl(st, "ai-input");
    if (conversation.input.empty() && !aiImeComposing(app)) {
        const auto min = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + ImGui::GetStyle().FramePadding.x + 2 * app.theme.scale, min.y + ImGui::GetStyle().FramePadding.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), "描述需求，或继续追问…");
    }
    const bool inputActive = wasActive || ImGui::IsItemActive();
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    const auto& io = ImGui::GetIO();
    const bool sendKey = !busy && !imeBlocked && inputActive && validated && enter && !io.KeyShift && !io.KeyAlt && !io.KeySuper && (app.ai.ctrlEnter ? io.KeyCtrl : !io.KeyCtrl);
    if (validated) conversation.focusInput = true;
    if (ImGui::Button("＋")) ImGui::OpenPopup("ai-plus-menu");
    recordUiControl(st, "ai-plus");
    if (!narrow) ImGui::SameLine();
    auto& pref = app.ai.preferences[app.ai.provider];
    std::string model = pref.model.empty() ? std::string(prefab_ai::providerName(static_cast<prefab_ai::Provider>(app.ai.provider))) + " · 默认" : pref.model;
    if (!pref.effort.empty()) model += " · " + pref.effort;
    const float modelWidth = std::max(modelMinWidth, ImGui::GetContentRegionAvail().x - usageWidth - sendWidth - style.ItemSpacing.x * 2);
    if (aiMenuButton(model, "model", modelWidth)) ImGui::OpenPopup("ai-model-menu");
    recordUiControl(st, "ai-model"); recordUiControl(st, "ai-provider");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s%s", model.c_str(), busy ? "（下轮生效）" : "");
    ImGui::SameLine();
    drawAiContextUsage(app, st, conversation);
    ImGui::SameLine();
    const ImVec4* buttonColors = busy ? ui::kDangerButton : ui::kPrimaryButton;
    ImGui::PushStyleColor(ImGuiCol_Button, buttonColors[0]);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, buttonColors[1]);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, buttonColors[2]);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    if (busy) {
        ImGui::BeginDisabled(app.ai.cancelling);
        if (ImGui::Button("停止##stop", ImVec2(sendWidth, 0))) cancelAiTask(app);
        recordUiControl(st, "ai-stop"); ImGui::EndDisabled();
    } else {
        ImGui::BeginDisabled(!st.editDocument->hasDocument() ||
                             (conversation.input.find_first_not_of(" \r\n\t") == std::string::npos && conversation.draftAttachments.empty()));
        if (ImGui::Button("发送##send", ImVec2(sendWidth, 0)) || sendKey) startAi(app, st, false);
        recordUiControl(st, "ai-send"); ImGui::EndDisabled();
    }
    ImGui::PopStyleColor(4);
    aiDrawSkillMenu(app, st, conversation); aiDrawModelMenu(app, st, reopenModelMenu ? &conversation.modelMenuPosition : nullptr);
    ImGui::EndChild(); ImGui::PopStyleColor(); ImGui::PopStyleVar();
    recordUiControl(st, "ai-composer");
    ImGui::PopID();
}
}
