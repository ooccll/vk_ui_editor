#pragma once
#include "prefab_cli.h"
#include <deque>
#include <functional>
#include <memory>
#include <string_view>

namespace inspector {

struct Property {
    std::string name, key, label, type, tooltip;
    ordered_json fallback;
    ordered_json enums;
    std::vector<std::string> aliases;
    bool multiline = false, readOnly = false, array = false;
    bool integer = false;
    bool storedOnly = false;
    double wheelStep = 1;
    double min = -std::numeric_limits<double>::infinity();
    double max = std::numeric_limits<double>::infinity();
};

std::string objectType(const ordered_json& object);
enum class PropertyList { All, Inspector };
std::vector<Property> properties(const ordered_json& object, PropertyList list = PropertyList::All, bool dxProject = false);
std::string storageKey(const ordered_json& object, const Property& property);
ordered_json propertyValue(const ordered_json& object, const Property& property);
Property propertyFor(const ordered_json& object, const std::string& key, bool dxProject = false);
std::string widgetSizeTargetError(const ordered_json& objects, int widget, int target);
std::string widgetPositionTargetError(const ordered_json& objects, int widget, int target, bool dxProject);
std::string dxScrollbarReferenceError(const ordered_json& objects, int owner, std::string_view field, int target);
ordered_json labelOverflowForWritingMode(const ordered_json& label, const ordered_json& overflow);
bool labelAutoEllipsisEnabled(const ordered_json& label);
bool isInternalField(const std::string& key);
bool isValueObjectType(const std::string& type);
bool isAssetType(const std::string& type);
bool isAssignable(const std::string& actual, const std::string& expected);

struct ComponentChoice { std::string type, name, category; ordered_json defaults; };
const std::vector<ComponentChoice>& componentCatalog(bool dxProject = false);

struct NodeSnapshot {
    std::string entryId, sourcePath, sourceNodePath, nodeName, copiedAt;
    int sourceNode = -1;
    ordered_json objects;
};
std::string validateNodeSnapshot(const NodeSnapshot& snapshot);
struct NodePasteResult {
    std::string error;
    std::vector<int> roots;
};
struct NodeCreateResult {
    std::string error;
    int nodeId = -1;
};
struct NodeRemoval {
    std::string error;
    int parent = -1;
    std::set<int> nodes, removedObjects;
};
enum class NodeMovePlacement { Before, After, AsChild };
struct NodeMoveResult {
    std::string error;
    bool changed = false;
};

struct ComponentSnapshot {
    uint64_t entryId = 0;
    std::string sourcePath, sourceNodePath, type;
    std::string sourceIdentity;
    int sourceNode = -1, sourceComponent = -1;
    std::map<int, ordered_json> objects;
    std::map<int, uint64_t> sourceTokens;
};
struct ComponentPasteItem {
    uint64_t entryId = 0;
    std::string type, error;
    int targetId = -1, clearedReferences = 0;
    bool overwritten = false;
};
struct ComponentPasteResult {
    std::string error;
    std::vector<ComponentPasteItem> items;
    std::set<int> removedObjects;
};
struct ComponentRemoval {
    std::string error;
    std::vector<int> components;
    std::set<int> removedObjects;
};
class ComponentClipboard {
public:
    const std::vector<ComponentSnapshot>& entries() const { return entries_; }
    uint64_t revision() const { return revision_; }
    uint64_t store(ComponentSnapshot snapshot);
    void erase(uint64_t entryId);
    void clear() { if (!entries_.empty()) { entries_.clear(); ++revision_; } }
private:
    uint64_t nextId_ = 1;
    uint64_t revision_ = 0;
    std::vector<ComponentSnapshot> entries_;
};

class EditDocument {
public:
    PrefabDoc doc;
    ordered_json saved;
    std::string sourceBytes;
    bool modified = false;
    uint64_t revision = 0;
    // 有效编辑、撤销和重做改变文档后通知；加载、保存和放弃不触发。
    std::function<void(const EditDocument&)> onEdited;
    std::set<int> activeChanges;
    std::set<int> removedObjects;
    // 增量预览：记录自上次渲染后内容/几何可能变化的节点 id（== Node::idx）。
    // dirtyAll 表示无法定位到具体节点（结构改动、整体重载等），必须整图重绘。
    std::set<int> dirtyNodeIds;
    bool dirtyAll = true;

