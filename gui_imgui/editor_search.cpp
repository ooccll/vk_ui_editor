#include "editor_context.h"
#include "editor_platform.h"
#include "editor_workspace.h"
#include "editor_preview.h"
#include "editor_log.h"
#include "editor_selection.h"
#include "editor_search.h"
#include "directory_monitor.h"
#include <list>
#include <mutex>

namespace editor {

// Cached values are immutable; parsing/scanning and memory accounting happen outside
// the mutex. Views keep their own result vectors and selection/scroll state.
namespace {
using DescriptionMap = std::unordered_map<std::string, std::string>;
struct SearchCatalogEntry {
    std::string key, root, descriptionRoot;
    std::shared_ptr<const ordered_json> index;
    std::shared_ptr<const DescriptionMap> descriptions;
    std::shared_ptr<const std::vector<ResultRow>> directory;
    std::vector<std::string> directories;
    uint64_t directoryVersion = 0;
    size_t bytes = 0;
};
std::mutex searchCatalogMutex;
std::list<SearchCatalogEntry> searchCatalog;
size_t searchCatalogBytes = 0;
std::atomic<uint64_t> searchCatalogGeneration{0};
std::map<std::string, uint64_t> directoryCatalogVersions;
std::map<std::string, std::weak_ptr<const ordered_json>> searchLiveIndexes;
constexpr size_t searchCatalogBudget = 64u * 1024u * 1024u;

size_t jsonMemory(const ordered_json& value) {
    size_t bytes = sizeof(ordered_json);
    if (value.is_string()) bytes += value.get_ref<const std::string&>().capacity() + sizeof(std::string);
    else if (value.is_array()) {
        for (const auto& child : value) bytes += jsonMemory(child);
    } else if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it)
            bytes += sizeof(std::string) + it.key().capacity() + jsonMemory(it.value());
    }
    return bytes;
}
size_t descriptionMemory(const DescriptionMap& values) {
    size_t bytes = values.bucket_count() * sizeof(void*);
    for (const auto& pair : values) bytes += sizeof(pair) + pair.first.capacity() + pair.second.capacity() + 2 * sizeof(void*);
    return bytes;
}
size_t directoryMemory(const std::vector<ResultRow>& rows) {
    size_t bytes = rows.capacity() * sizeof(ResultRow);
    for (const auto& row : rows) {
        for (const auto* text : {&row.name, &row.scoreText, &row.relPath, &row.fileName, &row.relShow, &row.reasons, &row.desc, &row.path}) bytes += text->capacity();
        for (const auto& match : row.spriteMatches) bytes += jsonMemory(match);
    }
    return bytes;
}
std::string searchCatalogKey(const WorkspaceState& st, const char* kind, uint64_t* directoryVersion = nullptr) {
    std::error_code ec;
    const auto path = u8path(st.search.indexPath);
    const auto stamp = std::filesystem::last_write_time(path, ec);
    const auto version = ec ? 0LL : std::chrono::duration_cast<std::chrono::microseconds>(stamp.time_since_epoch()).count();
    ec.clear();
    const auto length = std::filesystem::file_size(path, ec);
    std::string directorySuffix;
    if (std::string(kind) == "directory") {
        const auto version = directoryCatalogGeneration(st.prefabRoot);
        if (directoryVersion) *directoryVersion = version;
        directorySuffix = ":directory:" + std::to_string(version);
    }
    return std::string(kind) + "\n" + workspacePathKey(st.prefabRoot) + "\n" +
        workspacePathKey(st.search.indexPath) + "\n" + std::to_string(version) + ":" +
        std::to_string(ec ? 0 : length) + ":" + std::to_string(pr::AssetIndex::cacheGeneration()) + ":" +
        std::to_string(searchCatalogGeneration.load()) + directorySuffix;
}
bool findSearchCatalog(const std::string& key, SearchCatalogEntry& result) {
    std::lock_guard<std::mutex> lock(searchCatalogMutex);
    for (auto it = searchCatalog.begin(); it != searchCatalog.end(); ++it) {
        if (it->key != key) continue;
        result = *it;
        searchCatalog.splice(searchCatalog.begin(), searchCatalog, it);
        return true;
    }
    const auto live = searchLiveIndexes.find(key);
    if (live != searchLiveIndexes.end()) {
        result.index = live->second.lock();
        if (result.index) return true;
    }
    return false;
}
void storeSearchCatalog(SearchCatalogEntry entry) {
    if (entry.index) {
        std::lock_guard<std::mutex> lock(searchCatalogMutex);
        for (auto it = searchLiveIndexes.begin(); it != searchLiveIndexes.end();)
            if (it->second.expired()) it = searchLiveIndexes.erase(it); else ++it;
        searchLiveIndexes[entry.key] = entry.index;
    }
    if (entry.bytes > searchCatalogBudget) return;
    std::list<SearchCatalogEntry> retired;
    {
        std::lock_guard<std::mutex> lock(searchCatalogMutex);
        if (entry.directory && directoryCatalogVersions[entry.root] != entry.directoryVersion) return;
        for (auto it = searchCatalog.begin(); it != searchCatalog.end(); ++it) {
            if (it->key != entry.key) continue;
            searchCatalogBytes -= it->bytes;
            retired.splice(retired.end(), searchCatalog, it);
            break;
        }
        while (!searchCatalog.empty() && searchCatalogBytes + entry.bytes > searchCatalogBudget) {
            searchCatalogBytes -= searchCatalog.back().bytes;
            retired.splice(retired.end(), searchCatalog, std::prev(searchCatalog.end()));
        }
        searchCatalogBytes += entry.bytes;
        searchCatalog.push_front(std::move(entry));
    }
    // Destruction of a large index must never hold up readers of another root.
}
}

const ordered_json& searchIndex(const WorkspaceState& st) {
    return st.search.sharedIndex ? *st.search.sharedIndex : st.search.index;
}
const std::unordered_map<std::string, std::string>& searchDescriptions(const WorkspaceState& st) {
    return st.search.sharedDescByRel ? *st.search.sharedDescByRel : st.search.descByRel;
}
void invalidateWorkspaceSearchCatalog(const std::string& root) {
    ++searchCatalogGeneration;
    const auto key = root.empty() ? std::string() : workspacePathKey(root);
    std::list<SearchCatalogEntry> retired;
    {
        std::lock_guard<std::mutex> lock(searchCatalogMutex);
        searchLiveIndexes.clear();
        for (auto it = searchCatalog.begin(); it != searchCatalog.end();) {
            if (key.empty() || it->root == key) {
                searchCatalogBytes -= it->bytes;
                auto removed = it++;
                retired.splice(retired.end(), searchCatalog, removed);
            } else ++it;
        }
    }
}

uint64_t workspaceSearchCatalogGeneration() { return searchCatalogGeneration.load(); }

uint64_t directoryCatalogGeneration(const std::string& root) {
    const auto key = workspacePathKey(root);
    std::lock_guard<std::mutex> lock(searchCatalogMutex);
    const auto found = directoryCatalogVersions.find(key);
    return found == directoryCatalogVersions.end() ? 0 : found->second;
}

void invalidateDirectoryCatalog(const std::string& root) {
    const auto key = workspacePathKey(root);
    std::list<SearchCatalogEntry> retired;
    {
        std::lock_guard<std::mutex> lock(searchCatalogMutex);
        ++directoryCatalogVersions[key];
        for (auto it = searchCatalog.begin(); it != searchCatalog.end();) {
            if (it->root == key && it->directory) {
                searchCatalogBytes -= it->bytes;
                auto removed = it++;
                retired.splice(retired.end(), searchCatalog, removed);
            } else ++it;
        }
    }
}

// Initial foreground index/description loads already seed the immutable cache.
// Avoid copying a large legacy value or the initial list on the UI thread.
void seedWorkspaceSearchCatalog(const WorkspaceState&) {}

