#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_persistence.h"
#include "editor_test_driver.h"
#include "editor_ai_controller.h"
#include "editor_ai_panel.h"
#include "editor_preview.h"
#include "editor_ai_context_usage.h"
#include "editor_reference.h"
#include <fstream>
#include "ai_attachment_files.h"

namespace editor {

static int aiResizeText(ImGuiInputTextCallbackData* data);
static bool aiTextField(const char* label, std::string& text);
static float aiMenuButtonWidth(const char* label);
static bool aiMenuButton(const std::string& label, const char* id, float width = 0);
static std::string aiAllText(const AiConversation& conversation);
static void aiSelectableMessage(Application& app, WorkspaceState& st, AiMessage& message, AiConversation& conversation, bool addSpacing = true);
static void aiDrawHumanInteraction(Application& app, WorkspaceState& st, AiConversation& conversation);
static void aiDrawModelMenu(Application& app, WorkspaceState& st, const ImVec2* restorePosition);
static void aiReleaseAttachmentPreview(Application& app);

static std::shared_ptr<const AiImageData> aiImageSnapshot(const std::string& bytes, const std::string& mime, std::string& error) {
    auto image = std::make_shared<AiImageData>();
    static uint64_t nextIdentity = 1;
    image->identity = nextIdentity++; image->mime = mime;
    image->data.assign(bytes.begin(), bytes.end());
    pr::Image decoded;
    if (!pr::decodeImageBytes(bytes, decoded, error) || decoded.empty()) {
        if (error.empty()) error = "图片格式不支持或数据损坏";
        // Preserve the existing CLI image-input contract even when the local
        // decoder cannot display a format accepted by the provider.
        image->decodeError = error; return image;
    }
    image->width = decoded.width; image->height = decoded.height;
    const float scale = std::min(1.0f, std::min(112.0f / decoded.width, 78.0f / decoded.height));
    const auto thumbnail = scale < 1 ? pr::resizeBilinear(decoded, std::max(1, int(std::round(decoded.width * scale))),
        std::max(1, int(std::round(decoded.height * scale)))) : decoded;
    std::string png;
    if (!pr::encodePngRgba(thumbnail, png, error)) { image->decodeError = error; return image; }
    image->thumbnailData.assign(png.begin(), png.end());
    image->thumbnailWidth = thumbnail.width; image->thumbnailHeight = thumbnail.height;
    return image;
}

bool freezeAiAttachment(AiAttachment& attachment, std::string& error) {
    error.clear();
    if (attachment.path.empty()) {
        if (attachment.text || (attachment.image && !attachment.image->data.empty())) return true;
        error = "附件没有数据：" + attachment.name; return false;
    }
    attachment.mime = prefab_ai::fileAttachmentMime(attachment.path);
    if (attachment.mime.empty()) { error = "不支持此文件类型：" + attachment.name; return false; }
    const bool image = attachment.mime.rfind("image/", 0) == 0;
    std::string bytes;
    if (!prefab_ai::readAttachmentFile(attachment.path, image ? 8 * 1024 * 1024 : prefab_ai::textFileBytesLimit, bytes, error)) return false;
    if (!image) {
        std::string text;
        if (!prefab_ai::decodeAttachmentText(bytes, text, error)) { error = attachment.name + "：" + error; return false; }
        if (!attachment.text || *attachment.text != text) attachment.text = std::make_shared<const std::string>(std::move(text));
        attachment.image.reset();
    } else {
        if (bytes.empty()) { error = "图片为空：" + attachment.name; return false; }
        if (!attachment.image || attachment.image->mime != attachment.mime ||
            attachment.image->data.size() != bytes.size() || !std::equal(bytes.begin(), bytes.end(), attachment.image->data.begin(),
                [](char a, uint8_t b) { return uint8_t(a) == b; })) {
            auto snapshot = aiImageSnapshot(bytes, attachment.mime, error);
            if (!snapshot) return false;
            attachment.image = std::move(snapshot);
        }
        attachment.text.reset();
    }
    attachment.path.clear(); return true;
}

bool validateAiAttachments(const std::vector<AiAttachment>& attachments, std::string& error) {
    if (attachments.size() > 16) { error = "草稿最多添加 16 个附件"; return false; }
    size_t total = 0, textTotal = 0;
    for (const auto& item : attachments) {
        if (item.text) { textTotal += item.text->size(); total += item.text->size(); }
        else if (item.image) total += item.image->data.size();
    }
    if (textTotal > prefab_ai::textTotalBytesLimit) { error = "文本附件总大小不能超过 2 MiB"; return false; }
    if (total > prefab_ai::attachmentBytesLimit) { error = "附件总大小不能超过 20 MiB"; return false; }
    return true;
}

bool reuseAiAttachment(AiConversation& conversation, const AiAttachment& attachment) {
    if (!attachment.image && !attachment.text) { conversation.attachmentNotice = "附件数据不可用"; return false; }
    for (const auto& draft : conversation.draftAttachments) if ((attachment.image && draft.image == attachment.image) ||
        (attachment.text && draft.text == attachment.text)) { conversation.attachmentNotice = "已在草稿中"; return false; }
    auto candidate = conversation.draftAttachments;
    auto added = attachment; added.id = conversation.nextAttachment; added.path.clear(); candidate.push_back(added);
    if (!validateAiAttachments(candidate, conversation.attachmentNotice)) return false;
    ++conversation.nextAttachment; conversation.draftAttachments.push_back(std::move(added));
    conversation.attachmentNotice = "已加入草稿"; conversation.focusInput = true; return true;
}

static bool aiAppendFileAttachment(AiConversation& conversation, const std::string& path, std::string& error) {
    if (conversation.draftAttachments.size() >= 16) { error = "草稿最多添加 16 个附件"; return false; }
    for (const auto& item : conversation.draftAttachments) if (!item.path.empty() && samePrefabPath(item.path, path)) {
        error = "已在草稿中：" + path; return false;
    }
    AiAttachment attachment; attachment.id = conversation.nextAttachment;
    attachment.name = u8path(path).filename().u8string(); attachment.path = path;
    if (!freezeAiAttachment(attachment, error)) return false;
    attachment.path = path;
    auto candidate = conversation.draftAttachments; candidate.push_back(attachment);
    if (!validateAiAttachments(candidate, error)) return false;
    ++conversation.nextAttachment; conversation.draftAttachments.push_back(std::move(attachment)); return true;
}

static void aiAppendFiles(AiConversation& conversation, const std::vector<std::string>& paths) {
    if (paths.empty()) return;
    size_t added = 0; std::string errors;
    for (const auto& path : paths) {
        std::string error;
        if (aiAppendFileAttachment(conversation, path, error)) ++added;
        else { if (!errors.empty()) errors += "\n"; errors += error; }
    }
    conversation.attachmentNotice = "已添加 " + std::to_string(added) + " 个附件";
    if (!errors.empty()) conversation.attachmentNotice += "\n" + errors;
    conversation.focusInput = true;
}

static bool aiAppendImageAttachment(AiConversation& conversation, const pr::Image& image, const std::string& name) {
    if (image.empty()) return false;
    if (conversation.draftAttachments.size() >= 16) { conversation.attachmentNotice = "草稿最多添加 16 个附件"; return false; }
    std::string png, error;
    if (!pr::encodePngRgba(image, png, error)) return false;
    auto snapshot = aiImageSnapshot(png, "image/png", error); if (!snapshot) return false;
    AiAttachment attachment; attachment.id = conversation.nextAttachment++; attachment.name = name;
    attachment.mime = "image/png"; attachment.image = std::move(snapshot);
    if (png.size() > 8 * 1024 * 1024) { conversation.attachmentNotice = "图片超过 8 MiB"; return false; }
    auto candidate = conversation.draftAttachments; candidate.push_back(attachment);
    if (!validateAiAttachments(candidate, conversation.attachmentNotice)) return false;
    conversation.draftAttachments.push_back(std::move(attachment)); conversation.attachmentNotice.clear(); return true;
}

static ID3D11ShaderResourceView* aiUploadAttachmentTexture(Application& app, const std::vector<uint8_t>& bytes, int& width, int& height, std::string& error) {
    if (!app.platform.device || bytes.empty()) { error = "图片数据或图形设备不可用"; return nullptr; }
    pr::Image image;
    if (!pr::decodeImageBytes(std::string(bytes.begin(), bytes.end()), image, error) || image.empty()) return nullptr;
    D3D11_TEXTURE2D_DESC desc{}; desc.Width = image.width; desc.Height = image.height; desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; desc.SampleDesc.Count = 1; desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{}; data.pSysMem = image.pixels.data(); data.SysMemPitch = image.width * 4;
    ID3D11Texture2D* texture = nullptr; ID3D11ShaderResourceView* view = nullptr;
    if (FAILED(app.platform.device->CreateTexture2D(&desc, &data, &texture))) { error = "原图纹理创建失败"; return nullptr; }
    if (FAILED(app.platform.device->CreateShaderResourceView(texture, nullptr, &view))) { view = nullptr; error = "图片纹理视图创建失败"; }
    texture->Release(); width = image.width; height = image.height; return view;
}

static void aiReleaseAttachmentPreview(Application& app) {
    auto& ai = app.ai;
    // Draw commands can still reference a texture in the frame where a popup closes.
    if (ai.attachmentPreviewSrv) ai.retiredAttachmentTextures.push_back({ImGui::GetFrameCount(), ai.attachmentPreviewSrv});
    ai.attachmentPreviewSrv = nullptr; ai.attachmentPreviewConversation = nullptr; ai.attachmentPreviewImage.reset(); ai.attachmentPreviewText.reset();
    ai.attachmentPreviewWorkspace = 0; ai.attachmentPreviewRequested = false;
    ai.attachmentPreviewWidth = ai.attachmentPreviewHeight = 0; ai.attachmentPreviewLoaded = false;
    ai.attachmentPreviewError.clear();
}

void releaseAiAttachmentTextures(Application& app) {
    aiReleaseAttachmentPreview(app);
    for (auto& entry : app.ai.thumbnailTextures) if (entry.second.srv) entry.second.srv->Release();
    app.ai.thumbnailTextures.clear(); app.ai.thumbnailTextureBytes = 0;
    for (auto& entry : app.ai.retiredAttachmentTextures) entry.second->Release();
    app.ai.retiredAttachmentTextures.clear();
}

static ID3D11ShaderResourceView* aiThumbnail(Application& app, const std::shared_ptr<const AiImageData>& image) {
    if (!image) return nullptr;
    auto& ai = app.ai; const int frame = ImGui::GetFrameCount();
    auto found = ai.thumbnailTextures.find(image->identity);
    if (found != ai.thumbnailTextures.end()) { found->second.lastFrame = frame; return found->second.srv; }
    const size_t bytes = size_t(image->thumbnailWidth) * image->thumbnailHeight * 4;
    while (ai.thumbnailTextureBytes + bytes > ai.thumbnailTextureBudget) {
        auto oldest = ai.thumbnailTextures.end();
        for (auto it = ai.thumbnailTextures.begin(); it != ai.thumbnailTextures.end(); ++it)
            if (it->second.lastFrame < frame && (oldest == ai.thumbnailTextures.end() || it->second.lastFrame < oldest->second.lastFrame)) oldest = it;
        if (oldest == ai.thumbnailTextures.end()) return nullptr;
        if (oldest->second.srv) oldest->second.srv->Release(); ai.thumbnailTextureBytes -= oldest->second.bytes; ai.thumbnailTextures.erase(oldest);
    }
    AiThumbnailTexture entry; entry.image = image; entry.lastFrame = frame;
    int width = 0, height = 0;
    if (!image->decodeError.empty()) entry.error = image->decodeError;
    else entry.srv = aiUploadAttachmentTexture(app, image->thumbnailData, width, height, entry.error);
    if (entry.srv) { entry.bytes = size_t(width) * height * 4; ai.thumbnailTextureBytes += entry.bytes; ++ai.thumbnailUploads; }
    const auto srv = entry.srv; ai.thumbnailTextures[image->identity] = std::move(entry); return srv;
}

static void aiOpenImage(Application& app, WorkspaceState& st, AiConversation& conversation, const AiAttachment& attachment) {
    aiReleaseAttachmentPreview(app);
    app.ai.attachmentPreviewConversation = &conversation; app.ai.attachmentPreviewImage = attachment.image; app.ai.attachmentPreviewText = attachment.text;
    app.ai.attachmentPreviewName = attachment.name; app.ai.attachmentPreviewWorkspace = st.workspaceId;
    app.ai.attachmentPreviewRequested = true; app.ai.attachmentPreviewFit = true; app.ai.attachmentPreviewPan = {};
}

struct AiContextChip {
    AiAttachment label;
    std::string control, tooltip, count;
    bool* included = nullptr;
};

static std::vector<AiContextChip> aiComposerContext(WorkspaceState& st, AiConversation& conversation) {
    std::vector<AiContextChip> chips;
    if (!st.editDocument || !st.editDocument->hasDocument()) return chips;
    AiContextChip prefab;
    prefab.label.name = st.currentAbs.empty() ? st.currentName : u8path(st.currentAbs).filename().u8string();
    if (prefab.label.name.empty()) prefab.label.name = "未命名预制";
    prefab.control = "ai-context-prefab"; prefab.included = &conversation.includePrefabContext;
    prefab.tooltip = "当前预制：" + (st.currentAbs.empty() ? prefab.label.name : st.currentAbs) + "\n工作目录：" + st.prefabRoot;
    chips.push_back(std::move(prefab));
    const auto selected = aiSelectedNodes(st);
    if (!selected.empty()) {
        auto name = [&](int id) {
            if (const auto* reference = tempReference(st, id)) return reference->name;
            return st.editDocument->doc.arr.at(id).value("_name", std::string("节点 ") + std::to_string(id));
        };
        AiContextChip nodes;
        const int primary = std::find(selected.begin(), selected.end(), st.selection.selectedNodeId) != selected.end()
            ? st.selection.selectedNodeId : selected.front();
        nodes.label.name = name(primary);
        nodes.control = "ai-context-selection"; nodes.included = &conversation.includeSelectionContext;
        if (selected.size() > 1) nodes.count = "×" + std::to_string(selected.size());
        nodes.tooltip = "选中节点（" + std::to_string(selected.size()) + "）：";
        for (int id : selected) nodes.tooltip += "\n" + name(id) + " (#" + std::to_string(id) + ")";
        chips.push_back(std::move(nodes));
    }
    return chips;
}

static float aiAttachmentWidth(const AiAttachment& item, float available, float scale, const std::string& count = {}) {
    const float nameWidth = ImGui::CalcTextSize(item.name.c_str()).x;
    const float countWidth = count.empty() ? 0 : ImGui::CalcTextSize(count.c_str()).x + 4 * scale;
    const float textWidth = std::min(nameWidth + countWidth, ImGui::CalcTextSize("附件名称示").x);
    // 18px icon, padding, and a separate 24px action hit target.
    return std::min(std::max(1.0f, available), std::max(80 * scale, textWidth + 58 * scale));
}

static float aiContextRowHeight(const std::vector<AiContextChip>& context, float available, float scale) {
    if (context.empty()) return 0;
    float total = 0;
    for (const auto& chip : context) {
        if (total > 0) total += 6 * scale;
        total += aiAttachmentWidth(chip.label, available, scale, chip.count);
    }
    return 28 * scale + (total > available ? ImGui::GetStyle().ScrollbarSize : 0);
}

static float aiAttachmentRowHeight(const AiConversation& conversation, float available, float scale) {
    if (conversation.draftAttachments.empty()) return 0;
    float total = 0;
    for (const auto& item : conversation.draftAttachments) {
        if (total > 0) total += 6 * scale;
        total += aiAttachmentWidth(item, available, scale);
    }
    return 28 * scale + (total > available ? ImGui::GetStyle().ScrollbarSize : 0);
}

static void aiDrawAttachmentChip(Application& app, WorkspaceState& st, AiConversation& conversation, const AiAttachment& item,
                            float width, bool history, uint64_t messageId, bool& remove, const AiContextChip* context = nullptr) {
    const auto image = item.image;
    const float s = app.theme.scale, height = 28 * s;
    const float actionWidth = std::min(24 * s, width * .4f), bodyWidth = width - actionWidth;
    const auto origin = ImGui::GetCursorScreenPos();
    if (context) ImGui::PushID(context->control.c_str());
    ImGui::PushID(static_cast<int>(item.id)); ImGui::BeginGroup();
    const bool visible = ImGui::IsRectVisible(ImVec2(width, height));
    const auto texture = visible ? aiThumbnail(app, image) : nullptr;
    const bool clicked = ImGui::InvisibleButton("image", ImVec2(bodyWidth, height));
    const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const std::string control = context ? context->control : history ? "ai-history-image:" + std::to_string(messageId) + ":" + std::to_string(item.id) : "ai-attachment:" + std::to_string(item.id);
    recordUiControl(st, control);
    const bool hovered = ImGui::IsItemHovered();
    if (visible) {
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, ImVec2(min.x + width, max.y), ImGui::GetColorU32(palette::kButton), 4 * s);
        if (hovered) draw->AddRectFilled(min, max, ImGui::GetColorU32(palette::kButtonHover), 4 * s, ImDrawFlags_RoundCornersLeft);
        draw->PushClipRect(min, max, true);
        const ImVec2 icon(min.x + 6 * s, min.y + 5 * s);
        if (texture && image && image->width > 0 && image->height > 0) {
            const float fit = std::min(18 * s / image->width, 18 * s / image->height);
            const ImVec2 size(image->width * fit, image->height * fit);
            const ImVec2 p(icon.x + (18 * s - size.x) * .5f, icon.y + (18 * s - size.y) * .5f);
            draw->AddImage(reinterpret_cast<ImTextureID>(texture), p, ImVec2(p.x + size.x, p.y + size.y));
        } else {
            const auto color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            draw->AddRect(ImVec2(icon.x + 3 * s, icon.y + s), ImVec2(icon.x + 15 * s, icon.y + 17 * s), color, 2 * s, 0, s);
            draw->AddLine(ImVec2(icon.x + 6 * s, icon.y + 7 * s), ImVec2(icon.x + 12 * s, icon.y + 7 * s), color, s);
            draw->AddLine(ImVec2(icon.x + 6 * s, icon.y + 11 * s), ImVec2(icon.x + 12 * s, icon.y + 11 * s), color, s);
        }
        const ImVec2 namePos(min.x + 30 * s, min.y + (height - ImGui::GetTextLineHeight()) * .5f);
        const float countWidth = context && !context->count.empty() ? ImGui::CalcTextSize(context->count.c_str()).x + 4 * s : 0;
        const float nameEnd = max.x - 4 * s - countWidth;
        if (context && !*context->included) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        if (nameEnd > namePos.x)
            ImGui::RenderTextEllipsis(draw, namePos, ImVec2(nameEnd, max.y), nameEnd, item.name.c_str(), nullptr, nullptr);
        if (countWidth > 0) draw->AddText(ImVec2(nameEnd + 4 * s, namePos.y), ImGui::GetColorU32(ImGuiCol_Text), context->count.c_str());
        if (context && !*context->included) ImGui::PopStyleColor();
        draw->PopClipRect();
    }
    if (hovered) {
        ImGui::BeginTooltip();
        if (context) {
            ImGui::TextUnformatted(context->tooltip.c_str());
            ImGui::TextDisabled("%s", *context->included ? "自动附加已开启" : "自动附加已关闭");
            ImGui::TextUnformatted(*context->included ? "点击停止自动附加（后续消息生效）" : "点击恢复自动附加（后续消息生效）");
        } else {
            ImGui::TextUnformatted(item.name.c_str());
            if (image && image->width > 0) ImGui::TextDisabled("%d × %d · %zu B", image->width, image->height, image->data.size());
            else ImGui::TextDisabled("%s · %zu B", item.mime.c_str(), item.text ? item.text->size() : (image ? image->data.size() : 0));
        }
        ImGui::EndTooltip();
    }
    if (!context && ImGui::BeginPopupContextItem("attachment-menu")) {
        if (ImGui::MenuItem("查看附件")) aiOpenImage(app, st, conversation, item);
        if (history && ImGui::MenuItem("加入草稿")) reuseAiAttachment(conversation, item);
        const auto found = image ? app.ai.thumbnailTextures.find(image->identity) : app.ai.thumbnailTextures.end();
        if (found != app.ai.thumbnailTextures.end() && !found->second.error.empty()) {
            ImGui::TextWrapped("%s", found->second.error.c_str());
            if (ImGui::MenuItem("重试缩略图")) app.ai.thumbnailTextures.erase(found);
        }
        ImGui::EndPopup();
    }
    if (clicked && !context) aiOpenImage(app, st, conversation, item);
    ImGui::SameLine(0, 0);
    const bool action = ImGui::InvisibleButton("action", ImVec2(actionWidth, height));
    recordUiControl(st, context ? context->control + "-toggle" : history ? "ai-history-reuse:" + std::to_string(messageId) + ":" + std::to_string(item.id)
                               : "ai-attachment-remove:" + std::to_string(item.id));
    if (action || (context && clicked)) { if (context) *context->included = !*context->included; else if (history) reuseAiAttachment(conversation, item); else remove = true; }
    const bool actionHovered = ImGui::IsItemHovered();
    if (actionHovered) ImGui::SetTooltip("%s", context ? (*context->included ? "点击停止自动附加（后续消息生效）" : "点击恢复自动附加（后续消息生效）") : history ? "加入草稿" : "移除附件");
    if (visible) {
        auto* draw = ImGui::GetWindowDrawList();
        if (actionHovered) draw->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetColorU32(palette::kButtonHover), 4 * s, ImDrawFlags_RoundCornersRight);
        const ImVec2 center(origin.x + width - actionWidth * .5f, origin.y + height * .5f);
        const auto color = ImGui::GetColorU32(actionHovered || (context && *context->included) ? ImGuiCol_Text : ImGuiCol_TextDisabled);
        const float r = std::min(4 * s, actionWidth * .25f);
        if (context) {
            const float rx = r * 1.6f, ry = r;
            draw->AddBezierCubic(ImVec2(center.x - rx, center.y), ImVec2(center.x - r * .5f, center.y - ry * 1.6f),
                ImVec2(center.x + r * .5f, center.y - ry * 1.6f), ImVec2(center.x + rx, center.y), color, s);
            draw->AddBezierCubic(ImVec2(center.x - rx, center.y), ImVec2(center.x - r * .5f, center.y + ry * 1.6f),
                ImVec2(center.x + r * .5f, center.y + ry * 1.6f), ImVec2(center.x + rx, center.y), color, s);
            if (*context->included) draw->AddCircleFilled(center, r * .45f, color);
            else draw->AddLine(ImVec2(center.x - rx, center.y + ry * 1.4f), ImVec2(center.x + rx, center.y - ry * 1.4f), color, 1.4f * s);
        } else if (history) {
            draw->AddLine(ImVec2(center.x - r, center.y), ImVec2(center.x + r, center.y), color, s);
            draw->AddLine(ImVec2(center.x, center.y - r), ImVec2(center.x, center.y + r), color, s);
        } else {
            draw->AddLine(ImVec2(center.x - r, center.y - r), ImVec2(center.x + r, center.y + r), color, s);
            draw->AddLine(ImVec2(center.x - r, center.y + r), ImVec2(center.x + r, center.y - r), color, s);
        }
        draw->AddRect(origin, ImVec2(origin.x + width, origin.y + height), ImGui::GetColorU32(ImGuiCol_Border), 4 * s, 0, s);
    }
    ImGui::EndGroup(); ImGui::PopID();
    if (context) ImGui::PopID();
}