    std::string load(const fs::path& path);
    // Adopt a validated disk version as one undo step. Disk baseline is NOT undoable.
    std::string applyExternalSnapshot(PrefabDoc next, std::string bytes);
    void createEmpty(const fs::path& prefabDirectory = {});
    bool hasDocument() const { return validObject(rootId(doc.arr)) && isNode(doc.arr[rootId(doc.arr)]); }
    bool isUntitled() const { return untitled_; }
    const fs::path& projectContextPath() const { return isUntitled() ? untitledPrefabDirectory_ : doc.path; }
    bool isDxProject() const;
    void setUntitledPrefabDirectory(const fs::path& dir);
    const std::string& identity() const { return identity_; }
    std::string save();
    std::string saveAs(const fs::path& path, bool overwrite = false);
    void discard();
    bool dirty() const { return isUntitled() || modified; }
    bool canUndo() const { return historyDepth_ == 0 && !undoHistory_.empty(); }
    bool canRedo() const { return historyDepth_ == 0 && !redoHistory_.empty(); }
    bool undo();
    bool redo();
    // 在隔离副本上校验整批编辑，成功后仅提交内容与对象令牌；保留原文档历史、保存基准和回调。
    // callback 不得保留临时文档引用。失败或无改动不增加 revision、不清除 redo。
    std::string applyAtomic(const std::function<std::string(EditDocument&)>& edit);
    bool historyBusy() const { return historyDepth_ != 0; }
    static uint64_t newHistoryGroup();
    // 嵌套事务只记录最外层的前后状态，让关联字段和批量操作作为一步撤销。
    class HistoryTransaction {
    public:
        explicit HistoryTransaction(EditDocument& document, uint64_t mergeGroup = 0);
        ~HistoryTransaction() noexcept(false);
        HistoryTransaction(const HistoryTransaction&) = delete;
        HistoryTransaction& operator=(const HistoryTransaction&) = delete;
    private:
        EditDocument& document_;
    };
    bool validObject(int id) const;
    std::vector<Property> listProperties(int id, PropertyList list = PropertyList::All) const;
    Property describeProperty(int id, const std::string& key) const;
    int editBoxPlaceholderLabel(int id) const;
    ordered_json value(int id, const std::string& pointer) const;
    std::string set(int id, const std::string& pointer, const ordered_json& value);
    // 文本编辑会话：每次写入立即通知预览，相邻同组写入合为一步撤销。
    // session 初始为 0；失焦/提交后调用方置 0，下一次输入开启新组。
    std::string setTextDuringEdit(int id, const std::string& pointer, const std::string& value, uint64_t& session);
    std::string setProperty(int id, const Property& property, const ordered_json& value);
    std::string setDxStringBinding(int id, const std::string& table, const std::string& key);
    // 移动工具按快照更新变换及 Widget 边距；全部校验通过后才修改，null 边距恢复缺省字段。
    std::string setPositionMove(int nodeId, const ordered_json& trs, int widgetId,
                                const ordered_json& margins);
    std::string setWidgetOffset(int id, const std::string& name, const std::string& text);
    std::string resizeArray(int id, const std::string& pointer, int removeIndex,
                            const std::string& elementType);
    std::string canAddComponent(int nodeId, const std::string& type) const;
    std::string addComponent(int nodeId, const std::string& type, int* addedId = nullptr);
    uint64_t objectToken(int id) const;
    std::string copyNode(int nodeId, NodeSnapshot& snapshot) const;
    // 将节点及完整子树另存为一个独立的 Cocos Creator prefab；不改变当前文档。
    std::string saveNodeAsPrefab(int nodeId, const fs::path& path, bool overwrite = false) const;
    NodeCreateResult createNode(int parentId);
    NodeCreateResult createDxDragArea(int parentId);
    NodePasteResult pasteNodes(int parentId, const std::vector<NodeSnapshot>& snapshots);
    std::string canDuplicateNode(int nodeId) const;
    NodePasteResult duplicateNode(int nodeId);
    std::string canRemoveNode(int nodeId) const;
    NodeRemoval removeNode(int nodeId);
    std::string canMoveNode(int nodeId, int targetId, NodeMovePlacement placement) const;
    NodeMoveResult moveNode(int nodeId, int targetId, NodeMovePlacement placement);
    // 按树顺序去重，并排除已有选中祖先的节点。非法或不属于树的节点使整批失败。
    std::string nodeRoots(const std::vector<int>& ids, std::vector<int>& roots) const;
    std::string copyNodes(const std::vector<int>& ids, std::vector<NodeSnapshot>& snapshots) const;
    std::string canRemoveNodes(const std::vector<int>& ids) const;
    NodeRemoval removeNodes(const std::vector<int>& ids);
    std::string canDuplicateNodes(const std::vector<int>& ids) const;
    NodePasteResult duplicateNodes(const std::vector<int>& ids);
    std::string canMoveNodes(const std::vector<int>& ids, int target, NodeMovePlacement placement) const;
    NodeMoveResult moveNodes(const std::vector<int>& ids, int target, NodeMovePlacement placement);
    bool canStepNodes(const std::vector<int>& ids, int step) const;
    NodeMoveResult stepNodes(const std::vector<int>& ids, int step);
    std::string copyComponent(int nodeId, int componentId, ComponentSnapshot& snapshot) const;
    ComponentPasteResult inspectPasteComponents(int nodeId, const std::vector<ComponentSnapshot>& entries) const;
    ComponentPasteResult pasteComponents(int nodeId, const std::vector<ComponentSnapshot>& entries);
    ComponentRemoval inspectRemoveComponent(int nodeId, int componentId) const;
    ComponentRemoval removeComponent(int nodeId, int componentId);
    std::shared_ptr<const ordered_json> snapshot() const;
    // 只供后台预览解析的隔离副本：保留当前对象/令牌/版本/身份，不复制撤销历史、
    // 保存基准或回调。不能替换会话中的可编辑文档，也不能用于保存。
    std::shared_ptr<EditDocument> previewSnapshot() const;
    // 当前对象快照的保留内存估算（含 JSON 容器容量、字符串和令牌；不序列化）。
    size_t previewSnapshotBytes() const;
    // 增量预览的脏标记接口：渲染成功后调用 clearDirty()；外部（如可见性切换）可用
    // markDirtyNode / markDirtyAll 声明本次变更的范围。
    void clearDirty() { dirtyNodeIds.clear(); dirtyAll = false; }
    void markDirtyNode(int nodeId) { if (nodeId >= 0) dirtyNodeIds.insert(nodeId); }
    void markDirtyAll() { dirtyAll = true; }
private:
    EditDocument stageNodes() const;
    NodeMoveResult commitNodeBatch(ordered_json next, const std::set<int>& removed = {}, bool reparented = false);
    std::string identity_;
    fs::path untitledPrefabDirectory_;
    mutable fs::path projectContextPath_;
    mutable bool isDxProject_ = false;
    bool untitled_ = false;
    NodePasteResult pasteNodeSnapshotsAt(int parentId, const std::vector<NodeSnapshot>& snapshots, int afterNodeId);
    struct HistoryState {
        ordered_json objects;
        std::vector<uint64_t> tokens;
        std::set<int> pendingComponentPreloads;
        int primaryCanvas = -1;
    };
    static constexpr size_t kHistoryLimit = 100;
    std::deque<HistoryState> undoHistory_, redoHistory_;
    HistoryState historyBefore_;
    size_t historyDepth_ = 0;
    uint64_t historyMergeGroup_ = 0, lastHistoryMergeGroup_ = 0;
    void beginHistoryTransaction(uint64_t mergeGroup);
    void endHistoryTransaction();
    void clearHistory();
    bool restoreHistory(std::deque<HistoryState>& from, std::deque<HistoryState>& to);
    std::vector<uint64_t> objectTokens_;
    // Only instances which have never reached an active node need Creator's __preload.
    std::set<int> pendingComponentPreloads_;
    int primaryCanvas_ = -1;
    void claimPrimaryCanvas(const std::vector<int>& candidates, bool fitNode);
    void refreshObjectTokens(bool reset = false, bool instantiate = false);
    void completeSavedHoverTipAlignments();
    void updateDirty(bool hierarchyActivated = false);
    // 把「被修改对象 id」折算成拥有它的节点 id 记入 dirtyNodeIds；无法定位则置 dirtyAll。
    void markDirtyId(int id);
};

} // namespace inspector