static std::string joinJsonStrings(const ordered_json& arr, const char* sep);
static const FilterRuleTable& structureFilterRules();
static const FilterRuleTable& functionFilterRules();
static std::vector<FilterRule> selectedKeywordFilters(const WorkspaceState& st, std::string& err);
static bool itemMatchesKeywordFilters(const ordered_json& item, const std::vector<FilterRule>& filters);
static int kindTypePriority(const std::string& kindLower, const std::string& nameLower);
static int resultTypePriority(const ordered_json& item);
static std::string fileNameOfRel(const std::string& rel);
static ResultRow makeResultRow(const ordered_json& item);
static void sortResultsForDisplay(std::vector<ResultRow>& rows);
static void addResultAncestors(WorkspaceState& st, const ResultRow& row);
static void expandResultAncestors(WorkspaceState& st, const ResultRow& row);
static void focusFirstResult(Application& app, WorkspaceState& st);

static std::string joinJsonStrings(const ordered_json& arr, const char* sep) {
    if (!arr.is_array()) return "";
    std::string out;
    for (const ordered_json& v : arr) {
        if (!v.is_string()) continue;
        if (!out.empty()) out += sep;
        out += v.get<std::string>();
    }
    return out;
}

// gui.py.STRUCTURE_FILTER_RULES

static const FilterRuleTable& structureFilterRules() {
    static const FilterRuleTable table = {
        {"全屏", {{}, {"fullscreen"}, {}}},
        {"弹窗", {{}, {"popup"}, {}}},
        {"左侧", {{}, {"left_side"}, {}}},
        {"右侧", {{}, {"right_side"}, {}}},
        {"中部内容", {{}, {"middle_content"}, {}}},
        {"底部导航", {{}, {"bottom_nav"}, {}}},
        {"页签", {{}, {"tab"}, {}}},
        {"列表", {{}, {"list"}, {}}},
        {"表格视图", {{}, {"tableview"}, {}}},
        {"滚动区", {{}, {"scrollview"}, {}}},
        {"蒙版/遮罩", {{}, {"mask"}, {}}},
        {"单选切换", {{}, {"toggle"}, {}}},
        {"输入框", {{"editbox"}, {"editbox", "input"}, {}}},
        {"树状", {{}, {"tree"}, {}}},
        {"进度", {{"progressbar"}, {"progress"}, {}}},
        {"滑动条", {{"slider"}, {"slider"}, {}}},
        {"翻页", {{}, {"pageview"}, {}}},
    };
    return table;
}

// gui.py.FUNCTION_FILTER_RULES

static const FilterRuleTable& functionFilterRules() {
    static const FilterRuleTable table = {
        {"按钮", {{"button"}, {"button"}, {"btn", "button"}}},
        {"奖励", {{}, {"reward"}, {"reward", "award"}}},
        {"帮助", {{}, {"help"}, {"help", "rule", "statement"}}},
        {"货币", {{}, {"currency"}, {"currency", "coin", "money"}}},
        {"头像", {{}, {"head"}, {"head", "portrait"}}},
        {"下载", {{}, {"download"}, {"download"}}},
        {"背包", {{}, {"bag"}, {"bag"}}},
        {"确认", {{}, {"confirmation"}, {"confirm", "confirmation"}}},
    };
    return table;
}

// 对应 _selected_keyword_filters：返回值不在规则表内时明确报错（选项值都在表内，不应发生）

static std::vector<FilterRule> selectedKeywordFilters(const WorkspaceState& st, std::string& err) {
    std::vector<FilterRule> rules;
    if (!st.search.selStructure.empty()) {
        auto it = structureFilterRules().find(st.search.selStructure);
        if (it == structureFilterRules().end()) { err = "结构关键词不在规则表：" + st.search.selStructure; return {}; }
        rules.push_back(it->second);
    }
    if (!st.search.selFunction.empty()) {
        auto it = functionFilterRules().find(st.search.selFunction);
        if (it == functionFilterRules().end()) { err = "功能关键词不在规则表：" + st.search.selFunction; return {}; }
        rules.push_back(it->second);
    }
    return rules;
}

// 对应 gui.py._item_matches_keyword_filters（多个规则之间是「与」，规则内 types/tags/tokens 是「或」）

static bool itemMatchesKeywordFilters(const ordered_json& item, const std::vector<FilterRule>& filters) {
    if (filters.empty()) return true;
    std::set<std::string> itemTags;
    std::set<std::string> itemTokens;
    for (const ordered_json& t : pr::member(item, "tags")) {
        if (t.is_string()) itemTags.insert(t.get<std::string>());
    }
    for (const ordered_json& t : pr::member(item, "tokens")) {
        if (t.is_string()) itemTokens.insert(t.get<std::string>());
    }
    const std::string itemType = pr::asciiLower(pr::strOr(pr::member(item, "type"), ""));
    std::string uiTextBlob;
    for (const ordered_json& s : pr::member(item, "ui_texts")) {
        if (s.is_string()) uiTextBlob += pr::asciiLower(s.get<std::string>()) + " ";
    }
    for (const FilterRule& rule : filters) {
        bool matched = false;
        for (const std::string& t : rule.types) {
            if (itemType == t) { matched = true; break; }
        }
        if (!matched) {
            for (const std::string& t : rule.tags) {
                if (pr::itemMatchesEffectiveTag(item, t)) { matched = true; break; }
            }
        }
        if (!matched && !rule.tokens.empty()) {
            for (const std::string& t : rule.tokens) {
                if (itemTokens.count(t) > 0) { matched = true; break; }
            }
            if (!matched) {
                for (const std::string& t : rule.tokens) {
                    if (uiTextBlob.find(t) != std::string::npos) { matched = true; break; }
                }
            }
        }
        if (!matched) return false;
    }
    return true;
}

// 对应 _compose_search_query：文本 + 已选关键词值，以空格连接
std::string composeSearchQuery(const WorkspaceState& st) {
    std::string q;
    auto add = [&](const std::string& v) {
        if (v.empty()) return;
        if (!q.empty()) q += " ";
        q += v;
    };
    std::string text = st.search.searchBuf;
    size_t b = text.find_first_not_of(" \t\r\n");
    size_t e = text.find_last_not_of(" \t\r\n");
    text = (b == std::string::npos) ? std::string() : text.substr(b, e - b + 1);
    add(text);
    add(st.search.selStructure);
    add(st.search.selFunction);
    return q;
}

// 对应 gui.py._result_type_priority（先看 prefab_kind/type，再看名字前缀）
// 对应 gui.py._result_type_priority：kind 命中 panel/widget，或名字以 panel/widget 开头

static int kindTypePriority(const std::string& kindLower, const std::string& nameLower) {
    if (kindLower == "panel" || nameLower.rfind("panel", 0) == 0) return 0;
    if (kindLower.find("widget") != std::string::npos || nameLower.rfind("widget", 0) == 0) return 1;
    return 2;
}

static int resultTypePriority(const ordered_json& item) {
    return kindTypePriority(pr::asciiLower(pr::strOr(
                                pr::member(item, "prefab_kind"),
                                pr::strOr(pr::member(item, "type"), ""))),
                            pr::asciiLower(pr::strOr(pr::member(item, "name"), "")));
}

// 结果列表「预制」列只显示文件名（目录名靠悬停提示给）；rel 用 '/' 或 '\' 分隔都能取。
// **去掉 .prefab 扩展名**——列里与右键「复制文件名」用同一个值，口径与 Ctrl+C 一致
// （同参考实现 _copy_selected_result_filename 的 os.path.splitext(...)[0]）。

static std::string fileNameOfRel(const std::string& rel) {
    return std::filesystem::path(u8path(rel)).stem().u8string();
}

// 由索引条目构造结果行（对应 gui.py._populate_results 的列口径）

