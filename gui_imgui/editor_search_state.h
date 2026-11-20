#pragma once
#include "editor_common.h"
#include <array>

namespace editor {

// 默认底部预留（96 DPI）：分隔条 + 约三行日志
// 结果列表行（目录浏览 / 关键词 / 精灵名 / 相似度 共用同一模型，对应 gui.py 的
// _search_results；列表列口径：预制 / 描述——「预制」列只显示文件名，完整相对路径在悬停提示里）
struct ResultRow {
    std::string name;         // 列 Prefab
    std::string scoreText;    // 列 匹配度
    std::string relPath;      // rel_path（排序用；列表里不直接显示）
    std::string fileName;     // 列 预制：rel_path 的文件名部分（**不含** .prefab；右键复制同一值）
    std::string relShow;      // rel_path + " | reasons"（悬停提示用；提示里还会再换行附上 desc）
    std::string reasons;      // 诊断理由（joined）
    std::string desc;         // 列 描述（tab_descs 以 " / " 连接）
    std::string path;         // 绝对路径（选中即加载、渲染）
    double score = 0.0;       // 匹配度（整数打分）
    double scoreFloat = 0.0;  // 排序用：优先 score_float，缺省回落到 score
    int typePriority = 2;     // panel=0 / widget=1 / 其它=2（对应 _result_type_priority）
    bool isSprite = false;    // 精灵名命中（携带 sprite_matches）
    std::vector<ordered_json> spriteMatches;
};

// 动态 Widget 列表行（对应 gui.py 的 _dynamic_widget_tree：左栏结果列表下方）
struct DynamicRow {
    std::string id, name, text, host;   // text = 列表显示名（含同名/条件后缀），host = 宿主列
    std::string path, luaPath;          // 动态控件来源 prefab / 引用它的 lua
    int hostItemIndex = -1;             // 宿主节点 idx（= itemIndex），用于联动选中
    bool conditional = false;           // conditional（决定叠加标签前缀 [Cond]/[Dynamic]）
};

struct SearchState {
    // Files and directories are separate: flat/search result counts remain prefab-only.
    std::vector<std::string> directories;
    std::string selectedDirectoryAbs;
    struct FileAction {
        std::string kind, path, error;
        std::array<char, 1024> name{};
        bool focus = false, submit = false, open = false, confirmed = false;
        int startedFrame = -1, drawnFrame = -1;
        std::set<uint64_t> approvedDiscard;
    } fileAction;
    uint64_t directoryGeneration = 0;
    bool indexExplicit = false;
    bool autoIndex = true;
    bool restoringResults = false;
    std::string executedQuery, similarSource;
    char searchBuf[256] = "";
    // 界面结构/功能共用单选组，空串 =「不限」；CLI 兼容两个关键词同时指定。
    std::string selStructure;
    std::string selFunction;

    // 结果列表（左栏主体）
    std::vector<ResultRow> results;
    // 行号与排序后的结果快照绑定。路径索引只做词法规范化，构建时无需访问每个文件。
    std::unordered_map<std::string, int> resultByPath;
    std::string locatedPrefabPath;
#ifdef EDITOR_ENABLE_GUI_TESTS
    size_t resultPathIndexBuilds = 0, resultIdentityScans = 0;
#endif
    void replaceResults(std::vector<ResultRow> rows);
    void rebuildResultPaths();
    int selResult = -1;
    int keyboardSelectionAnchor = -1; // 最近一次按名称定位到的结果；下一次方向键从此处开始
    std::string resultMode;      // directory / query / sprite / similar
    std::string resultInfo;      // 左栏标题行
    bool directoryView = false;  // false = 平铺结果表，true = 按相对路径显示目录树
    bool directoryExpansionInitialized = false;
    std::set<std::string> expandedDirectories;
    // 保存节点为 prefab 后，留在当前文档并等待目录刷新后定位新文件。
    // 保存路径不在当前列表根目录下时为空，不切换列表根目录。
    std::string pendingPrefabRevealPath;
    std::string pendingPrefabSelectionPath;
    std::string prefabRevealScrollPath;
    bool pendingPrefabDropFeedback = false;
    struct PrefabDropFlash {
        std::string path; // 规范化绝对路径；刷新和排序不会改变目标
        std::string rowPath; // 当前结果快照中的路径，绘制时避免逐行访问文件系统
        double started = -1;
        float alpha = 0;
    } prefabDropFlash;
    std::string nodeDropDirectory; // 当前帧有效落点，供节点拖拽提示使用
    ImGuiID nodeDropHoverId = 0;
    double nodeDropHoverStarted = 0;
    bool nodeDropRowHovered = false, nodeDropHoverSeen = false;
    int directoryRevealFrames = 0; // 一次定位请求跨两帧等待展开后的内容高度稳定，隐藏时不消费
    std::string selDirectory;       // 目录视图中键盘定位到的目录路径（正斜杠）
    std::string scrollDirectoryTarget; // 目录视图中待滚动到的目录路径
    bool resultListFocused = false;
    ImGuiID searchInputId = 0;      // 当前帧搜索输入框；列表收起时清零
    int listFocusTarget = 0;        // 1=预制结果列表，2=动态 Widget 列表
    // 当前打开的 prefab 是否在本帧列表视口中可见；列表收起时沿用收起前的记录。
    bool currentPrefabVisible = false;
    int currentPrefabResultIndex = -1;
    // 列表收起后保留收起前的可见性；这样收起前已可见的 prefab 不会凭空出现定位按钮。
    std::string currentPrefabVisiblePathWhileCollapsed;

