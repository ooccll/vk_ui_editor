#pragma once
// dynamic_widgets.h — Lua 动态子控件注入与元数据（对应 core._inject_dynamic_widgets 等）
#include "prefab_tree.h"
#include "font_resolve.h"
#include "dx_localization.h"

#include <set>

namespace pr {

struct InjectOptions {
    bool showConditional = true;
    // 与 Python log_fn 对应；为空表示不记录日志（不影响注入结果）
    std::function<void(const std::string&)> log;
    PreviewFontOverride previewFont;
    std::string uiRoot;
    std::string dxLocale;
    int dxFontSizeOffset = 0;
    std::vector<DxLocalizationDependency>* dxLocalizationDependencies = nullptr;
    std::set<int> hiddenPreviewNodes;
    std::set<int> forcedVisiblePreviewNodes;
};

// 对应 core._inject_dynamic_widgets_recursive：自 prefab 根逐节点注入动态子控件。
// holder 持有注入子控件的解析树（生命周期）；prefabPath 用于推导项目路径。
void injectDynamicWidgetsRecursive(Node* root, PrefabTree& holder, const std::string& prefabPath,
                                   const InjectOptions& opt);

// 对应 core._collect_dynamic_widget_records（会先补齐 id）
ordered_json collectDynamicWidgetRecords(Node* root);

// 对应 core._collect_dynamic_widget_names
std::vector<std::string> collectDynamicWidgetNames(Node* root);

// 诊断/对拍用：动态子控件（含其子树根）的绝对包围盒。
// hiddenNodes/forcedVisibleNodes 口径同 renderer.collect_dynamic_widget_screen_rects：
// 宿主（含其祖先链）不可见时整棵子树不产出几何；注入子树内部不再套这两个集合，只看自身 active。
// 不传时（CLI）等价于「都可见」，输出与旧版一致。
ordered_json collectDynamicWidgetGeometry(Node* root,
                                          const std::set<int>& hiddenNodes = {},
                                          const std::set<int>& forcedVisibleNodes = {});

} // namespace pr