static ResultRow makeResultRow(const ordered_json& item) {
    ResultRow r;
    r.name = pr::strOr(pr::member(item, "name"), "(unnamed)");
    r.path = pr::strOr(pr::member(item, "path"), "");
    r.relPath = pr::strOr(pr::member(item, "rel_path"), "");
    r.fileName = fileNameOfRel(r.relPath);
    r.desc = joinJsonStrings(pr::member(item, "tab_descs"), " / ");
    r.reasons = joinJsonStrings(pr::member(item, "reasons"), ", ");
    r.relShow = r.relPath;
    if (!r.reasons.empty()) r.relShow += " | " + r.reasons;   // 同原版：reasons 附在路径列
    if (pr::member(item, "score").is_number()) {
        r.score = pr::numOr(pr::member(item, "score"), 0.0);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(r.score));
        r.scoreText = buf;
    } else {
        r.scoreText = "-";
    }
    // 排序用：优先 score_float（精灵名命中有该字段），否则用 score
    r.scoreFloat = pr::member(item, "score_float").is_number()
                       ? pr::numOr(pr::member(item, "score_float"), r.score)
                       : r.score;
    r.typePriority = resultTypePriority(item);
    const ordered_json& sm = pr::member(item, "sprite_matches");
    if (sm.is_array() && !sm.empty()) {
        r.isSprite = true;
        for (const ordered_json& m : sm) r.spriteMatches.push_back(m);
    }
    return r;
}

// 展示排序：-score_float → 类型优先级 → rel_path（对应 gui.py._prepare_results_for_display）

static void sortResultsForDisplay(std::vector<ResultRow>& rows) {
    std::stable_sort(rows.begin(), rows.end(), [](const ResultRow& a, const ResultRow& b) {
        if (a.scoreFloat != b.scoreFloat) return a.scoreFloat > b.scoreFloat;
        if (a.typePriority != b.typePriority) return a.typePriority < b.typePriority;
        return a.relPath < b.relPath;
    });
}

// 目录扫描得到的相对路径是 Windows 反斜杠形式，索引里存的是正斜杠，比较前统一
std::string toSlashPath(std::string s) {
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}

std::string resultRelativePath(const ResultRow& row) {
    std::string rel = toSlashPath(row.relPath);
    if (rel.empty()) rel = toSlashPath(row.fileName);
    return rel;
}

void SearchState::replaceResults(std::vector<ResultRow> rows) {
    results = std::move(rows);
    rebuildResultPaths();
}

void SearchState::rebuildResultPaths() {
#ifdef EDITOR_ENABLE_GUI_TESTS
    ++resultPathIndexBuilds;
#endif
    locatedPrefabPath.clear();
    currentPrefabResultIndex = -1;
    resultByPath.clear();
    resultByPath.reserve(results.size());
    for (int i = 0; i < static_cast<int>(results.size()); ++i) {
        auto key = DirectoryMonitor::normalizeRoot(results[i].path);
        if (key.empty()) continue;
        auto inserted = resultByPath.emplace(std::move(key), i);
        // Case-sensitive directories can contain distinct files that fold to the same key.
        if (!inserted.second) inserted.first->second = -1;
    }
}

static int findPrefabResult(SearchState& search, const std::string& path) {
    if (path.empty() || search.results.empty()) return -1;
    const auto hit = search.resultByPath.find(DirectoryMonitor::normalizeRoot(path));
    if (hit != search.resultByPath.end() && hit->second >= 0 &&
        samePrefabPath(search.results[hit->second].path, path)) return hit->second;
    // A hard link or a junction may name the same file with an unrelated lexical path.
    // Preserve the original identity lookup for these cases, once per document and result snapshot.
#ifdef EDITOR_ENABLE_GUI_TESTS
    ++search.resultIdentityScans;
#endif
    for (int i = 0; i < static_cast<int>(search.results.size()); ++i)
        if (samePrefabPath(search.results[i].path, path)) return i;
    return -1;
}

int currentPrefabResult(WorkspaceState& st) {
    auto& search = st.search;
    if (search.locatedPrefabPath != st.currentAbs) {
        search.currentPrefabResultIndex = findPrefabResult(search, st.currentAbs);
        search.locatedPrefabPath = st.currentAbs;
    }
    return search.currentPrefabResultIndex;
}

static void addResultAncestors(WorkspaceState& st, const ResultRow& row);

bool requestCurrentPrefabReveal(WorkspaceState& st) {
    const int index = currentPrefabResult(st);
    if (index < 0 || index >= static_cast<int>(st.search.results.size())) return false;

    st.search.scrollResults = false;
    st.search.scrollResultsToTop = false;
    st.search.restoreResultsScroll = false;
    st.search.ensureResultVisibleIndex = -1;
    st.search.ensureResultVisibleFrames = 0;
    st.search.selResult = index;
    st.search.keyboardSelectionAnchor = -1;
    st.search.selDirectory.clear();
    st.search.selectedDirectoryAbs.clear();
    st.search.scrollDirectoryTarget.clear();
    if (st.search.directoryView) {
        initializeDirectoryExpansion(st);
        addResultAncestors(st, st.search.results[index]);
        st.search.prefabRevealScrollPath = workspacePathKey(st.search.results[index].path);
        st.search.directoryRevealFrames = 2;
    } else {
        st.search.prefabRevealScrollPath.clear();
        st.search.ensureResultVisibleIndex = index;
        st.search.ensureResultVisibleFrames = 2;
        st.search.scrollResults = true;
    }
    return true;
}

static void addResultAncestors(WorkspaceState& st, const ResultRow& row) {
    const std::string rel = resultRelativePath(row);
    size_t slash = rel.find('/');
    while (slash != std::string::npos) {
        st.search.expandedDirectories.insert(rel.substr(0, slash));
        slash = rel.find('/', slash + 1);
    }
}

static bool pathIsInRoot(const std::string& root, const std::string& path) {
    const std::string rootKey = workspacePathKey(root);
    const std::string pathKey = workspacePathKey(path);
    if (rootKey.empty() || pathKey.empty() || rootKey == pathKey) return false;
    return pathKey.size() > rootKey.size() && pathKey.compare(0, rootKey.size(), rootKey) == 0 &&
           pathKey[rootKey.size()] == '/';
}

static void clearPrefabRevealRequest(WorkspaceState& st) {
    st.search.pendingPrefabRevealPath.clear();
    st.search.pendingPrefabSelectionPath.clear();
    st.search.prefabRevealScrollPath.clear();
    st.search.pendingPrefabDropFeedback = false;
    st.search.prefabDropFlash = {};
}

bool requestPrefabReveal(WorkspaceState& st, const std::string& path, bool dropFeedback) {
    clearPrefabRevealRequest(st);
    if (!pathIsInRoot(st.prefabRoot, path)) {
        st.logging.status = "已另存节点 prefab：" + path;
        logLine(st, "另存节点 prefab 不在当前预制列表根目录下，未切换列表：" + path);
        return false;
    }
    st.search.pendingPrefabRevealPath = workspacePathKey(path);
    st.search.pendingPrefabDropFeedback = dropFeedback;
    st.search.pendingPrefabSelectionPath = st.currentAbs.empty() ? std::string() : workspacePathKey(st.currentAbs);
    // Keep the text in the input box for reference, but remove the effective
    // query so the newly written file can be found by the complete directory scan.
    st.search.executedQuery.clear();
    st.search.similarSource.clear();
    st.search.selStructure.clear();
    st.search.selFunction.clear();
    st.search.resultMode = "directory";
    st.search.selResult = -1;
    st.search.keyboardSelectionAnchor = -1;
    st.search.ensureResultVisibleIndex = -1;
    st.search.ensureResultVisibleFrames = 0;
    st.search.selDirectory.clear();
    st.search.scrollDirectoryTarget.clear();
    st.search.scrollResultsToTop = false;
    if (dropFeedback) {
        st.search.directoryRevealFrames = 0;
        st.search.scrollResults = false;
    }
    return true;
}

