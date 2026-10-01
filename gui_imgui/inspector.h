#pragma once
#include "prefab_edit.h"
#include "imgui.h"
#include <atomic>
#include <mutex>
#include <thread>

namespace inspector {

struct AssetChoice { std::string uuid, name, path, type; };
struct AssetCatalog {
    std::mutex mutex;
    std::atomic<bool> ready{false};
    std::atomic<bool> canceled{false};
    std::vector<AssetChoice> choices;
    std::string error;
};

class Inspector {
public:
    ~Inspector();
    void draw(EditDocument& document, int nodeId, const std::string& prefabPath, float scale);
    bool commitAll(EditDocument& document);
    bool flush(EditDocument& document);
    void reset();
    void invalidateAssets();
    bool hasDrafts() const;
    std::string error;
    std::map<std::string, ImVec4> controlRects;
private:
    struct Draft {
        std::string buffer;
        ordered_json original;
        int id = -1;
        std::string path;
        bool touched = false;
        bool integer = false;
        std::string error;
    };
    struct Action {
        int id;
        std::string path;
        ordered_json value;
        bool resize = false;
        int removeIndex = -1;
        std::string elementType;
    };
    struct Picker {
        bool requested = false;
        int id = -1;
        std::string path;
        Property property;
        ordered_json value;
        bool genericAsset = false;
        char search[256] = "";
    } picker_;
    std::map<std::string, Draft> drafts_;
    std::vector<Action> actions_;
    std::shared_ptr<AssetCatalog> catalog_;
    std::thread catalogWorker_;
    std::string catalogProject_;
    std::string prefabPath_;
    std::string groupProject_;
    ordered_json groups_;
    int drawnNode_ = -1;
    float scale_ = 1;
    EditDocument* document_ = nullptr;
    void drawProperties(int id, int depth = 0);
    void drawValue(int id, const std::string& path, const Property& property,
                   const ordered_json& value, int depth = 0, int removeIndex = -1,
                   const std::string& arrayPath = "");
    void drawScalar(int id, const std::string& path, const Property& property,
                    const ordered_json& value, const char* label = "##value");
    bool commitDraft(Draft& draft);
    void queue(int id, const std::string& path, const ordered_json& value);
    void referencePicker();
    void ensureCatalog();
    std::string referenceName(const ordered_json& value) const;
    void record(const std::string& key);
};

} // namespace inspector