static void aiDrawContextRow(Application& app, WorkspaceState& st, AiConversation& conversation, const std::vector<AiContextChip>& context) {
    if (context.empty()) return;
    const float available = ImGui::GetContentRegionAvail().x;
    const float height = aiContextRowHeight(context, available, app.theme.scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("ai-auto-context", ImVec2(0, height), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    for (size_t i = 0; i < context.size(); ++i) {
        if (i) ImGui::SameLine(0, 6 * app.theme.scale);
        const auto& chip = context[i];
        bool ignored = false;
        aiDrawAttachmentChip(app, st, conversation, chip.label, aiAttachmentWidth(chip.label, available, app.theme.scale, chip.count), false, 0, ignored, &chip);
    }
    ImGui::EndChild(); recordUiControl(st, "ai-auto-context");
    ImGui::PopStyleVar();
}

static void aiDrawAttachmentRow(Application& app, WorkspaceState& st, AiConversation& conversation) {
    if (conversation.draftAttachments.empty()) return;
    const float available = ImGui::GetContentRegionAvail().x;
    const float height = aiAttachmentRowHeight(conversation, available, app.theme.scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("ai-attachments", ImVec2(0, height), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    for (size_t i = 0; i < conversation.draftAttachments.size(); ++i) {
        if (i) ImGui::SameLine(0, 6 * app.theme.scale);
        const float width = aiAttachmentWidth(conversation.draftAttachments[i], available, app.theme.scale);
        bool remove = false; aiDrawAttachmentChip(app, st, conversation, conversation.draftAttachments[i], width, false, 0, remove);
        if (remove) { conversation.draftAttachments.erase(conversation.draftAttachments.begin() + i); conversation.attachmentNotice.clear(); break; }
    }
    ImGui::EndChild(); recordUiControl(st, "ai-attachments");
    ImGui::PopStyleVar();
}

static void aiDrawHistoryImages(Application& app, WorkspaceState& st, AiConversation& conversation, const AiMessage& message) {
    const float available = ImGui::GetContentRegionAvail().x, gap = 6 * app.theme.scale;
    float used = 0;
    for (size_t i = 0; i < message.attachments.size(); ++i) {
        const float width = aiAttachmentWidth(message.attachments[i], available, app.theme.scale);
        if (i && used + gap + width <= available) { ImGui::SameLine(0, gap); used += gap; }
        else used = 0;
        bool ignored = false; aiDrawAttachmentChip(app, st, conversation, message.attachments[i], width, true, message.id, ignored);
        used += width;
    }
}

static WorkspaceState* aiComposerWorkspace(Application& app) {
    if (!app.ai.composerWorkspace || !ImGui::GetCurrentContext()) return nullptr;
    auto* workspace = workspaceById(app, app.ai.composerWorkspace);
    if (!workspace || !workspace->panels.aiPanelSelected || workspace->panels.listPanelCollapsed ||
        app.svn.visible || &activeWorkspace(app, *workspace) != workspace) return nullptr;
    return workspace;
}

static std::vector<std::string> aiDropPaths(HDROP drop) {
    std::vector<std::string> paths;
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::vector<wchar_t> buffer(size_t(length) + 1);
        if (length && DragQueryFileW(drop, i, buffer.data(), UINT(buffer.size())) == length)
            paths.push_back(std::filesystem::path(std::wstring(buffer.data(), length)).u8string());
    }
    return paths;
}

bool aiHandleDropFiles(Application& app, HDROP drop, POINT point) {
    auto* workspace = aiComposerWorkspace(app);
    if (!workspace) return false;
    const auto bounds = app.ai.composerBounds;
    if (point.x < bounds.x || point.y < bounds.y || point.x > bounds.z || point.y > bounds.w) return false;
    auto& conversation = aiConversation(app, *workspace);
    // A blocked composer still owns its drop: never fall through to reference import.
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        conversation.attachmentNotice = "请先关闭弹窗，再添加附件"; return true;
    }
    aiAppendFiles(conversation, aiDropPaths(drop)); return true;
}

bool aiHandlePaste(Application& app) {
    auto* workspace = aiComposerWorkspace(app);
    if (!workspace) return false;
    if (app.ai.pasteConsumedFrame == ImGui::GetFrameCount()) return true;
    auto& conversation = aiConversation(app, *workspace);
    if (ImGui::GetActiveID() != conversation.inputId ||
        ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return false;
    std::vector<std::string> paths;
    bool fileClipboard = false;
    if (IsClipboardFormatAvailable(CF_HDROP) && OpenClipboard(app.platform.window)) {
        if (auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP))) { paths = aiDropPaths(drop); fileClipboard = true; }
        CloseClipboard();
    }
    if (!fileClipboard) {
        const auto* text = ImGui::GetClipboardText();
        if (text) paths = prefab_ai::parseAttachmentPaths(text);
        // Text paths become attachments only when the entire list identifies
        // supported files. Leave directories and other references as text.
        for (const auto& path : paths) {
            if (prefab_ai::fileAttachmentMime(path).empty()) return false;
            std::error_code ec;
            if (!std::filesystem::is_regular_file(std::filesystem::u8path(path), ec)) return false;
        }
    }
    if (fileClipboard || !paths.empty()) aiAppendFiles(conversation, paths);
    else {
        pr::Image image; std::string error;
        if (!captureClipboardImage(image, error) || image.empty()) return false;
        aiAppendImageAttachment(conversation, image, "剪贴板截图.png");
    }
    app.ai.pasteConsumedFrame = ImGui::GetFrameCount(); return true;
}

void drawAiAttachmentPreview(Application& app, WorkspaceState& st) {
    auto& ai = app.ai; const int frame = ImGui::GetFrameCount();
    for (auto it = ai.retiredAttachmentTextures.begin(); it != ai.retiredAttachmentTextures.end();) {
        if (it->first < frame) { it->second->Release(); it = ai.retiredAttachmentTextures.erase(it); } else ++it;
    }
    for (auto it = ai.thumbnailTextures.begin(); it != ai.thumbnailTextures.end();) {
        if (it->second.image.expired() && it->second.lastFrame < frame) {
            if (it->second.srv) it->second.srv->Release(); ai.thumbnailTextureBytes -= it->second.bytes; it = ai.thumbnailTextures.erase(it);
        } else ++it;
    }
    bool invalid = false;
    if (ai.attachmentPreviewConversation) {
        invalid = ai.attachmentPreviewWorkspace != st.workspaceId || !st.panels.aiPanelSelected ||
            &aiConversation(app, st) != ai.attachmentPreviewConversation;
        for (const auto& request : app.session.requests)
            if (request.kind == "activate" || request.kind == "activate-directory" ||
                ((request.kind == "new" || request.kind == "new-prefab" || request.kind == "new-directory") && request.activate) ||
                (request.kind == "close" && request.id == ai.attachmentPreviewWorkspace)) invalid = true;
    }
    const auto popupId = ImGui::GetID("附件预览###ai-attachment-preview");
    if (invalid) {
        for (int i = 0; i < GImGui->OpenPopupStack.Size; ++i) if (GImGui->OpenPopupStack[i].PopupId == popupId) { ImGui::ClosePopupToLevel(i, true); break; }
        aiReleaseAttachmentPreview(app); return;
    }
    if (!ai.attachmentPreviewConversation) return;
    if (ai.attachmentPreviewRequested) { ImGui::OpenPopup("附件预览###ai-attachment-preview"); ai.attachmentPreviewRequested = false; }
    bool open = true;
    const auto* viewport = ImGui::GetMainViewport(); const auto work = viewport->WorkSize;
    ImGui::SetNextWindowSize(ImVec2(work.x * .75f, work.y * .75f), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + work.x * .5f, viewport->WorkPos.y + work.y * .5f), ImGuiCond_Appearing, ImVec2(.5f,.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(520.0f,work.x*.9f),std::min(380.0f,work.y*.9f)), ImVec2(work.x*.95f,work.y*.95f));
    if (!ImGui::BeginPopupModal("附件预览###ai-attachment-preview", &open, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        if (!ImGui::IsPopupOpen("附件预览###ai-attachment-preview")) aiReleaseAttachmentPreview(app);
        return;
    }
    const auto image = ai.attachmentPreviewImage;
    if (ai.attachmentPreviewText) {
        ImGui::TextWrapped("%s · %zu B", ai.attachmentPreviewName.c_str(), ai.attachmentPreviewText->size());
        if (ImGui::Button("加入草稿")) {
            AiAttachment attachment; attachment.name = ai.attachmentPreviewName;
            attachment.text = ai.attachmentPreviewText; attachment.mime = prefab_ai::fileAttachmentMime(attachment.name);
            reuseAiAttachment(*ai.attachmentPreviewConversation, attachment);
        }
        recordUiControl(st, "ai-text-reuse"); ImGui::SameLine();
        if (ImGui::Button("关闭")) open = false;
        recordUiControl(st, "ai-text-close");
        if (!ai.attachmentPreviewConversation->attachmentNotice.empty()) ImGui::TextWrapped("%s", ai.attachmentPreviewConversation->attachmentNotice.c_str());
        ImGui::BeginChild("attachment-text", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
        ImGui::TextUnformatted(ai.attachmentPreviewText->c_str());
        ImGui::EndChild(); recordUiControl(st, "ai-text-content");
        if (ui::consumeModalEscape()) open = false;
        if (!open) { ImGui::CloseCurrentPopup(); aiReleaseAttachmentPreview(app); }
        ImGui::EndPopup(); return;
    }
    ImGui::TextWrapped("%s", ai.attachmentPreviewName.c_str());
    if (ImGui::Button("适应窗口")) { ai.attachmentPreviewFit = true; ai.attachmentPreviewPan = {}; }
    recordUiControl(st, "ai-image-fit"); ImGui::SameLine();
    if (ImGui::Button("100%")) { ai.attachmentPreviewFit = false; ai.attachmentPreviewZoom = 1; ai.attachmentPreviewPan = {}; }
    recordUiControl(st, "ai-image-actual"); ImGui::SameLine();
    if (ImGui::Button("加入草稿")) {
        AiAttachment attachment; attachment.name = ai.attachmentPreviewName; attachment.image = image;
        if (image) attachment.mime = image->mime; reuseAiAttachment(*ai.attachmentPreviewConversation, attachment);
    }
    recordUiControl(st, "ai-image-reuse"); ImGui::SameLine();
    if (ImGui::Button("关闭")) open = false;
    recordUiControl(st, "ai-image-close");
    if (image) ImGui::Text("%d × %d · %.0f%%", image->width, image->height, ai.attachmentPreviewZoom * 100);
    if (!ai.attachmentPreviewConversation->attachmentNotice.empty()) ImGui::TextWrapped("%s", ai.attachmentPreviewConversation->attachmentNotice.c_str());
    if (ui::consumeModalEscape()) open = false;
    if (open && !ai.attachmentPreviewLoaded) {
        ai.attachmentPreviewError.clear();
        if (image) ai.attachmentPreviewSrv = aiUploadAttachmentTexture(app, image->data, ai.attachmentPreviewWidth, ai.attachmentPreviewHeight, ai.attachmentPreviewError);
        else ai.attachmentPreviewError = "图片数据不可用";
        ai.attachmentPreviewLoaded = true;
    }
    if (open && !ai.attachmentPreviewSrv) {
        ImGui::TextWrapped("%s", ai.attachmentPreviewError.c_str());
        if (ImGui::Button("重试")) ai.attachmentPreviewLoaded = false;
        recordUiControl(st, "ai-image-retry");
    } else if (open) {
        const ImVec2 area(std::max(1.0f, ImGui::GetContentRegionAvail().x), std::max(1.0f, ImGui::GetContentRegionAvail().y));
        const auto origin = ImGui::GetCursorScreenPos(); const ImVec2 center(origin.x + area.x * .5f, origin.y + area.y * .5f);
        const auto fb = ImGui::GetIO().DisplayFramebufferScale;
        const float w = ai.attachmentPreviewWidth / std::max(1.0f, fb.x), h = ai.attachmentPreviewHeight / std::max(1.0f, fb.y);
        ai.attachmentPreviewArea = area; ai.attachmentPreviewFitZoom = std::min(1.0f, std::min(area.x / w, area.y / h));
        auto& zoom = ai.attachmentPreviewZoom; auto& pan = ai.attachmentPreviewPan;
        zoom = ai.attachmentPreviewFit ? ai.attachmentPreviewFitZoom : std::clamp(zoom, ai.attachmentPreviewFitZoom, 8.0f);
        ImGui::InvisibleButton("image-canvas", area, ImGuiButtonFlags_MouseButtonLeft); recordUiControl(st, "ai-image-canvas");
        const auto& io = ImGui::GetIO();
        if (ImGui::IsItemHovered() && io.MouseWheel != 0) {
            ImGui::SetKeyOwner(ImGuiKey_MouseWheelY, ImGui::GetItemID());
            const float next = std::clamp(zoom * std::pow(1.2f, io.MouseWheel), ai.attachmentPreviewFitZoom, 8.0f);
            const float ratio = next / zoom;
            pan.x = io.MousePos.x - center.x - (io.MousePos.x - center.x - pan.x) * ratio;
            pan.y = io.MousePos.y - center.y - (io.MousePos.y - center.y - pan.y) * ratio;
            zoom = next; ai.attachmentPreviewFit = zoom == ai.attachmentPreviewFitZoom;
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) { pan.x += io.MouseDelta.x; pan.y += io.MouseDelta.y; }
        const ImVec2 size(w * zoom, h * zoom);
        const float dx = std::max(0.0f, (size.x - area.x) * .5f), dy = std::max(0.0f, (size.y - area.y) * .5f);
        pan.x = std::clamp(pan.x, -dx, dx); pan.y = std::clamp(pan.y, -dy, dy);
        const ImVec2 p(center.x - size.x*.5f + pan.x, center.y - size.y*.5f + pan.y);
        auto* draw = ImGui::GetWindowDrawList(); draw->PushClipRect(origin, ImVec2(origin.x+area.x,origin.y+area.y),true);
        draw->AddImage(reinterpret_cast<ImTextureID>(ai.attachmentPreviewSrv), p, ImVec2(p.x+size.x,p.y+size.y)); draw->PopClipRect();
    }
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

struct AiComposerInput {
    Application& app;
    AiConversation& conversation;
    int completionCursor = -1, selectionStart = 0, selectionEnd = 0;
    bool restoreAfterModel = false;
};

static void aiTrackCommandCaret(AiCommandCaret& caret, const ImGuiInputTextCallbackData* data) {
    if (!caret || caret.waitForModel) return;
    const std::string text(data->Buf, data->BufTextLen);
    const auto token = prefab_ai::completionToken(text, data->CursorPos);
    // Only command-query edits belong to this interaction. Editing/moving into
    // the body invalidates the saved caret rather than restoring a stale offset.
    if (!token || token.trigger != "/" || token.begin != caret.tokenBegin ||
        data->SelectionStart > token.end || data->SelectionEnd > token.end ||
        text.compare(0, token.begin, caret.text, 0, caret.tokenBegin) != 0 ||
        text.substr(token.end) != caret.text.substr(caret.tokenEnd)) {
        caret = {}; return;
    }
    if (text != caret.text) {
        caret.replace(caret.tokenBegin, caret.tokenEnd, token.end - token.begin);
        caret.text = text; caret.tokenEnd = token.end;
    }
}

static void aiRestoreCommandCaret(ImGuiInputTextCallbackData* data, const AiCommandCaret& caret) {
    data->CursorPos = std::clamp(caret.cursor, 0, data->BufTextLen);
    data->SelectionStart = std::clamp(caret.selectionStart, 0, data->BufTextLen);
    data->SelectionEnd = std::clamp(caret.selectionEnd, 0, data->BufTextLen);
}

static int aiComposerInputCallback(ImGuiInputTextCallbackData* data) {
    auto& context = *static_cast<AiComposerInput*>(data->UserData);
    auto& conversation = context.conversation;
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        conversation.input.resize(data->BufTextLen); data->Buf = conversation.input.data();
        return 0;
    }
    if (data->EventFlag == ImGuiInputTextFlags_CallbackEdit) {
        conversation.inputHistoryPosition = -1;
        if (!conversation.requestSlashCommand) aiTrackCommandCaret(conversation.commandCaret, data);
        return 0;
    }
    if (context.completionCursor >= 0) {
        // Multiline InputText reclaims the arrow keys after our menu handles
        // them. Restore the caret before filtering so navigation cannot move
        // into the draft or close the command menu.
        data->CursorPos = context.completionCursor;
        data->SelectionStart = context.selectionStart;
        data->SelectionEnd = context.selectionEnd;
        context.completionCursor = -1;
    }
    if (context.restoreAfterModel && conversation.commandCaret) {
        if (conversation.commandCaret.text == std::string(data->Buf, data->BufTextLen))
            aiRestoreCommandCaret(data, conversation.commandCaret);
        conversation.commandCaret = {};
    }
    if (conversation.requestSlashCommand && !aiImeComposing(context.app)) {
        // Update the active ImGui buffer as well as the draft, preserving its text.
        int begin = 0;
        while (begin < data->BufTextLen && prefab_ai::completionSpace(data->Buf[begin])) ++begin;
        if (begin == data->BufTextLen || data->Buf[begin] != '/') {
            const char* prefix = data->BufTextLen == 0 ? "/" : "/ ";
            if (conversation.commandCaret) conversation.commandCaret.replace(0, 0, int(strlen(prefix)));
            data->InsertChars(0, prefix);
            begin = 0;
        }
        data->CursorPos = data->SelectionStart = data->SelectionEnd = begin + 1;
        if (conversation.commandCaret) {
            auto& caret = conversation.commandCaret;
            caret.text.assign(data->Buf, data->BufTextLen);
            const auto token = prefab_ai::completionToken(caret.text, data->CursorPos);
            caret.tokenBegin = token.begin; caret.tokenEnd = token.end;
        }
        conversation.requestSlashCommand = false;
        conversation.completionApply = conversation.completionExecute = false;
        conversation.completionDismissed.clear();
        conversation.completionIndex = 0;
        conversation.completionScroll = true;
        conversation.inputHistoryPosition = -1;
    } else if (!conversation.completionApply) aiTrackCommandCaret(conversation.commandCaret, data);
    if(conversation.completionApply && !conversation.completionItems.empty() && conversation.completionToken) {
        const auto entry=conversation.completionItems[conversation.completionIndex];
        const auto token=conversation.completionToken;
        const bool execute=entry.kind==prefab_ai::CompletionKind::Local && conversation.completionExecute;
        int removeEnd = token.end;
        if (execute) {
            const std::string word(data->Buf + token.begin + 1, data->Buf + token.end);
            // A slash typed immediately before existing prose must not turn
            // the text to the right of the caret into disposable command text.
            if (!prefab_ai::localCommand(word)) removeEnd = token.begin + 1 + int(token.query.size());
            if (removeEnd < data->BufTextLen && data->Buf[removeEnd] == ' ') ++removeEnd;
        }
        data->DeleteChars(token.begin,removeEnd-token.begin);
        const auto insertion=execute?std::string():entry.isSkill()?(token.trigger=="$"?"$":"/skill:")+entry.name+" ":entry.trigger+entry.name+" ";
        data->InsertChars(token.begin,insertion.c_str());
        data->CursorPos=data->SelectionStart=data->SelectionEnd=token.begin+int(insertion.size());
        if (conversation.commandCaret) {
            auto& caret = conversation.commandCaret;
            caret.replace(token.begin, removeEnd, int(insertion.size()));
            if (!(execute && entry.name == "new")) aiRestoreCommandCaret(data, caret);
            if (execute && entry.name == "model") {
                caret.text.assign(data->Buf, data->BufTextLen); caret.waitForModel = true;
            } else caret = {};
        }
        conversation.completionDismissed = std::string(data->Buf, data->BufTextLen) + "|" + std::to_string(data->CursorPos);
        if(execute) conversation.pendingLocalCommand=entry.name;
        if(entry.isSkill()) {
            auto& refs=conversation.selectedSkillReferences;
            refs.erase(std::remove_if(refs.begin(),refs.end(),[&](const auto& ref){return ref.name==entry.name;}),refs.end());
            refs.push_back(entry);
        }
        conversation.completionOpen=false; conversation.completionApply=false; conversation.completionExecute=false;
        conversation.inputHistoryPosition=-1;
        return 0;
    }
    if(!aiImeComposing(context.app)) {
        const std::string text(data->Buf,data->BufTextLen);
        const auto token=prefab_ai::completionToken(text,data->CursorPos);
        const auto signature=text+"|"+std::to_string(data->CursorPos);
        auto items=prefab_ai::filterCompletions(prefab_ai::completionCatalog(context.app.ai.preferences[context.app.ai.provider].completions),token);
        if(token.query!=conversation.completionToken.query || token.trigger!=conversation.completionToken.trigger || token.begin!=conversation.completionToken.begin ||
           items!=conversation.completionItems || (!conversation.completionOpen && bool(token) && signature!=conversation.completionDismissed)) {
            conversation.completionIndex=0; conversation.completionScroll=true;
        }
        conversation.completionToken=token;
        conversation.completionItems=std::move(items);
        conversation.completionIndex=std::clamp(conversation.completionIndex,0,std::max(0,int(conversation.completionItems.size())-1));
        conversation.completionOpen=bool(token) && signature!=conversation.completionDismissed;
        if(conversation.completionOpen) return 0;
    } else conversation.completionOpen=false;
    const auto& io = ImGui::GetIO();
    if (aiImeComposing(context.app) || io.KeyCtrl || io.KeyShift || io.KeyAlt || io.KeySuper) return 0;
    const int direction = ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? -1 : ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? 1 : 0;
    const auto& history = context.app.ai.inputHistory;
    if (!direction || history.empty()) return 0;
    int position = conversation.inputHistoryPosition;
    if (position < 0) {
        if (data->BufTextLen != 0 || direction > 0) return 0;
        position = int(history.size());
    }
    position = std::clamp(position + direction, 0, int(history.size()));
    // Multiline inputs cannot use CallbackHistory. Replace the buffer after
    // normal cursor handling, and leave the caret at the end of each recall.
    data->DeleteChars(0, data->BufTextLen);
    if (position < int(history.size())) data->InsertChars(0, history[position].c_str());
    data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
    conversation.inputHistoryPosition = position < int(history.size()) ? position : -1;
    return 0;
}

static bool aiCompletionKeys(Application& app,AiConversation& conversation,AiComposerInput& input) {
    if(!conversation.completionOpen || aiImeComposing(app)) return false;
    const auto owner=ImGui::GetID("ai-completion-keys");
    bool consumed=false;
    for(const auto key:{ImGuiKey_UpArrow,ImGuiKey_DownArrow,ImGuiKey_Enter,ImGuiKey_KeypadEnter,ImGuiKey_Tab,ImGuiKey_Escape}) {
        if(conversation.completionItems.empty() && key!=ImGuiKey_Escape) continue;
        const bool arrow = key == ImGuiKey_UpArrow || key == ImGuiKey_DownArrow;
        if(ImGui::IsKeyPressed(key,arrow)) {
            consumed=true;
            if (arrow) if (auto* state = ImGui::GetInputTextState(conversation.inputId)) {
                input.completionCursor = state->GetCursorPos();
                input.selectionStart = state->GetSelectionStart();
                input.selectionEnd = state->GetSelectionEnd();
            }
            if(key==ImGuiKey_Escape) {
                auto* state=ImGui::GetInputTextState(conversation.inputId);
                const int cursor=state?state->GetCursorPos():conversation.completionToken.end;
                conversation.completionDismissed=conversation.input+"|"+std::to_string(cursor);
                conversation.completionOpen=false;
                conversation.commandCaret = {};
            } else if(!conversation.completionItems.empty()) {
                if(key==ImGuiKey_UpArrow) conversation.completionIndex=(conversation.completionIndex+int(conversation.completionItems.size())-1)%conversation.completionItems.size();
                else if(key==ImGuiKey_DownArrow) conversation.completionIndex=(conversation.completionIndex+1)%conversation.completionItems.size();
                else {conversation.completionApply=true;conversation.completionExecute=key!=ImGuiKey_Tab;}
                if(key==ImGuiKey_UpArrow || key==ImGuiKey_DownArrow) conversation.completionScroll=true;
            }
        }
        ImGui::SetKeyOwner(key,owner,ImGuiInputFlags_LockThisFrame);
    }
    return consumed;
}

static void aiDrawCompletions(Application& app,WorkspaceState& st,AiConversation& conversation,ImVec2 inputMin,float width,bool inputFocused,bool slashHovered) {
    if(!conversation.completionOpen || aiImeComposing(app)) return;
    auto& pref=app.ai.preferences[app.ai.provider];
    if(pref.completionsLoaded && GetTickCount64()-pref.completionUpdatedAt>30000) aiDiscover(app,st,true);
    const float height=std::min(240.0f*app.theme.scale,ImGui::GetTextLineHeightWithSpacing()*(std::min<size_t>(6,conversation.completionItems.size())*2+2));
    const auto* viewport=ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(inputMin.x,std::max(viewport->WorkPos.y,inputMin.y-height)));
    ImGui::SetNextWindowSize(ImVec2(width,height));
    ImGui::PushID(&conversation);
    if(ImGui::Begin("命令与技能###ai-native-completions",nullptr,ImGuiWindowFlags_NoTitleBar|ImGuiWindowFlags_NoMove|ImGuiWindowFlags_NoResize|ImGuiWindowFlags_NoSavedSettings|ImGuiWindowFlags_NoFocusOnAppearing|ImGuiWindowFlags_NoNav)) {
        if(conversation.completionItems.empty()) {
            const auto message=!pref.completionError.empty()?pref.completionError:!pref.discoveryError.empty()?pref.discoveryError:!pref.completionsLoaded?"正在读取当前 CLI 的命令与技能…":"当前通道没有匹配的可调用命令或技能";
            ImGui::TextWrapped("%s",message.c_str());
        }
        for(size_t i=0;i<conversation.completionItems.size();++i) {
            const auto& item=conversation.completionItems[i];
            ImGui::PushID(item.id.c_str());
            const auto row=ImGui::GetCursorScreenPos();
            const auto label=item.isSkill()?"/skill:"+item.name:item.trigger+item.name;
            if(ImGui::Selectable(("##"+item.id).c_str(),int(i)==conversation.completionIndex,0,ImVec2(0,ImGui::GetTextLineHeight()))) {
                conversation.completionIndex=int(i); conversation.completionApply=true; conversation.completionExecute=true; conversation.focusInput=true;
            }
            recordUiControl(st,"ai-completion:"+item.id);
            auto* draw=ImGui::GetWindowDrawList();
            if(item.isSkill()) {
                draw->AddText(row,ImGui::GetColorU32(ImGuiCol_TextDisabled),"/skill:");
                draw->AddText(ImVec2(row.x+ImGui::CalcTextSize("/skill:").x,row.y),ImGui::GetColorU32(ImGuiCol_Text),item.name.c_str());
            } else draw->AddText(row,ImGui::GetColorU32(ImGuiCol_Text),label.c_str());
            if(int(i)==conversation.completionIndex && conversation.completionScroll) ImGui::SetScrollHereY(i==0?0.0f:0.5f);
            if(ImGui::IsItemHovered() && !item.path.empty()) ImGui::SetTooltip("%s",item.path.c_str());
            if(!item.description.empty()) ImGui::TextDisabled("%s",item.description.c_str());
            ImGui::PopID();
        }
        conversation.completionScroll=false;
        conversation.completionScrollY=ImGui::GetScrollY(); conversation.completionScrollMaxY=ImGui::GetScrollMaxY();
        recordUiControl(st,"ai-completions");
#ifdef EDITOR_ENABLE_GUI_TESTS
        const auto windowPos=ImGui::GetWindowPos(),windowSize=ImGui::GetWindowSize();
        st.automation.testControls["ai-completions"]=ImVec4(windowPos.x,windowPos.y,windowPos.x+windowSize.x,windowPos.y+windowSize.y);
#endif
        if(ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && !inputFocused && !slashHovered) {
            conversation.completionOpen=false; conversation.commandCaret = {};
        }
    }
    ImGui::End(); ImGui::PopID();
}

static bool aiTextField(const char* label, std::string& text) {
    return ImGui::InputText(label, text.data(), text.capacity() + 1, ImGuiInputTextFlags_CallbackResize, aiResizeText, &text);
}

static float aiMenuButtonWidth(const char* label) {
    return ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetFontSize();
}

static bool aiAttachmentButton(float width) {
    const bool pressed = ImGui::Button("##ai-attach-file", ImVec2(width, 0));
    const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    const float size = ImGui::GetFontSize() * 0.95f, unit = size / 24.0f;
    const ImVec2 origin((min.x + max.x - size) * 0.5f, (min.y + max.y - size) * 0.5f);
    const auto point = [&](float x, float y) { return ImVec2(origin.x + x * unit, origin.y + y * unit); };
    const ImU32 color = ImGui::GetColorU32(ImGui::IsItemHovered() || ImGui::IsItemActive() ? ImGuiCol_Text : ImGuiCol_TextDisabled);
    auto* draw = ImGui::GetWindowDrawList();
    // An open, rounded paperclip outline stays crisp at every UI scale without
    // relying on an emoji font or embedding the reference image's background.
    draw->PathLineTo(point(21.44f, 11.05f));
    draw->PathLineTo(point(12.25f, 20.24f));
    draw->PathBezierCubicCurveTo(point(9.91f, 22.58f), point(6.11f, 22.58f), point(3.76f, 20.24f));
    draw->PathBezierCubicCurveTo(point(1.42f, 17.9f), point(1.42f, 14.1f), point(3.76f, 11.75f));
    draw->PathLineTo(point(12.95f, 2.56f));
    draw->PathBezierCubicCurveTo(point(14.51f, 1.0f), point(17.05f, 1.0f), point(18.61f, 2.56f));
    draw->PathBezierCubicCurveTo(point(20.17f, 4.12f), point(20.17f, 6.66f), point(18.61f, 8.22f));
    draw->PathLineTo(point(9.42f, 17.41f));
    draw->PathBezierCubicCurveTo(point(8.64f, 18.19f), point(7.37f, 18.19f), point(6.59f, 17.41f));
    draw->PathBezierCubicCurveTo(point(5.81f, 16.63f), point(5.81f, 15.36f), point(6.59f, 14.58f));
    draw->PathLineTo(point(15.07f, 6.1f));
    draw->PathStroke(color, 0, 2.0f * unit);
    draw->AddCircleFilled(point(21.44f, 11.05f), unit, color);
    draw->AddCircleFilled(point(15.07f, 6.1f), unit, color);
    return pressed;
}

static bool aiSlashButton(float width) {
    const bool pressed = ImGui::Button("##ai-slash", ImVec2(width, 0));
    const auto min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
    auto* baked = ImGui::GetFontBaked();
    if (const auto* glyph = baked->FindGlyph('/')) {
        // Center the visible slash instead of the font's advance and line box.
        const float scale = ImGui::GetFontSize() / baked->Size;
        const ImVec2 pos(std::round((min.x + max.x - (glyph->X0 + glyph->X1) * scale) * 0.5f),
                         std::round((min.y + max.y - (glyph->Y0 + glyph->Y1) * scale) * 0.5f));
        ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), "/");
    }
    return pressed;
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