bool revealPendingPrefab(WorkspaceState& st) {
    if (st.search.pendingPrefabRevealPath.empty()) return false;
    for (int i = 0; i < static_cast<int>(st.search.results.size()); ++i) {
        if (workspacePathKey(st.search.results[i].path) != st.search.pendingPrefabRevealPath) continue;
        if (st.search.directoryView) initializeDirectoryExpansion(st);
        int selection = -1;
        if (!st.search.pendingPrefabSelectionPath.empty())
            for (int j = 0; j < static_cast<int>(st.search.results.size()); ++j)
                if (workspacePathKey(st.search.results[j].path) == st.search.pendingPrefabSelectionPath) {
                    selection = j;
                    break;
                }
        st.search.selResult = selection;
        st.search.keyboardSelectionAnchor = -1;
        st.search.selDirectory.clear();
        st.search.scrollDirectoryTarget.clear();
        st.search.scrollResults = true;
        if (st.search.pendingPrefabDropFeedback) {
            if (st.search.directoryView) addResultAncestors(st, st.search.results[i]);
            // A drop keeps the viewport stable unless the saved row is outside it.
            // Do not let directory reveal or the source selection recenter the list.
            st.search.directoryRevealFrames = 0;
            st.search.prefabRevealScrollPath.clear();
            st.search.scrollResults = st.search.scrollResultsToTop = false;
            st.search.ensureResultVisibleIndex = i;
            st.search.ensureResultVisibleFrames = 2;
            st.search.prefabDropFlash = {st.search.pendingPrefabRevealPath, st.search.results[i].path};
        } else if (st.search.directoryView) {
            addResultAncestors(st, st.search.results[i]);
            st.search.prefabRevealScrollPath = st.search.pendingPrefabRevealPath;
            st.search.directoryRevealFrames = 2;
        } else {
            st.search.ensureResultVisibleIndex = i;
            st.search.ensureResultVisibleFrames = 2;
        }
        st.search.pendingPrefabRevealPath.clear();
        st.search.pendingPrefabSelectionPath.clear();
        st.search.pendingPrefabDropFeedback = false;
        return true;
    }
    return false;
}

void initializeDirectoryExpansion(WorkspaceState& st) {
    if (st.search.directoryExpansionInitialized) return;
    st.search.expandedDirectories.clear();
    st.search.selResult = currentPrefabResult(st);
    if (st.search.selResult >= 0) addResultAncestors(st, st.search.results[st.search.selResult]);
    st.search.directoryExpansionInitialized = true;
    st.search.directoryRevealFrames = 2;
}

static void expandResultAncestors(WorkspaceState& st, const ResultRow& row) {
    if (!st.search.directoryView) return;
    initializeDirectoryExpansion(st);
    addResultAncestors(st, row);
}

// 描述表的键是「索引构建时的根」下的相对路径，而目录列表按当前所选根列出；
// 浏览索引根的子目录（或反过来）时两者不同，故按索引自己的根重算一次键。
// 文件不在索引根下（或索引根未知）时退回按所选根算出的相对路径。
std::string descKeyFor(const WorkspaceState& st, const std::filesystem::path& absFile) {
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(absFile, ec);
    auto relTo = [&](const std::string& rootU8) -> std::string {
        if (rootU8.empty()) return {};
        const std::filesystem::path root(u8path(rootU8).wstring());
        const std::filesystem::path r = abs.lexically_relative(std::filesystem::absolute(root, ec));
        if (ec || r.empty()) return {};
        return toSlashPath(r.u8string());
    };
    if (!st.search.descKeyRoot.empty()) {
        const std::string s = relTo(st.search.descKeyRoot);
        if (!s.empty() && s.rfind("..", 0) != 0) return s;   // 在索引根下：按索引根算键
    }
    const std::string fb = relTo(st.prefabRoot);
    return fb.empty() ? toSlashPath(absFile.filename().u8string()) : fb;
}

// 目录列表的描述来源：PBIX 索引走轻量视图（只读 item 表的 rel_path/tab_descs，不物化整份索引），
// 其余格式（schema v9 JSON）退回完整加载。这样目录刷新不会为了几十 KB 描述去解析整库。
static void loadDescriptions(WorkspaceState& st) {
    st.search.descByRelBuilt = true;
    st.search.descKeyRoot.clear();       // 键的基准根随索引重设，避免沿用上一份索引的根
    if (st.search.indexPath.empty()) st.search.indexPath = resolveIndexPath(st.search.indexPath);
    if (!st.search.indexPath.empty() && pr::isBinaryIndex(u8path(st.search.indexPath))) {
        pr::BinaryIndex bi;
        std::string err;
        if (bi.open(u8path(st.search.indexPath), err)) {
            st.search.descKeyRoot = bi.prefabRoot();
            for (size_t i = 0; i < bi.itemCount(); i++) {
                const std::string rel = toSlashPath(std::string(bi.relPath(i)));
                if (rel.empty()) continue;
                std::string desc;
                for (std::string_view d : bi.tabDescs(i)) {
                    if (!desc.empty()) desc += " / ";
                    desc.append(d.data(), d.size());
                }
                st.search.descByRel.emplace(rel, desc);
            }
            return;
        }
        logLine(st, "[警告] 读取 PBIX 索引失败，回退 JSON：" + err);
    }
    if (ensureIndex(st)) {
        st.search.descKeyRoot = pr::strOr(pr::member(searchIndex(st), "prefab_root"), "");
        const ordered_json& items = pr::member(searchIndex(st), "items");
        if (items.is_array()) {
            for (const ordered_json& item : items) {
                const std::string rp = toSlashPath(pr::strOr(pr::member(item, "rel_path"), ""));
                if (!rp.empty()) st.search.descByRel.emplace(rp, joinJsonStrings(pr::member(item, "tab_descs"), " / "));
            }
        }
    }
}

void buildDescByRel(WorkspaceState& st) {
    st.search.sharedDescByRel.reset();
    st.search.descByRel.clear();
    if (st.search.indexPath.empty()) st.search.indexPath = resolveIndexPath(st.search.indexPath);
    const auto key = searchCatalogKey(st, "descriptions");
    SearchCatalogEntry cached;
    if (findSearchCatalog(key, cached)) {
        st.search.sharedDescByRel = cached.descriptions;
        st.search.descKeyRoot = cached.descriptionRoot;
        st.search.descByRelBuilt = true;
        return;
    }
    loadDescriptions(st);
    auto descriptions = std::make_shared<const DescriptionMap>(std::move(st.search.descByRel));
    st.search.sharedDescByRel = descriptions;
    SearchCatalogEntry entry;
    entry.key = key; entry.root = workspacePathKey(st.prefabRoot);
    entry.descriptionRoot = st.search.descKeyRoot; entry.descriptions = descriptions;
    entry.bytes = descriptionMemory(*descriptions);
    storeSearchCatalog(std::move(entry));
}

