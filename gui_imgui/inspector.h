#pragma once
#include "prefab_edit.h"
#include "imgui.h"
#include "raster_image.h"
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
    struct PreviewInfo {
        uint64_t serial = 0;
        bool active = false;
        bool loading = false;
        std::string label;
        std::string error;
        int width = 0;
        int height = 0;
    };
    ~Inspector();
    void draw(EditDocument& document, int nodeId, const std::string& prefabPath, float scale);
    bool commitAll(EditDocument& document);
    bool flush(EditDocument& document);
    void reset();
    void invalidateAssets();
    PreviewInfo previewInfo() const;
    bool takePreviewImage(uint64_t& serial, pr::Image& image);
    void setPreviewTexture(ImTextureID texture);
    std::string referenceLog() const;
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
        bool open = false;
        int id = -1;
        std::string path;
        Property property;
        ordered_json value;
        ordered_json pending;
        std::string currentLabel;
        std::string pendingLabel;
        bool genericAsset = false;
        char currentText[1024] = "";
        std::string logText = std::string(1, '\0');
        char search[256] = "";
    } picker_;
    std::map<std::string, Draft> drafts_;
    std::vector<Action> actions_;
    std::shared_ptr<AssetCatalog> catalog_;
    std::thread catalogWorker_;
    std::thread previewWorker_;
    std::atomic<bool> previewCanceled_{false};
    mutable std::mutex previewMutex_;
    PreviewInfo previewInfo_;
    pr::Image previewImage_;
    ImTextureID previewTexture_ = 0;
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
    void startPreview(const ordered_json& value, const std::string& label);
    void clearPreview();
    void selectPending(const ordered_json& value, const std::string& label);
    void closePicker(bool commit);
    void setReferenceLog(const std::string& text);
    std::string referenceName(const ordered_json& value) const;
    void record(const std::string& key);
};

} // namespace inspector
