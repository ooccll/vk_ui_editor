#pragma once

#include "dx_localization.h"
#include <cstdint>
#include <future>
#include <set>

namespace editor {

struct Application;
struct WorkspaceState;

struct DxLocalizationPanel {
    enum class Page { Browse, Used };
    enum class Edit { None, Add, Update, Rename, Delete };
    struct ProjectReferences {
        std::vector<std::string> nodes;
        std::string error;
        std::size_t unreadable = 0;
    };
    struct EditForm {
        Edit mode = Edit::None;
        bool requested = false;
        std::string table, locale, originalId, sourceError, saveError;
        char tableSearch[256] = {};
        std::vector<char> key, text;
        std::shared_ptr<const pr::DxStringTableSource> source;
        std::future<ProjectReferences> referenceScan;
        std::optional<ProjectReferences> references;
    };
    struct BrowseTable {
        std::string name;
        std::shared_ptr<const pr::DxStringTable> data;
    };
    struct BrowseData {
        std::vector<BrowseTable> tables;
        std::string error;
    };
    struct BrowseRow {
        const std::string* table;
        const pr::DxStringTable* data;
        const std::string* id;
        size_t ordinal;
    };

    bool requested = false;
    int targetComponent = -1;
    uint64_t targetToken = 0;
    std::string documentIdentity;
    Page page = Page::Browse;
    EditForm form;
    std::filesystem::path root;
    std::string prefabRoot;
    std::vector<std::string> tables, locales;
    std::string locale, status;
    char search[256] = {};
    std::set<std::string> tableFilter;
    std::string selectedTable, selectedId;
    char tableSearch[256] = {}, idFilter[256] = {}, contentFilter[256] = {};
    int browsePage = 0, selectedRow = -1;
    bool scrollToSelection = false, resetBrowseScroll = true;
    bool revealSavedEntry = false;
    std::future<BrowseData> browseLoad;
    BrowseData browse;
    std::vector<BrowseRow> browseRows;
};

void requestDxLocalization(WorkspaceState& st, int component = -1);
void drawDxLocalization(Application& app, WorkspaceState& st);

} // namespace editor