bool scanDirectoryRows(const std::string& rootPath, std::vector<ResultRow>& rows,
                       std::string& error, std::string* fingerprint, std::vector<std::string>* directories) {
    error.clear();
    std::vector<ResultRow> scanned;
    std::vector<std::string> metadata;
    std::vector<std::string> scannedDirectories;
    try {
        std::error_code ec;
        const auto root = u8path(rootPath);
        if (!std::filesystem::is_directory(root, ec)) {
            error = "目录不可用：" + rootPath + (ec ? "；错误码 " + std::to_string(ec.value()) : "");
            return false;
        }
        auto fail = [&](const std::filesystem::path& path) {
            // Windows system-category messages may use the local ANSI code page.
            // Logs/session reports are UTF-8; keep the native error code instead.
            error = "扫描目录失败：" + path.u8string() + "；错误码 " + std::to_string(ec.value());
            return false;
        };
        std::filesystem::recursive_directory_iterator it(root, ec), end;
        if (ec) return fail(root);
        for (; it != end; it.increment(ec)) {
            if (ec) return fail(root);
            const auto path = it->path();
            const bool directory = it->is_directory(ec);
            if (ec) return fail(path);
            if (directory) {
                scannedDirectories.push_back(path.u8string());
                if (fingerprint) metadata.push_back("directory:" + path.generic_u8string());
                continue;
            }
            const bool regular = it->is_regular_file(ec);
            if (ec) return fail(path);
            if (!regular || pr::asciiLower(path.extension().u8string()) != ".prefab") continue;
            ResultRow row;
            row.relPath = path.lexically_relative(root).u8string();
            row.name = path.stem().u8string();
            row.fileName = fileNameOfRel(row.relPath);
            row.relShow = row.relPath;
            row.scoreText = "-";
            row.path = path.u8string();
            row.typePriority = kindTypePriority(std::string(), pr::asciiLower(row.name));
            if (fingerprint) {
                const auto size = it->file_size(ec);
                if (ec) return fail(path);
                const auto stamp = it->last_write_time(ec);
                if (ec) return fail(path);
                const auto key = workspacePathKey(row.path);
                metadata.push_back(std::to_string(key.size()) + ":" + key + ":" +
                    std::to_string(row.relPath.size()) + ":" + row.relPath + ":" +
                    std::to_string(size) + ":" +
                    std::to_string(std::chrono::duration_cast<std::chrono::microseconds>(stamp.time_since_epoch()).count()));
            }
            scanned.push_back(std::move(row));
        }
        // increment may fail and also turn the iterator into end.
        if (ec) return fail(root);
        std::stable_sort(scanned.begin(), scanned.end(), [](const ResultRow& a, const ResultRow& b) {
            if (a.typePriority != b.typePriority) return a.typePriority < b.typePriority;
            return toSlashPath(a.relPath) < toSlashPath(b.relPath);
        });
        std::string signature;
        if (fingerprint) {
            std::sort(metadata.begin(), metadata.end());
            for (const auto& item : metadata) signature += std::to_string(item.size()) + ":" + item;
            signature = pr::sha256Hex(signature);
        }
        rows = std::move(scanned);
        if (directories) *directories = std::move(scannedDirectories);
        if (fingerprint) *fingerprint = std::move(signature);
        return true;
    } catch (const std::filesystem::filesystem_error& exception) {
        error = "扫描目录失败：" + rootPath + "；错误码 " + std::to_string(exception.code().value());
        return false;
    } catch (const std::exception& exception) {
        error = "扫描目录失败：" + rootPath + "；" + exception.what();
        return false;
    }
}

static bool prepareDirectoryResults(WorkspaceState& st, std::string& error) {
    std::vector<ResultRow> rows;
    if (!scanDirectoryRows(st.prefabRoot, rows, error, nullptr, &st.search.directories)) {
        st.search.resultInfo = error;
        logLine(st, "[错误] " + error);
        return false;
    }
    if (!st.search.descByRelBuilt) buildDescByRel(st);
    for (auto& row : rows) {
        const auto found = searchDescriptions(st).find(descKeyFor(st, u8path(row.path)));
        if (found != searchDescriptions(st).end()) row.desc = found->second;
    }
    st.search.ensureResultVisibleFrames = 0;
    st.search.replaceResults(std::move(rows));
    st.search.selResult = -1;
    st.search.keyboardSelectionAnchor = -1;
    st.search.selDirectory.clear();
    st.search.scrollDirectoryTarget.clear();
    st.search.resultMode = "directory";
    st.search.resultInfo = "目录列表：" + std::to_string(st.search.results.size()) + " 个 prefab";
    st.logging.status = st.search.resultInfo;
    logLine(st, st.search.resultInfo);
    return true;
}

void refreshList(WorkspaceState& st) {
    std::string error;
    if (!prepareDirectoryResults(st, error)) return;
    // Result indices change when leaving search; match the open document again.
    st.search.selResult = currentPrefabResult(st);
    st.search.selectedDirectoryAbs.clear();
    revealPendingPrefab(st);
}

void applyRefreshedRows(WorkspaceState& st, std::vector<ResultRow> rows, std::string mode, std::string info) {
    // This runs on the UI thread: weakly_canonical would stat every row (and
    // can block on remote roots). Both snapshots use absolute/lexical paths.
    auto pathKey = [&](const ResultRow& row) {
        std::error_code ec;
        const auto path = row.path.empty() ? u8path(st.prefabRoot) / u8path(row.relPath) : u8path(row.path);
        auto normalized = std::filesystem::absolute(path, ec).lexically_normal();
        if (ec) normalized = path.lexically_normal();
        auto wide = normalized.wstring();
        if (!wide.empty()) CharLowerBuffW(wide.data(), static_cast<DWORD>(wide.size()));
        return std::filesystem::path(wide).generic_u8string();
    };
    auto keyAt = [&](int index) {
        if (index < 0 || index >= static_cast<int>(st.search.results.size())) return std::string();
        return pathKey(st.search.results[index]);
    };
    const auto selected = keyAt(st.search.selResult);
    const auto anchor = keyAt(st.search.keyboardSelectionAnchor);
    const auto visible = keyAt(st.search.ensureResultVisibleIndex);
    st.search.replaceResults(std::move(rows));
    st.search.sharedDirectoryRows.reset();
    st.search.selResult = st.search.keyboardSelectionAnchor = st.search.ensureResultVisibleIndex = -1;
    if (!selected.empty() || !anchor.empty() || !visible.empty())
        for (int i = 0; i < static_cast<int>(st.search.results.size()); ++i) {
            const auto key = keyAt(i);
            if (!selected.empty() && key == selected && st.search.selResult < 0) st.search.selResult = i;
            if (!anchor.empty() && key == anchor && st.search.keyboardSelectionAnchor < 0) st.search.keyboardSelectionAnchor = i;
            if (!visible.empty() && key == visible && st.search.ensureResultVisibleIndex < 0) st.search.ensureResultVisibleIndex = i;
        }
    if (st.search.ensureResultVisibleIndex < 0) st.search.ensureResultVisibleFrames = 0;
    if (st.search.selResult < 0) st.search.scrollResults = false;
    st.search.resultMode = std::move(mode);
    st.search.resultInfo = std::move(info);
    st.search.restoreResultsScroll = true;
    revealPendingPrefab(st);
    auto& flash = st.search.prefabDropFlash;
    if (!flash.path.empty()) {
        const auto found = std::find_if(st.search.results.begin(), st.search.results.end(), [&](const ResultRow& row) {
            return row.path == flash.rowPath || pathKey(row) == flash.path;
        });
        if (found == st.search.results.end()) flash = {};
        else flash.rowPath = found->path;
    }
}

// ---------------- 搜索索引 ----------------
// 索引定位：环境变量 PREFAB_SEARCH_INDEX → exe 同级 → 相对本工程的 ../prefab_preview/
// （原版把索引放在工具目录下：tools/prefab_preview/prefab_search_index.json）
std::string resolveIndexPath(const std::string& overridePath) {
    if (!overridePath.empty()) return overridePath;
    const char* env = std::getenv("PREFAB_SEARCH_INDEX");
    if (env != nullptr && env[0] != '\0') return env;
    const std::string dir = exeDir();
    if (dir.empty()) return "";
    const std::filesystem::path base(u8path(dir).wstring());
    // 每个候选目录先找 PBIX（C++ 原生紧凑格式），再退回 schema v9 JSON
    const std::filesystem::path dirs[] = {
        base,
        base / ".." / ".." / ".." / "prefab_preview",
        base / ".." / ".." / "prefab_preview",
        base / ".." / "prefab_preview",
    };
    std::error_code ec;
    for (const std::filesystem::path& d : dirs) {
        const std::filesystem::path candidates[] = {d / "prefab_search_index.pbi",
                                                    d / "prefab_search_index.json"};
        for (const std::filesystem::path& c : candidates) {
            if (std::filesystem::is_regular_file(c, ec)) return c.lexically_normal().u8string();
        }
    }
    return "";
}