static std::string aiMessageCopyText(const AiMessage& message) {
    std::string text = message.text;
    if (!message.attachments.empty()) {
        text += text.empty() ? "" : "\n"; text += "[图片附件：";
        for (size_t i = 0; i < message.attachments.size(); ++i) { if (i) text += "、"; text += message.attachments[i].name; }
        text += "]";
    }
    return text;
}

static std::string aiAllText(const AiConversation& conversation) {
    std::string text;
    for (const auto& message : conversation.messages) text += message.role + "\n" + aiMessageCopyText(message) + "\n\n";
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
        if (ImGui::MenuItem("复制本条消息")) ImGui::SetClipboardText(aiMessageCopyText(message).c_str());
        recordUiControl(st, "ai-copy-message:" + std::to_string(message.id));
        if (ImGui::MenuItem("复制整段对话")) ImGui::SetClipboardText(aiAllText(conversation).c_str());
        ImGui::EndPopup();
    }
    aiDrawHistoryImages(app, st, conversation, message);
    if (message.canRestore) {
        const bool occupied = !conversation.input.empty() || !conversation.draftAttachments.empty();
        ImGui::BeginDisabled(occupied);
        if (ImGui::SmallButton("恢复上次需求")) aiRestoreFailedDraft(app, conversation, message);
        recordUiControl(st, "ai-restore:" + std::to_string(message.id));
        ImGui::EndDisabled();
        if (occupied) ImGui::TextDisabled("先清空草稿和附件即可恢复");
    }
    if (std::any_of(message.documents.begin(), message.documents.end(),
        [](const AiDocumentChanges& document) { return !document.batches.empty(); })) {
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
    if (conversation.commandCaret) {
        if (conversation.commandCaret.frame != ImGui::GetFrameCount() - 1) conversation.commandCaret = {};
        else conversation.commandCaret.frame = ImGui::GetFrameCount();
    }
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
    if (busy && app.ai.active == app.ai.external.conversation.get()) {
        ImGui::TextUnformatted("外部 MCP 正在使用编辑器");
        ImGui::SameLine();
        if (ImGui::SmallButton("停止外部任务")) cancelAiTask(app);
    } else if (busy) {
        const auto& progress = app.ai.progress.view(aiProgressNow(app));
        ImGui::TextUnformatted(progress.stage.c_str());
        recordUiControl(st, "ai-progress-stage");
        recordUiControl(st, "ai-progress");
        if (app.ai.active != &conversation) {
            if (ImGui::SmallButton("查看任务")) {
                if (auto* view = aiTargetView(app)) { app.ai.provider = app.ai.activeProvider; app.ai.selectedConversations[app.ai.active->base] = app.ai.active->key; requestWorkspace(app, "activate", view->workspaceId); }
            }
            recordUiControl(st, "ai-view-task");
        }
    } else ImGui::TextDisabled("%s", conversation.session.connected() ? "已连接 · 可继续对话" : "发送时自动连接");
    const float wrap = std::max(30.0f, available - 30 * app.theme.scale);
    const float textH = ImGui::CalcTextSize(conversation.input.empty() ? " " : conversation.input.c_str(), nullptr, false, wrap).y;
    const float desiredInputH = std::clamp(textH, ImGui::GetTextLineHeight() * 3, ImGui::GetTextLineHeight() * 10) + ImGui::GetStyle().FramePadding.y * 2;
    const auto& style = ImGui::GetStyle();
    const float sendWidth = std::max(ImGui::CalcTextSize("发送").x, ImGui::CalcTextSize("停止").x) + style.FramePadding.x * 2;
    const float modelMinWidth = aiMenuButtonWidth("模型");
    const float attachmentButtonWidth = ImGui::GetFontSize() + style.FramePadding.x * 2;
    const float slashWidth = attachmentButtonWidth;
    const float usageWidth = ImGui::GetFrameHeight();
    const float toolbarMinWidth = attachmentButtonWidth + slashWidth + modelMinWidth + usageWidth + sendWidth + style.ItemSpacing.x * 4;
    const bool narrow = available - style.WindowPadding.x * 2 < toolbarMinWidth;
    const auto contextChips = aiComposerContext(st, conversation);
    const float contextHeight = aiContextRowHeight(contextChips, available, app.theme.scale);
    const float contextBlockH = contextHeight > 0 ? contextHeight + style.ItemSpacing.y : 0;
    const float attachmentHeight = aiAttachmentRowHeight(conversation, available - style.WindowPadding.x * 2, app.theme.scale);
    const float panelBottom = ImGui::GetCursorPosY() + ImGui::GetContentRegionAvail().y;
    const float composerChromeH = (narrow ? line * 2 : line) + attachmentHeight + (attachmentHeight > 0 ? style.ItemSpacing.y : 0) + 18 * app.theme.scale;
    // Reserve the context tags above the composer and the history-navigation row. Anchor the
    // composer to the content bottom instead of leaving a padded footer beneath it.
    const float noticeHeight = conversation.attachmentNotice.empty() ? 0 : ImGui::GetTextLineHeightWithSpacing() * 2;
    const float fixedBottomH = composerChromeH + contextBlockH + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y + noticeHeight;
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
    if (conversation.messages.empty()) ImGui::TextWrapped(st.editDocument->hasDocument()
        ? "描述你的需求，AI 将读取上下文并按要求回答或修改当前预制。修改后由你保存。"
        : "直接描述想新建的界面，例如「新建一个带标题和关闭按钮的弹窗」。也可以先讨论方案或查找参考。");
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
    if (!conversation.attachmentNotice.empty()) {
        ImGui::BeginChild("attachment-notices", ImVec2(0, noticeHeight));
        ImGui::TextUnformatted(conversation.attachmentNotice.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", conversation.attachmentNotice.c_str());
        ImGui::EndChild();
    }
    ImGui::SetCursorPosY(panelBottom - composerH - contextBlockH);
    aiDrawContextRow(app, st, conversation, contextChips);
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
    if (conversation.openModelMenu) {ImGui::OpenPopup("ai-model-menu");conversation.openModelMenu=false;}
    aiDrawAttachmentRow(app, st, conversation);
    const bool restoreAfterModel = conversation.commandCaret.waitForModel && !ImGui::IsPopupOpen("ai-model-menu");
    if (restoreAfterModel) conversation.focusInput = true;
    if (conversation.focusInput && !app.ai.attachmentPreviewConversation && !ImGui::IsPopupOpen("ai-model-menu")) { ImGui::SetKeyboardFocusHere(); conversation.focusInput = false; }
    const auto inputId = ImGui::GetID("##ai-input");
    conversation.inputId = inputId;
    const bool wasActive = ImGui::GetActiveID() == inputId;
    if (wasActive && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) aiHandlePaste(app);
    const bool imeBlocked = aiImeEnterBlocked(app);
    if (imeBlocked && wasActive) {
        ImGui::SetKeyOwner(ImGuiKey_Enter, ImGui::GetID("ime-enter-guard"), ImGuiInputFlags_LockThisFrame);
        ImGui::SetKeyOwner(ImGuiKey_KeypadEnter, ImGui::GetID("ime-enter-guard"), ImGuiInputFlags_LockThisFrame);
    }
    AiComposerInput inputContext{app, conversation};
    inputContext.restoreAfterModel = restoreAfterModel;
    const bool completionKey = wasActive && aiCompletionKeys(app, conversation, inputContext);
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_CallbackEdit | ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_EnterReturnsTrue;
    if (!app.ai.ctrlEnter && !busy) flags |= ImGuiInputTextFlags_CtrlEnterForNewLine;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    // Suppress only this input's native text paste after consuming file/image data.
    auto& platformIo = ImGui::GetPlatformIO();
    const auto clipboardReader = platformIo.Platform_GetClipboardTextFn;
    if (app.ai.pasteConsumedFrame == ImGui::GetFrameCount()) platformIo.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* { return nullptr; };
    const ImVec2 completionAnchor(composerMin.x, ImGui::GetCursorScreenPos().y);
    const float completionWidth = composerMax.x - composerMin.x;
    const bool validated = ImGui::InputTextMultiline("##ai-input", conversation.input.data(), conversation.input.capacity() + 1, ImVec2(-1, inputH), flags, aiComposerInputCallback, &inputContext);
    platformIo.Platform_GetClipboardTextFn = clipboardReader;
    ImGui::PopStyleColor(); recordUiControl(st, "ai-input");
    if (conversation.input.empty() && !aiImeComposing(app)) {
        const auto min = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + ImGui::GetStyle().FramePadding.x + 2 * app.theme.scale, min.y + ImGui::GetStyle().FramePadding.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), "描述需求，或继续追问…");
    }
    const bool inputActive = wasActive || ImGui::IsItemActive();
    const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
    const auto& io = ImGui::GetIO();
    const bool sendKey = !completionKey && !busy && !imeBlocked && inputActive && validated && enter && !io.KeyShift && !io.KeyAlt && !io.KeySuper && (app.ai.ctrlEnter ? io.KeyCtrl : !io.KeyCtrl);
    if (validated) conversation.focusInput = true;
    if (aiAttachmentButton(attachmentButtonWidth)) {
#ifdef EDITOR_ENABLE_GUI_TESTS
        if (!st.automation.aiFileChoices.empty()) {
            aiAppendFiles(conversation, st.automation.aiFileChoices.front()); st.automation.aiFileChoices.pop_front();
        } else
#endif
        aiAppendFiles(conversation, pickAiAttachmentFiles(app.platform.window, st.prefabRoot));
    }
    recordUiControl(st, "ai-plus");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("点击选择文件作为附件");
    ImGui::SameLine();
    if (aiSlashButton(slashWidth)) {
        if (!conversation.commandCaret) {
            auto& caret = conversation.commandCaret;
            caret.text = conversation.input; caret.frame = ImGui::GetFrameCount();
            caret.cursor = caret.selectionStart = caret.selectionEnd = int(caret.text.size());
            if (auto* state = ImGui::GetInputTextState(conversation.inputId)) {
                caret.cursor = state->GetCursorPos();
                caret.selectionStart = state->GetSelectionStart(); caret.selectionEnd = state->GetSelectionEnd();
            }
        }
        conversation.requestSlashCommand = true;
        conversation.focusInput = true;
    }
    const bool slashHovered = ImGui::IsItemHovered();
    recordUiControl(st, "ai-slash");
    if (!narrow) ImGui::SameLine();
    auto& pref = app.ai.preferences[app.ai.provider];
    std::string model = pref.model.empty() ? std::string(prefab_ai::providerName(static_cast<prefab_ai::Provider>(app.ai.provider))) + " · 默认" : pref.model;
    if (!pref.effort.empty()) model += " · " + pref.effort;
    model = std::string(conversation.mode==prefab_ai::InteractionMode::Plan?"计划 · ":"执行 · ")+model;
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
        ImGui::BeginDisabled(conversation.input.find_first_not_of(" \r\n\t") == std::string::npos && conversation.draftAttachments.empty());
        if (ImGui::Button("发送##send", ImVec2(sendWidth, 0)) || sendKey) startAi(app, st, false);
        recordUiControl(st, "ai-send"); ImGui::EndDisabled();
    }
    ImGui::PopStyleColor(4);
    aiDrawModelMenu(app, st, reopenModelMenu ? &conversation.modelMenuPosition : nullptr);
    ImGui::EndChild(); ImGui::PopStyleColor(); ImGui::PopStyleVar();
    recordUiControl(st, "ai-composer");
    aiDrawCompletions(app,st,conversation,completionAnchor,completionWidth,ImGui::GetActiveID() == inputId,slashHovered);
    ImGui::PopID();
    if(!conversation.pendingLocalCommand.empty()) {
        const auto command=std::move(conversation.pendingLocalCommand); conversation.pendingLocalCommand.clear();
        aiRunLocalCommand(app,st,conversation,command);
    }
}
}
