#pragma once

#include "dx_localization.h"
#include <future>

namespace editor {

struct Application;
struct WorkspaceState;

struct DxLocalizationPanel {
    enum class Page { Browse, Used, Maintain };
    enum class Edit { None, Add, Update, Delete };
    struct ProjectReferences {
        std::vector<std::string> nodes;
        std::string error;
        std::size_t unreadable = 0;
    };

    bool requested = false;
    Page page = Page::Browse;
    Edit edit = Edit::None;
    std::filesystem::path root;
    std::string prefabRoot;
    std::vector<std::string> tables, locales;
    std::string table, locale, selected, status;
    char search[256] = {};
    std::vector<char> key, text;
    std::shared_ptr<const pr::DxStringTableSource> source;
    std::shared_ptr<const pr::DxStringTable> entries;
    std::shared_ptr<const pr::DxStringTable> browseEntries;
    std::future<ProjectReferences> referenceScan;
    std::optional<ProjectReferences> references;
};

void requestDxLocalization(WorkspaceState& st);
void drawDxLocalization(Application& app, WorkspaceState& st);

} // namespace editor