bool ensureIndex(WorkspaceState& st) {
    if (st.search.indexLoaded) return true;
    if (st.search.indexPath.empty()) st.search.indexPath = resolveIndexPath(st.search.indexPath);
    if (st.search.indexPath.empty()) {
        st.search.indexMsg = "未找到 prefab_search_index.json（可用 --index 或环境变量 PREFAB_SEARCH_INDEX 指定）";
        logLine(st, "[错误] " + st.search.indexMsg);
        return false;
    }
    st.search.sharedIndex.reset();
    const auto key = searchCatalogKey(st, "index");
    SearchCatalogEntry cached;
    if (findSearchCatalog(key, cached)) st.search.sharedIndex = cached.index;
    else {
        std::string err;
        auto index = std::make_shared<ordered_json>();
        if (!pr::loadSearchIndex(u8path(st.search.indexPath), *index, err)) {
            st.search.indexMsg = "索引加载失败：" + err;
            logLine(st, "[错误] " + st.search.indexMsg);
            return false;
        }
        st.search.sharedIndex = index;
        SearchCatalogEntry entry;
        entry.key = key; entry.root = workspacePathKey(st.prefabRoot);
        entry.index = std::move(index); entry.bytes = jsonMemory(*entry.index);
        storeSearchCatalog(std::move(entry));
    }
    st.search.indexLoaded = true;
    const int total = pr::intOr(pr::member(searchIndex(st), "total_prefabs"), 0);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "索引已加载（%d 个 prefab）：%s", total, st.search.indexPath.c_str());
    st.search.indexMsg = buf;
    logLine(st, st.search.indexMsg);
    return true;
}

// 结果列表填充完成后的统一收尾：列表滚回顶部并选中第一条。
// 搜索/相似搜索都是「命中即可见」的动作，落到列表中间或停在旧滚动位置会让首条结果看不见。

static void focusFirstResult(Application& app, WorkspaceState& st) {
    if (st.search.restoringResults) return;
    st.search.scrollResultsToTop = true;
    if (st.search.results.empty()) return;
    // 选中会加载并渲染，renderPrefab 会把状态行改写成「渲染 WxH，N ms，缺失精灵帧 N」；
    // 这里在选中后把状态行还原成搜索摘要（原交互口径：状态行给的是本次搜索的条数/耗时，
    // 渲染那行仍照常进日志面板）。
    const std::string info = st.search.resultInfo;
    const std::string status = st.logging.status;
    selectResult(app, st, 0);
    st.search.resultInfo = info;
    st.logging.status = status;
}

// 关键词搜索：先按精灵名（对应 search_prefabs_by_sprite_name），命中即用；
// 否则退回文本打分（search_prefabs）。与原版 _search_worker 的分派一致。
// 查询串 = 文本 + 已选结构/功能关键词（_compose_search_query）；
// 关键词过滤只作用于文本/相似两种模式（原版：apply_keyword_filter = 非目录 且 非精灵名搜索）。
static bool prepareQueryResults(WorkspaceState& st) {
    st.search.ensureResultVisibleFrames = 0;
    const std::string query = composeSearchQuery(st);
    if (query.empty()) { logLine(st, "请输入搜索关键词或选择结构/功能关键词"); return false; }
    if (!ensureIndex(st)) return false;
    st.search.executedQuery = st.search.searchBuf;
    const ULONGLONG t0 = GetTickCount64();
    std::vector<ordered_json> sprite = pr::searchPrefabsBySpriteName(searchIndex(st), query);
    std::vector<ordered_json> hits;
    if (!sprite.empty()) {
        st.search.resultMode = "sprite";
        hits = std::move(sprite);
    } else {
        st.search.resultMode = "query";
        // limit=0：不限条数，命中多少显示多少
        hits = pr::searchPrefabs(searchIndex(st), query, 0);
    }
    std::vector<ResultRow> rows;
    st.search.selResult = -1;
    st.search.keyboardSelectionAnchor = -1;
    st.search.selDirectory.clear();
    st.search.scrollDirectoryTarget.clear();
    // 精灵名搜索不套用关键词过滤（同原版）
    std::string ruleErr;
    std::vector<FilterRule> rules;
    if (st.search.resultMode == "query") {
        rules = selectedKeywordFilters(st, ruleErr);
        if (!ruleErr.empty()) {
            st.search.replaceResults({});
            logLine(st, "[错误] " + ruleErr);
            return false;
        }
    }
    int filteredOut = 0;
    for (const ordered_json& item : hits) {
        if (!itemMatchesKeywordFilters(item, rules)) { filteredOut++; continue; }
        rows.push_back(makeResultRow(item));
    }
    sortResultsForDisplay(rows);
    st.search.replaceResults(std::move(rows));
    char buf[320];
    const int shownCount = static_cast<int>(st.search.results.size());
    const unsigned long long elapsedMs = static_cast<unsigned long long>(GetTickCount64() - t0);
    if (rules.empty()) {
        // 没选结构/功能关键词（或精灵名搜索）时规则为空，必然过滤掉 0 条，提示里就不再占位
        std::snprintf(buf, sizeof(buf), "搜索「%s」：%s %d 条（%llu ms）", query.c_str(),
                      st.search.resultMode == "sprite" ? "精灵名" : "关键词", shownCount, elapsedMs);
    } else {
        std::snprintf(buf, sizeof(buf), "搜索「%s」：%s %d 条（过滤掉 %d，%llu ms）", query.c_str(),
                      st.search.resultMode == "sprite" ? "精灵名" : "关键词", shownCount, filteredOut, elapsedMs);
    }
    st.search.resultInfo = buf;
    st.logging.status = buf;
    logLine(st, st.search.resultInfo);
    // 摘要先进日志再选中：渲染日志排在搜索结果行之后，日志时序更自然；
    // 状态行由 focusFirstResult 在选中后还原为这条摘要
    return true;
}

void runSearch(Application& app, WorkspaceState& st) {
    clearPrefabRevealRequest(st);
    if (prepareQueryResults(st)) focusFirstResult(app, st);
}

