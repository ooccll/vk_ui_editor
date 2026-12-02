#pragma once

#include "dx_localization.h"

namespace editor {

struct Application;
struct WorkspaceState;

struct DxLocalizationPanel {
    enum class Page { Browse, Used, Maintain };
    enum class Edit { None, Add, Update, Delete };

    bool requested = false;
    Page page = Page::Browse;
    Edit edit = Edit::None;
    std::filesystem::path root;
    std::vector<std::string> tables, locales;
    std::string table, locale, selected, status;
    char search[256] = {};
    std::vector<char> key, text;
    std::shared_ptr<const pr::DxStringTableSource> source;
    std::shared_ptr<const pr::DxStringTable> entries;
    std::shared_ptr<const pr::DxStringTable> browseEntries;
};

void requestDxLocalization(WorkspaceState& st);
void drawDxLocalization(Application& app, WorkspaceState& st);

} // namespace editor
