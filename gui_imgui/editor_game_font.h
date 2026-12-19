#pragma once
#include "font_resolve.h"
#include "font_preview.h"
#include <future>
#include <memory>
#include <optional>
#include <vector>

namespace inspector { class EditDocument; }

namespace editor {
struct Application;
struct WorkspaceState;
struct GameFontSettings {
    std::string style = "prefab";
    std::string directory;
};

struct DxFontCatalogPanel {
    enum class Edit { None, Add, Copy, Update, Remove };
    enum class ColorField { None, Text, Outline, Shadow };
    enum class LeaveEdit { None, SelectRow, Close, Reload, ReturnToScheme };
    struct Form {
        std::string search, hex;
        int activeResult = -1, outlineWidth = 1, shadowSize = 1;
        bool focusSearch = false, hexValid = true;
    };
    struct Target {
        enum class Kind { FontScheme, NamedColor };
        std::weak_ptr<inspector::EditDocument> document;
        uint64_t token;
        int component;
        std::string path;
        Kind kind;
    };
    struct ColorSelection {
        ColorField field;
        Edit edit;
        int scheme;
        bool staleDraft;
        std::string search;
        ordered_json draft, originalDraft, originalScheme;
        Form form;
    };
    bool requested = false, showColors = false, saving = false;
    bool focusSearch = false, scrollToSelected = false, reloading = false, staleDraft = false;
    int selected = -1;
    Edit edit = Edit::None;
    LeaveEdit leaveEdit = LeaveEdit::None;
    int nextRow = -1;
    Form form;
    ColorField manageColorField = ColorField::None;
    std::optional<Target> target;
    std::optional<ColorSelection> colorSelection;
    std::vector<int> recentFontResources;
    std::string project, resource, status, search, initialColor;
    ordered_json snapshot, draft, originalDraft;
    std::future<ordered_json> task;
    std::future<ordered_json> referenceTask;
    bool referencesRequested = false;
    unsigned catalogGeneration = 0, referenceGeneration = 0;
    std::string referenceStatus;
    std::string sampleText = "字体预览 Font 0123456789";
    bool sampleLight = false;
    ordered_json sampleKey, pendingSampleKey;
    std::future<inspector::SchemeSample> sampleJob;
    std::shared_ptr<void> sampleTexture;
    std::string sampleError, missingGlyphs;
    double sampleWidth = 0, sampleHeight = 0;
};
bool validGameFontStyle(const std::string& style);
bool resolveGameFont(const GameFontSettings& settings, const std::string& prefabPath,
                     pr::PreviewFontOverride& font, std::string& error);
bool setGameFont(Application& app, WorkspaceState& st, const GameFontSettings& settings,
                 std::string& error);
void drawGameFontMenu(Application& app, WorkspaceState& st);
void requestDxFontCatalog(Application& app, const WorkspaceState& st, bool colors);
void requestDxFontSchemePicker(Application& app, const WorkspaceState& st, int component,
                               const std::string& path, int current);
void requestDxNamedColorPicker(Application& app, const WorkspaceState& st, int component,
                               const std::string& path, const std::string& current);
void drawDxFontCatalog(Application& app, WorkspaceState& st);
}