// 相似度搜索：以当前加载的 prefab 为模板（对应 find_similar_prefabs）
static bool prepareSimilarResults(WorkspaceState& st, const std::string& source, const ordered_json* snapshot) {
    st.search.ensureResultVisibleFrames = 0;
    if (source.empty()) { logLine(st, "请先加载一个 prefab，再查找相似"); return false; }
    if (!ensureIndex(st)) return false;
    st.search.similarSource = source;
    const std::string prefabRoot =
        pr::strOr(pr::member(searchIndex(st), "prefab_root"), st.prefabRoot);
    const ULONGLONG t0 = GetTickCount64();
    pr::PrefabTree tree;
    std::string err;
    std::string bytes;
    const bool parsed = snapshot ? pr::parsePrefabTreeData(*snapshot, tree, err)
        : (readFileBin(u8path(source), bytes, err) && pr::parsePrefabTree(bytes, tree, err));
    if (!parsed) {
        logLine(st, "[错误] " + err);
        return false;
    }
    ordered_json target;
    try {
        target = pr::analyzePrefab(tree, u8path(source), u8path(prefabRoot),
                                   pr::canonicalPrefabRoot(u8path(prefabRoot)));
    } catch (const std::exception& e) {
        logLine(st, std::string("[错误] 分析目标 prefab 失败：") + e.what());
        return false;
    }
    // limit=0：不限条数，命中多少显示多少
    const std::vector<ordered_json> hits = pr::findSimilarPrefabs(searchIndex(st), target, 0);
    st.search.resultMode = "similar";
    std::vector<ResultRow> rows;
    st.search.selResult = -1;
    st.search.keyboardSelectionAnchor = -1;
    st.search.selDirectory.clear();
    st.search.scrollDirectoryTarget.clear();
    std::string ruleErr;
    const std::vector<FilterRule> rules = selectedKeywordFilters(st, ruleErr);
    if (!ruleErr.empty()) {
        st.search.replaceResults({});
        logLine(st, "[错误] " + ruleErr);
        return false;
    }
    int filteredOut = 0;
    for (const ordered_json& item : hits) {
        if (!itemMatchesKeywordFilters(item, rules)) { filteredOut++; continue; }   // 相似模式同样套用过滤
        rows.push_back(makeResultRow(item));
    }
    sortResultsForDisplay(rows);
    st.search.replaceResults(std::move(rows));
    const auto sourceName = u8path(source).stem().u8string();
    char buf[320];
    const int shownCount = static_cast<int>(st.search.results.size());
    const unsigned long long elapsedMs = static_cast<unsigned long long>(GetTickCount64() - t0);
    if (rules.empty()) {
        // 同搜索：没选结构/功能关键词时不必显示「过滤掉 0」
        std::snprintf(buf, sizeof(buf), "与「%s」相似：%d 条（%llu ms）", sourceName.c_str(),
                      shownCount, elapsedMs);
    } else {
        std::snprintf(buf, sizeof(buf), "与「%s」相似：%d 条（过滤掉 %d，%llu ms）", sourceName.c_str(),
                      shownCount, filteredOut, elapsedMs);
    }
    st.search.resultInfo = buf;
    st.logging.status = buf;
    logLine(st, st.search.resultInfo);
    return true;
}

void runFindSimilar(Application& app, WorkspaceState& st) {
    clearPrefabRevealRequest(st);
    if (prepareSimilarResults(st, st.currentAbs, &st.editDocument->doc.arr)) focusFirstResult(app, st);
}

bool prepareAutoSearch(WorkspaceState& staging, std::string& error) {
    error.clear();
    const std::string input = staging.search.searchBuf;
    bool prepared = false;
    const auto previousLogSize = staging.logging.log.size();
    try {
        if (staging.search.resultMode == "query" || staging.search.resultMode == "sprite") {
            std::snprintf(staging.search.searchBuf, sizeof(staging.search.searchBuf), "%s", staging.search.executedQuery.c_str());
            prepared = prepareQueryResults(staging);
        } else if (staging.search.resultMode == "similar") {
            const auto& current = staging.currentAbs.empty() ? staging.pendingRestore : staging.currentAbs;
            const ordered_json* snapshot = nullptr;
            if (samePrefabPath(staging.search.similarSource, current) && staging.editDocument &&
                staging.editDocument->doc.arr.is_array() && !staging.editDocument->doc.arr.empty())
                snapshot = &staging.editDocument->doc.arr;
            prepared = prepareSimilarResults(staging, staging.search.similarSource, snapshot);
        } else error = "当前列表不是搜索结果";
    } catch (const std::exception& exception) {
        error = exception.what();
    }
    std::snprintf(staging.search.searchBuf, sizeof(staging.search.searchBuf), "%s", input.c_str());
    if (!prepared && error.empty()) error = staging.logging.log.size() > previousLogSize
        ? staging.logging.log.back() : "搜索结果刷新失败";
    return prepared;
}

bool prepareCommandSearch(WorkspaceState& st, bool similar) {
    clearPrefabRevealRequest(st);
    return similar ? prepareSimilarResults(st,st.currentAbs,&st.editDocument->doc.arr) : prepareQueryResults(st);
}

