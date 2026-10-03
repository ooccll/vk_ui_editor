#pragma once
#include "prefab_cli.h"
#include <memory>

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
std::vector<Property> properties(const ordered_json& object);
std::string storageKey(const ordered_json& object, const Property& property);
ordered_json propertyValue(const ordered_json& object, const Property& property);
Property propertyFor(const ordered_json& object, const std::string& key);
bool isInternalField(const std::string& key);
bool isValueObjectType(const std::string& type);
bool isAssetType(const std::string& type);
bool isAssignable(const std::string& actual, const std::string& expected);

struct ComponentChoice { std::string type, name, category; ordered_json defaults; };
const std::vector<ComponentChoice>& componentCatalog();

struct ComponentSnapshot {
    uint64_t entryId = 0;
    std::string sourcePath, sourceNodePath, type;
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
    std::set<int> activeChanges;
    std::set<int> removedObjects;

    std::string load(const fs::path& path);
    std::string save();
    void discard();
    bool dirty() const { return modified; }
    bool validObject(int id) const;
    ordered_json value(int id, const std::string& pointer) const;
    std::string set(int id, const std::string& pointer, const ordered_json& value);
    std::string setProperty(int id, const Property& property, const ordered_json& value);
    std::string setWidgetOffset(int id, const std::string& name, const std::string& text);
    std::string resizeArray(int id, const std::string& pointer, int removeIndex,
                            const std::string& elementType);
    std::string canAddComponent(int nodeId, const std::string& type) const;
    std::string addComponent(int nodeId, const std::string& type, int* addedId = nullptr);
    uint64_t objectToken(int id) const;
    std::string copyComponent(int nodeId, int componentId, ComponentSnapshot& snapshot) const;
    ComponentPasteResult inspectPasteComponents(int nodeId, const std::vector<ComponentSnapshot>& entries) const;
    ComponentPasteResult pasteComponents(int nodeId, const std::vector<ComponentSnapshot>& entries);
    ComponentRemoval inspectRemoveComponent(int nodeId, int componentId) const;
    ComponentRemoval removeComponent(int nodeId, int componentId);
    std::shared_ptr<const ordered_json> snapshot() const;
private:
    std::vector<uint64_t> objectTokens_;
    void refreshObjectTokens(bool reset = false);
    void updateDirty();
};

} // namespace inspector