    // 搜索索引（schema v9，进程内直连内核 search_index）
    std::string indexPath;
    std::string indexMsg;
    bool indexLoaded = false;
    ordered_json index; // Legacy value; sharedIndex takes precedence when loaded.
    std::shared_ptr<const ordered_json> sharedIndex;
    std::shared_ptr<const std::vector<ResultRow>> sharedDirectoryRows;
    // 目录浏览用的描述表：rel_path（正斜杠）→ tab_descs 连接串。
    // 目录扫描本身没有描述，靠索引补；与搜索结果共用同一份描述口径。
    bool descByRelBuilt = false;
    std::unordered_map<std::string, std::string> descByRel;
    std::shared_ptr<const std::unordered_map<std::string, std::string>> sharedDescByRel;
    // descByRel 的键是「索引构建时的根」下的相对路径，可能与当前所选根不同
    // （浏览索引根的子目录、或反过来），查找时按它重算键（见 descKeyFor）。
    std::string descKeyRoot;

    // 动态 Widget 列表（Lua 动态开启且实际解析到控件时显示；对应 _dynamic_widget_tree）
    std::vector<DynamicRow> dynRows;
    int selDyn = -1;
    std::string dynTitle;
    int dynCtxRequest = -1;   // 本帧请求打开动态控件菜单的行号
    int dynCtxIndex = -1;     // 菜单目标行号
    bool scrollResults = false;
    int ensureResultVisibleFrames = 0; // 方向键仅滚到可见；两帧等待目录展开后的滚动范围稳定
    int ensureResultVisibleIndex = -1; // 延迟打开完成前，不消费旧选中行的滚动请求
    bool scrollResultsToTop = false;   // 搜索/相似搜索结束后把结果列表滚回顶部
    bool restoreResultsScroll = false;
    bool restoreResultsContent = false; // 删除关闭分页时，首帧沿用列表高度，避免滚动范围暂时变成零
    float resultsContentHeight = 0.0f;
    bool restoreDynamicScroll = false;
    float resultsScrollY = 0.0f;
    float dynamicScrollY = 0.0f;
};

// ---------------- 结构/功能关键词过滤（对应 gui.py 的 STRUCTURE/FUNCTION_FILTER_RULES）----------------
struct KeywordOption {
    const char* value;   // 传给查询与规则表的键（原版 (value, label) 的第一项）
    const char* label;   // 界面显示文案
};

// search_index.STRUCTURE_KEYWORD_OPTIONS
const KeywordOption kStructureKeywordOptions[] = {
    {"全屏", "全屏（fullscreen）"},     {"弹窗", "弹窗（popup）"},
    {"左侧", "左侧（left side）"},      {"右侧", "右侧（right side）"},
    {"中部内容", "中部内容（middle content）"}, {"底部导航", "底部导航（bottom nav）"},
    {"页签", "页签（tab）"},            {"列表", "列表（list）"},
    {"表格视图", "表格视图（LuaTableView）"}, {"滚动区", "滚动区（scrollview）"},
    {"蒙版/遮罩", "蒙版/遮罩（mask）"}, {"单选切换", "单选切换（toggle）"},
    {"输入框", "输入框（editbox）"},     {"树状", "树状（tree）"},
    {"进度", "进度（progress）"},        {"滑动条", "滑动条（slider）"},
    {"翻页", "翻页（pageview）"},
};

// search_index.FUNCTION_KEYWORD_OPTIONS
const KeywordOption kFunctionKeywordOptions[] = {
    {"按钮", "按钮（button）"}, {"奖励", "奖励（reward）"}, {"帮助", "帮助（help）"},
    {"货币", "货币（currency）"}, {"头像", "头像（head）"}, {"下载", "下载（download）"},
    {"背包", "背包（bag）"},     {"确认", "确认（confirmation）"},
};

struct FilterRule {
    std::vector<std::string> types, tags, tokens;
};

using FilterRuleTable = std::map<std::string, FilterRule>;

struct DirectoryNameLess {
    bool operator()(const std::string& a, const std::string& b) const {
        if (a == b) return false;
        const auto wideA = std::filesystem::u8path(a).wstring();
        const auto wideB = std::filesystem::u8path(b).wstring();
        const int order = CompareStringOrdinal(wideA.c_str(), static_cast<int>(wideA.size()),
                                               wideB.c_str(), static_cast<int>(wideB.size()), TRUE);
        if (order == CSTR_LESS_THAN) return true;
        if (order == CSTR_GREATER_THAN) return false;
        // Keep differently cased keys distinct while displaying them together.
        return a < b;
    }
};

struct DirectoryResultNode {
    std::string name;
    std::string path;
    std::string absoluteDirectory; // 从结果绝对路径反推，不能假定 rel_path 相对当前列表根
    std::map<std::string, DirectoryResultNode, DirectoryNameLess> directories;
    std::vector<int> files;
};

struct ListTypingTarget {
    std::string name;
    std::string directoryPath;
    int resultIndex = -1;
};

struct DirectoryRevealTarget {
    std::string folder;
    bool folderSeen = false, fileSeen = false;
    float folderY = 0, fileTop = 0, fileBottom = 0;
};

}