bool prepareWorkspaceSearch(WorkspaceState& staging, const ordered_json& config, std::string& error) {
    error.clear();
    try {
        configureWorkspaceIndex(staging);
        const auto mode = config.is_object() ? config.value("result_mode", "directory") : "directory";
        bool restored = false;
        if (mode == "query" || mode == "sprite") {
            const std::string input = staging.search.searchBuf;
            std::snprintf(staging.search.searchBuf, sizeof(staging.search.searchBuf), "%s", staging.search.executedQuery.c_str());
            try { restored = prepareQueryResults(staging); }
            catch (...) {
                std::snprintf(staging.search.searchBuf, sizeof(staging.search.searchBuf), "%s", input.c_str());
                throw;
            }
            std::snprintf(staging.search.searchBuf, sizeof(staging.search.searchBuf), "%s", input.c_str());
        } else if (mode == "similar" && !staging.search.similarSource.empty()) {
            const ordered_json* snapshot = nullptr;
            if (samePrefabPath(staging.search.similarSource, staging.pendingRestore) &&
                staging.editDocument && staging.editDocument->doc.arr.is_array() && !staging.editDocument->doc.arr.empty())
                snapshot = &staging.editDocument->doc.arr;
            restored = prepareSimilarResults(staging, staging.search.similarSource, snapshot);
        }
        if (restored) return true;
        uint64_t directoryVersion = 0;
        const auto key = searchCatalogKey(staging, "directory", &directoryVersion);
        SearchCatalogEntry cached;
        if (findSearchCatalog(key, cached)) {
            staging.search.sharedDirectoryRows = cached.directory;
            staging.search.directories = cached.directories;
            staging.search.sharedDescByRel = cached.descriptions;
            staging.search.descKeyRoot = cached.descriptionRoot;
            staging.search.descByRelBuilt = true;
            staging.search.replaceResults(*cached.directory);
            staging.search.resultMode = "directory";
            staging.search.selResult = staging.search.keyboardSelectionAnchor = -1;
            staging.search.selDirectory.clear(); staging.search.scrollDirectoryTarget.clear();
            staging.search.resultInfo = "目录列表：" + std::to_string(staging.search.results.size()) + " 个 prefab";
            staging.logging.status = staging.search.resultInfo;
            logLine(staging, staging.search.resultInfo);
        } else {
            if (!prepareDirectoryResults(staging, error)) return false;
            auto rows = std::make_shared<const std::vector<ResultRow>>(staging.search.results);
            staging.search.sharedDirectoryRows = rows;
            SearchCatalogEntry entry;
            entry.key = key; entry.root = workspacePathKey(staging.prefabRoot);
            entry.directoryVersion = directoryVersion;
            entry.directory = rows; entry.descriptions = staging.search.sharedDescByRel;
            entry.directories = staging.search.directories;
            entry.descriptionRoot = staging.search.descKeyRoot;
            entry.bytes = directoryMemory(*rows) + (entry.descriptions ? descriptionMemory(*entry.descriptions) : 0);
            for (const auto& directory : entry.directories) entry.bytes += sizeof(std::string) + directory.capacity();
            storeSearchCatalog(std::move(entry));
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        logLine(staging, "[错误] 分页搜索恢复失败：" + error);
        return false;
    }
}

// ---------------- 动态 Widget 列表 ----------------
// 由 collectDynamicWidgetRecords 的产物构造列表行；口径对应 gui.py
// _dynamic_widget_list_text / _dynamic_widget_host_label（同名加宿主后缀、条件标记）
void buildDynamicRows(WorkspaceState& st, const ordered_json& records, const std::string& prefabAbs) {
    const std::string selectedId = samePrefabPath(st.currentAbs, prefabAbs) &&
        st.search.selDyn >= 0 && st.search.selDyn < static_cast<int>(st.search.dynRows.size()) ? st.search.dynRows[st.search.selDyn].id : "";
    st.search.dynRows.clear();
    st.search.selDyn = -1;
    st.search.dynTitle.clear();
    if (!records.is_array()) return;
    // 按 id 去重（对应 _dynamic_widget_item_map 的键集合）
    std::vector<const ordered_json*> items;
    std::set<std::string> seen;
    for (const ordered_json& r : records) {
        const std::string id = pr::strOr(pr::member(r, "id"), "");
        if (id.empty() || seen.count(id) > 0) continue;
        seen.insert(id);
        items.push_back(&r);
    }
    if (items.empty()) return;
    std::map<std::string, int> nameCounts;
    for (const ordered_json* it : items) nameCounts[pr::strOr(pr::member(*it, "name"), "")]++;
    for (const ordered_json* it : items) {
        DynamicRow row;
        row.id = pr::strOr(pr::member(*it, "id"), "");
        row.name = pr::strOr(pr::member(*it, "name"), "");
        const std::string hostNodeName = pr::strOr(pr::member(*it, "host_node_name"), "");
        const std::string parentVar = pr::strOr(pr::member(*it, "parent_var"), "");
        row.host = hostNodeName.empty() ? parentVar : hostNodeName;
        row.path = pr::strOr(pr::member(*it, "path"), "");
        row.luaPath = pr::strOr(pr::member(*it, "lua_path"), "");
        const ordered_json& hid = pr::member(*it, "host_node_id");
        row.hostItemIndex = hid.is_string() ? std::atoi(hid.get<std::string>().c_str())
                                            : pr::intOr(hid, -1);
        std::string suffixes;
        auto addSuffix = [&](const std::string& s) {
            if (s.empty()) return;
            if (!suffixes.empty()) suffixes += " / ";
            suffixes += s;
        };
        if (nameCounts[row.name] > 1) addSuffix(row.host.empty() ? row.id : row.host);
        row.conditional = pr::truthy(pr::member(*it, "conditional"));
        if (row.conditional) addSuffix("条件");
        row.text = suffixes.empty() ? row.name : row.name + " (" + suffixes + ")";
        if (!selectedId.empty() && row.id == selectedId) st.search.selDyn = static_cast<int>(st.search.dynRows.size());
        st.search.dynRows.push_back(std::move(row));
    }
    st.search.dynTitle = std::filesystem::path(u8path(prefabAbs)).filename().u8string() + " 动态加载了：";
}

// 由 collectDynamicWidgetGeometry 构造画布命中矩形（bottom → top，口径同 boundsToManifest）
void buildDynamicGeometry(WorkspaceState& st, const ordered_json& geometry, double canvasH) {
    st.canvas.dynGeom.clear();
    st.canvas.dynHoverCands.clear();
    st.canvas.dynHoverIdx = 0;
    if (!geometry.is_array()) return;
    for (const ordered_json& g : geometry) {
        const std::string id = pr::strOr(pr::member(g, "id"), "");
        if (id.empty()) continue;
        int rowIndex = -1;
        for (int i = 0; i < static_cast<int>(st.search.dynRows.size()); i++) {
            if (st.search.dynRows[i].id == id) { rowIndex = i; break; }
        }
        if (rowIndex < 0) continue;   // 与列表口径保持一致：不可显示的不参与命中
        const ordered_json& jl = pr::member(g, "left");
        const ordered_json& jb = pr::member(g, "bottom");
        const ordered_json& jw = pr::member(g, "width");
        const ordered_json& jh = pr::member(g, "height");
        if (!jl.is_number() || !jb.is_number() || !jw.is_number() || !jh.is_number()) continue;
        DynGeom dg;
        dg.id = id;
        dg.rowIndex = rowIndex;
        dg.l = static_cast<float>(pr::numOr(jl, 0.0));
        dg.t = static_cast<float>(canvasH - pr::numOr(jb, 0.0) - pr::numOr(jh, 0.0));
        dg.r = dg.l + static_cast<float>(pr::numOr(jw, 0.0));
        dg.b = dg.t + static_cast<float>(pr::numOr(jh, 0.0));
        st.canvas.dynGeom.push_back(dg);
    }
}

// 选中结果行：加载并渲染该 prefab（对应 gui.py._on_result_selected）；
// 精灵名命中时尝试在画布/树中选中被命中的节点（按 node_name 匹配骨架节点名）
void selectResult(Application& app, WorkspaceState& st, int i) {
    if (i < 0 || i >= static_cast<int>(st.search.results.size())) return;
    clearPrefabRevealRequest(st);
    if (i != st.search.ensureResultVisibleIndex) st.search.ensureResultVisibleFrames = 0;
    st.search.keyboardSelectionAnchor = -1;
    const ResultRow row = st.search.results[i];   // 渲染可能重建 results 之外的状态，这里先复制
    if (row.path.empty()) { logLine(st, "该结果没有绝对路径，无法加载"); return; }
    const auto root = otherProjectPrefabRoot(st, row.path);
    if (!root.empty()) {
        requestWorkspace(app, "new", st.workspaceId, row.path, root);
        return;
    }
    if (st.editing.deferOpen && !samePrefabPath(row.path, st.currentAbs)) {
        st.editing.pendingOpenPath = row.path; st.editing.pendingClose = false;
        st.editing.pendingAction = true; st.editing.actionApproved = false;
        return;
    }
    if (st.hdProject) {
        if (st.loading.previewPath.empty() && !st.preview.previewInvalidated &&
            samePrefabPath(row.path, st.currentAbs)) {
            selectLoadedResult(st, i);
        } else {
            st.search.selResult = i;
            st.search.selDirectory.clear();
            st.search.scrollDirectoryTarget.clear();
            app.workspaceLoader.requestPreview(app, st, row.path);
        }
        return;
    }
    bool anyDrafts = st.panels.inspectorUi.hasDrafts();
    if (app.sessionReady) for (const auto& workspace : app.session.workspaces)
        if (workspace->editDocument == st.editDocument) anyDrafts |= workspace->panels.inspectorUi.hasDrafts();
    if (samePrefabPath(row.path, st.currentAbs) && !st.editDocument->dirty() && !anyDrafts) {
        std::string bytes, readError;
        if (readFileBin(u8path(row.path), bytes, readError) && bytes != st.editDocument->sourceBytes) {
            inspector::EditDocument updated;
            const auto error = updated.load(u8path(row.path));
            if (!error.empty()) { logLine(st, "[错误] " + error); return; }
            const auto revision = st.editDocument->revision;
            updated.onEdited = std::move(st.editDocument->onEdited);
            *st.editDocument = std::move(updated); st.editDocument->revision = revision + 1; st.preview.renderedRevision = 0;
            st.panels.inspectorUi.reset();
            if (!st.panels.inspectorDocked) st.panels.showInspector = false;
            clearSelection(st);
            st.selection.hiddenNodes.clear(); st.selection.forcedVisibleNodes.clear();
        }
    }
    st.preview.openSummaryPending = true;
    if (!renderPrefab(app, st, row.path)) { st.search.ensureResultVisibleFrames = 0; return; }
    selectLoadedResult(st, i);
}

void selectLoadedResult(WorkspaceState& st, int i) {
    st.search.selResult = i;
    if (i < 0 || i >= static_cast<int>(st.search.results.size())) return;
    const auto& row = st.search.results[i];
    st.search.selDirectory.clear();
    st.search.scrollDirectoryTarget.clear();
    expandResultAncestors(st, row);
    if (row.isSprite) {
        for (const ordered_json& m : row.spriteMatches) {
            const std::string nodeName = pr::strOr(pr::member(m, "node_name"), "");
            if (nodeName.empty()) continue;
            bool found = false;
            for (int h = 0; h < static_cast<int>(st.selection.hits.size()); h++) {
                if (st.selection.hits[h].name == nodeName) { selectHit(st, h); found = true; break; }
            }
            if (found) break;
            logLine(st, "精灵命中节点未在当前骨架中找到：" + nodeName);
        }
    }
}
}
