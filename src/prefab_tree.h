#pragma once
// prefab_tree.h — prefab JSON → 节点/组件树（对应参考实现的 prefab_parser.py）
#include "render_cli.h"
#include "text_label.h"
#include "text_rich.h"

#include <array>
#include <optional>

namespace pr {

struct Node;
struct Image;
struct DxFontSchemeStyle;

// 注入的动态子控件（对应 core._inject_dynamic_widgets 追加到 node.dynamic_children 的记录）
struct DynamicChild {
    std::string name;
    bool conditional = false;
    std::string prefabPath;
    std::string parentVar;
    std::string hostNodeId;    // str(host.idx)
    std::string hostNodeName;
    std::string source;
    std::string luaPath;
    int lineNumber = 0;
    std::string id;            // 由 ensureDynamicWidgetIds 填充
    Node* node = nullptr;      // 注入的子 prefab 根（解析失败时为空）
};

// 对应 Python 的 Component。data 指向 PrefabTree::componentObjects 中的组件对象——
// 引擎对双重列表的组件每次引用都实例化一份，但序列化对象是同一个，行为 owner 取
// 组件序列化 node 字段；共享同一个对象也意味着 Widget 写回对所有引用同时可见。
struct Comp {
    std::string type;
    int sourceIndex = -1;
    ordered_json* data = nullptr;   // 非空（指向树内存储）
    Node* owner = nullptr;

    bool enabled() const;
    const ordered_json& json() const { return *data; }
};

// 对应 Python 的 PrefabNode。数值字段统一按 double 参与计算；
// 状态导出需要原样透传的组件字段直接读 Comp::data（保留 int/float 之别）。
struct Node {
    // GUI-only image payload. Never parsed from or serialized to prefab JSON.
    std::shared_ptr<const Image> externalImage;
    int idx = -1;
    std::string name;
    bool active = true;

    double width = 0.0, height = 0.0;
    double anchorX = 0.5, anchorY = 0.5;
    double posX = 0.0, posY = 0.0, posZ = 0.0;
    double quatX = 0.0, quatY = 0.0, quatZ = 0.0, quatW = 1.0;
    double eulerZ = 0.0;
    double scaleX = 1.0, scaleY = 1.0, scaleZ = 1.0;
    double skewX = 0.0, skewY = 0.0;
    double opacity = 255.0;
    int colorR = 255, colorG = 255, colorB = 255, colorA = 255;

    std::vector<Comp> comps;
    std::vector<Node*> children;
    Node* parent = nullptr;
    Node* prefabRoot = nullptr;

    // Lua 动态子控件（对应 PrefabNode.dynamic_children）
    std::vector<DynamicChild> dynamicChildren;
    // LuaBind 变量名 → 绑定节点（对应 PrefabNode.lua_variable_nodes）
    std::map<std::string, Node*> luaVariableNodes;

    // 布局计算字段（对应 Python 侧动态挂到节点上的属性）
    double absLeft = 0.0, absBottom = 0.0, absWidth = 0.0, absHeight = 0.0;
    double worldAnchorX = 0.0, worldAnchorY = 0.0, worldRotationZ = 0.0;
    double worldScaleX = 1.0, worldScaleY = 1.0, worldScaleZ = 1.0;
    double linA = 1.0, linB = 0.0, linC = 0.0, linD = 1.0;
    bool hasLinear = false;
    // 渲染路径用：节点自身尺寸乘世界缩放的绝对值（不参与轴对齐包围盒）
    double worldRenderWidth = 0.0, worldRenderHeight = 0.0;

    // 文本组件刷新结果（对应 Python 动态挂到节点上的 _label_layout / _rich_text_layout）
    bool hasLabelLayout = false;
    std::shared_ptr<LabelLayout> labelLayout;
    std::shared_ptr<const WrapLabelMetrics> wrapLabelMetrics;
    std::shared_ptr<const WrapLabelLayout> wrapLabelLayout;
    std::shared_ptr<const DxLabelEllipsis> labelEllipsis;
    std::shared_ptr<const std::array<double, 4>> widgetDesignBaseline;
    std::string labelFontFile;   // acquireFont 实际落到的字体文件（绘制用）
    // GUI game-font override, resolved before layout; never serialized.
    std::string previewFontFile;
    double previewFontOffsetY = 0;
    std::shared_ptr<const DxFontSchemeStyle> labelFontScheme;
    std::optional<std::array<int, 3>> labelSchemeColor;
    std::shared_ptr<RichLayout> richLayout;
    std::optional<std::string> localizedText;
    int localizedTextComponent = -1;

    const std::string* localizedTextFor(const Comp& component) const {
        return localizedText && localizedTextComponent == component.sourceIndex ? &*localizedText : nullptr;
    }
    std::string effectiveText(const Comp& component) const;
    const std::string* labelDisplayOverride(const Comp& label) const {
        return labelEllipsis ? &labelEllipsis->displayText : localizedTextFor(label);
    }
    std::string displayedLabelText(const Comp& label) const;

    std::array<int, 3> labelColor() const {
        return labelSchemeColor.value_or(std::array<int, 3>{colorR, colorG, colorB});
    }

    // 组件查找（对应 PrefabNode.get_component / get_enabled_component / get_components）
    Comp* getComponent(const std::string& type);
    Comp* getEnabledComponent(const std::string& type);
    std::vector<Comp*> getComponents(const std::string& type);

    Comp* label() { return getEnabledComponent("cc.Label"); }
    Comp* richText() { return getEnabledComponent("cc.RichText"); }
    Comp* sprite() { return getEnabledComponent("cc.Sprite"); }
    Comp* widget() { return getEnabledComponent("cc.Widget"); }
    Comp* progressBar() { return getEnabledComponent("cc.ProgressBar"); }
};

struct PrefabTree {
    std::vector<std::unique_ptr<Node>> storage;   // 保序持有所有节点
    std::map<int, Node*> byIdx;                   // 对应 Python 的 nodes 字典
    std::map<int, ordered_json> componentObjects; // 对应 component_objects：数组下标 → 组件对象
    std::map<int, ordered_json> luaVariables;      // cc.LuaVariable
    std::map<int, ordered_json> luaVariableTables; // cc.LuaVariableTable
    // 注入的动态子控件各自的解析树（生命周期跟随本 PrefabTree）
    std::vector<std::unique_ptr<PrefabTree>> injectedTrees;
    Node* root = nullptr;
};

// 解析已读取的 prefab JSON 文本（允许 UTF-8 BOM）；成功返回 true
bool parsePrefabTree(const std::string& jsonText, PrefabTree& out, std::string& err);
bool parsePrefabTreeData(const ordered_json& data, PrefabTree& out, std::string& err);
// 读取并解析 .prefab 文件
bool loadPrefabTree(const fs::path& path, PrefabTree& out, std::string& err);

// 对应 prefab_parser.find_variable_node：先查 LuaBind 变量绑定，再按节点名广度优先回退
Node* findVariableNode(Node* root, const std::string& varName);

} // namespace pr
