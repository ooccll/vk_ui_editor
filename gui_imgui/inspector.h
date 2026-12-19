#pragma once
#include "prefab_edit.h"
#include "dx_button_polygon.h"
#include "node_drag.h"
#include "inspector_labels.h"
#include "imgui.h"
#include "raster_image.h"
#include "asset_index.h"
#include "font_preview.h"
#include "pss_picker.h"
#include <functional>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>

namespace pr { class AssetIndex; struct DxTextCatalog; }

namespace inspector {

// SFX 预览面板的外部状态（由 main 注入，避免 inspector 依赖 AppState）。
// 仅当 selectedIsSfx 为真时面板出现播放/时间控件。
struct SfxPanelState {
    std::string clientRoot;
    uint64_t workspace = 0;
    std::shared_ptr<pr::SfxPreview> service;
    std::function<void()> pickerOpened, pickerApplied;
    int nodeId = -1;                 // 当前选中节点
    bool selectedIsSfx = false;      // 选中节点是否带启用态 cc.SFX
    bool* playing = nullptr;         // 是否正在播放（点击播放置真；拖滑块置假）
    bool* requested = nullptr;
    bool* retry = nullptr;
    bool prepared = false;
    bool failed = false;
    std::function<void()> retryPreparation;
    std::string status;
    float* time = nullptr;           // 该节点当前时间（秒），可直接改写
    bool* invalidated = nullptr;     // 置真请求下一帧重绘预览
    float duration = 1.0f;           // 该特效时长（滑块上限）
    bool rootReady = false;          // 数据根是否已推导到
    const std::vector<std::string>* warnings = nullptr;   // 该特效的提示
};

// AnimationClip 列表播放状态，由主窗口注入，避免 Inspector 依赖渲染管线。
struct AnimationClipRow {
    std::string ref;
    std::string name;
    std::string error;
    bool available = false;
};

struct AnimationPanelState {
    int nodeId = -1;
    bool selectedIsAnimation = false;
    const std::vector<AnimationClipRow>* clips = nullptr;
    std::string activeRef;
    bool playing = false;
    std::function<void(const std::string&)> playClip;
    std::function<void(const std::string&)> stopClip;
};

using AssetChoice = pr::AssetChoiceInfo;
// 左侧图集浏览器目录树：id 为规范化的资源相对路径（反斜杠），同时用作展开状态与筛选键。
struct AtlasTreeNode {
    std::string id;      // 目录不含尾分隔符；叶子为完整来源相对路径
    std::string label;   // 目录名或图集文件名
    bool directory = false;
    int frames = 0;      // 目录为递归帧数，叶子为该图集的 SpriteFrame 数
    std::map<std::string, AtlasTreeNode> children;  // 按名称排序
};
struct AssetCatalog {
    std::mutex mutex;
    std::condition_variable loaded;
    std::atomic<bool> ready{false};
    std::atomic<bool> canceled{false};
    std::shared_ptr<const pr::AssetIndex> dxIndex;
    const std::vector<AssetChoice>& items() const { return dxIndex ? dxIndex->dxChoices() : choices; }
    std::vector<AssetChoice> choices;
    std::map<std::string, bool> bitmapFontByUuid;
    std::map<std::string, std::string> fontFamilies;
    std::string error;
};

class DxFontSchemeFilter {
public:
    explicit DxFontSchemeFilter(std::string_view query);
    int score(int id, std::string_view name) const;

private:
    std::u32string query_;
    std::vector<std::u32string> words_;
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
        bool fontPreview = false;
        FontPreviewMetadata font;
    };
    ~Inspector();
    void setLanguage(InspectorLanguage language) { language_ = language; }
    // 由 main 在 draw 之前注入当前 SFX 预览状态
    void setSfxState(const SfxPanelState& s) { sfx_ = s; }
    // 由 main 在 draw 之前注入当前 AnimationClip 预览状态
    void setAnimationState(const AnimationPanelState& s) { animation_ = s; }
    // 资源元数据（如 SpriteFrame 九宫格）写回成功后通知宿主刷新渲染索引。
    std::function<void()> assetApplied;
    // 主窗口校验工作区、文档、对象身份与拖动批次。
    std::function<bool(const NodeDragPayload&)> nodeDragValid;
    std::function<std::string(EditDocument&, int, const std::string&, const ordered_json&)> retargetDxWidget;
    std::function<ordered_json(int)> effectiveContentSize;
    std::function<int(int)> dxTogglePreviewOption;
    std::function<void(int, int)> setDxTogglePreviewOption;
    std::function<void(int)> openDxStringPicker;
    std::function<void(int, const std::string&, int)> openDxFontSchemePicker;
    std::function<void(int, const std::string&, const std::string&)> openDxNamedColorPicker;
    std::function<bool()> dxSchemeInputImeBlocked;
    // 仅请求宿主定位，不改变 Inspector 当前节点或引用值。
    std::function<void(EditDocument&, int, uint64_t)> revealNodeReference;
    void restoreNodeReferenceFocus() { restoreReferenceFocus_ = !referenceFocusKey_.empty(); }
    std::function<std::shared_ptr<void>(int,ImVec2&,std::string&)> captureButtonImage;
    std::function<std::string(const std::string&)> pickButtonMask;
    PssPicker& pssPicker() { return pssPicker_; }
    void draw(EditDocument& document, int nodeId, const std::string& prefabPath, float scale,
              ComponentClipboard& clipboard, const std::shared_ptr<const pr::AssetIndex>& displayIndex = {},
              const std::vector<int>& selection = {});
    // Temporary values use the same input/wheel controls without an EditDocument write.
    void drawReferenceProperties(const std::string& identity, const ordered_json& values, float scale,
        const std::function<std::string(const std::string&, double)>& apply);
    // Call before ImGui::NewFrame(), which processes default window scrolling.
    void prepareWheel(bool enabled);
    bool commitAll(EditDocument& document);
    std::string validateDxFontScheme(EditDocument& document, int component, const std::string& path, int schemeId);
    bool applyDxFontScheme(EditDocument& document, int component, const std::string& path, int schemeId);
    bool applyDxNamedColor(EditDocument& document, int component, const std::string& path, const std::string& name);
    void invalidateDxFontSchemeChoices() { nextSchemeCheck_ = 0; schemeChoices_.clear(); }
    void externalReloaded();
    bool flush(EditDocument& document);
    void reset();
    void refreshDxAssets(const std::set<std::string>& files, const std::shared_ptr<const pr::AssetIndex>& previous,
                         const std::shared_ptr<const pr::AssetIndex>& next);
    void invalidateTextures(const std::set<std::string>& paths, const std::shared_ptr<const pr::AssetIndex>& index);
    void invalidateAssets(bool resumePicker = false);
    PreviewInfo previewInfo() const;
    bool takePreviewImage(uint64_t& serial, pr::Image& image);
    void setPreviewTexture(ImTextureID texture);
    struct ThumbnailImage { std::string uuid; uint64_t generation; pr::Image image; };
    std::vector<ThumbnailImage> takeThumbnailImages();
    std::vector<std::string> thumbnailKeys() const;
    uint64_t thumbnailGeneration() const;
    void setThumbnailTexture(const std::string& uuid, uint64_t generation, ImTextureID texture);
    ordered_json pickerState() const;
    std::string referenceLog() const;
    // 消费「历史搜索词有变化」标记，宿主据此落盘 gui_state.json。
    bool takePickerSearchHistoryDirty();
    bool hasDrafts() const;
    ordered_json searchAssets(const std::string& prefabPath, const ordered_json& query);
    ordered_json editNineSlice(const std::string& prefabPath, const ordered_json& parameters);
    bool conflictAt(const ImVec2& position) const;
    void forgetRemovedObjects(const std::set<int>& objects);
    ordered_json componentClipboardState() const;
    std::string error;
    std::map<std::string, ImVec4> controlRects;
    std::map<std::string, std::string> propertyLabels;
private:
    std::weak_ptr<const pr::AssetIndex> displayIndex_;
    struct CommonField {
        std::string section, label, path;
        std::vector<int> owners;
        ordered_json value, choices;
        bool mixed = false, richSize = false;
    };
    struct MultiEdit {
        EditDocument* document = nullptr;
        uint64_t revision = 0;
        std::vector<int> nodes;
        std::vector<CommonField> fields;
        int current = 0;
        std::string input;
        bool touched = false;
        char filter[160] = {};
    } multi_;
    void drawMulti(EditDocument& document, const std::vector<int>& selection);
    struct ReferenceClick {
        ImGuiID item = 0;
        EditDocument* document = nullptr;
        int node = -1;
        uint64_t token = 0;
        double pressedAt = -1;
    } referenceClick_;
    std::string referenceFocusKey_;
    bool restoreReferenceFocus_ = false;
    struct ReferenceDropChoice {
        NodeDragPayload source;
        int owner = -1, pending = -1;
        uint64_t ownerToken = 0;
        std::string path;
        Property property;
        std::vector<std::pair<int, uint64_t>> candidates;
        bool requested = false;
        bool luaArrayMember = false;
    } referenceDropChoice_;
    InspectorLanguage language_ = InspectorLanguage::English;
    PssPicker pssPicker_;
    EditDocument* pssDocument_ = nullptr;
    int pssComponent_ = -1, pssNode_ = -1;
    uint64_t pssToken_ = 0;
    std::string pssRoot_;
    struct Draft {
        std::function<std::string(double)> applyTemporary;
        std::string buffer;
        ordered_json original;
        ordered_json storedOriginal;
        std::optional<ordered_json> dxStringTable;
        bool conflicted = false;
        bool externalConflict = false;
        int id = -1;
        std::string path;
        bool touched = false;
        bool integer = false;
        std::string widgetOffset;
        bool originalAbsolute = true;
        double clampMinimum = -std::numeric_limits<double>::infinity();
        std::string error;
    };
    struct Action {
        int id;
        std::string path;
        ordered_json value;
        bool resize = false;
        int removeIndex = -1;
        std::string elementType;
        bool textFontPreset = false;
        bool luaArrayMember = false;
        bool dxFontScheme = false;
    };
    std::string validateStateFont(EditDocument&, const Action&);
    std::string syncSpriteSize(EditDocument&, const Action&);
    struct Picker {
        bool requested = false;
        bool open = false;
        ImVec2 spriteDialogWorkSize{};
        bool luaArrayMember = false;
        int id = -1;
        std::string path;
        Property property;
        ordered_json value;
        ordered_json pending;
        std::string currentLabel;
        std::string pendingLabel;
        // 「打开切图所在目录」实际使用的规范化（反斜杠）路径，同时供自动化测试断言。
        std::string revealCurrent, revealPending;
        bool genericAsset = false;
        bool grid = true;
        // 图集筛选：空表示「全部」，目录路径表示递归筛选该目录，图集文件路径表示精确筛选。
        std::string atlasFilter;
        bool atlasReady = false;
        // 图集树展开状态：节点 ID（规范化相对路径）→ 是否展开；打开时只展开当前图集的父目录。
        std::map<std::string, bool> treeOpen;
        // 搜索结果选中后，让左侧图集树滚动到对应图集。
        bool atlasScrollSelection = false;
        bool scrollSelection = true;
        bool scrollTop = false;
        float thumbnailSize = 96;
        // 左列图集树当前滚动位置，供自动化测试断言打开时已定位到当前图集。
        float atlasTreeScrollY = 0;
        int previewMode = 0;
        bool previewAuto = true; // 切换图片恢复自动；手动选择倍率后保留至下次切换。
        bool nineSliceEditing = false;
        bool nineSliceLoaded = false;
        bool nineSliceDirty = false;
        bool nineSliceAvailable = false;
        int nineSliceLeft = 0, nineSliceRight = 0, nineSliceTop = 0, nineSliceBottom = 0;
        int nineSliceAppliedLeft = 0, nineSliceAppliedRight = 0;
        int nineSliceAppliedTop = 0, nineSliceAppliedBottom = 0;
        int nineSliceDrag = 0; // 1/2/3/4 = left/right/top/bottom
        char nineSliceBuffers[4][64] = {};
        bool nineSliceInputConsumed = false;
        std::string nineSliceMetaPath;
        std::string nineSliceMetaBytes;
        std::string nineSliceSpriteKey;
        std::string nineSliceError;
        int fontFilter = 0, samplePreset = -1;
        bool sampleEdited = false, lightBackground = false;
        float sampleSize = 32;
        int sampleWidth = 512, sampleHeight = 220;
        float sampleScale = 1;
        uint64_t sampleSerial = 0;
        std::string originalSample;
        char sample[1024] = "";
        char currentText[1024] = "";
        char pendingText[1024] = "";
        std::string logText = std::string(1, '\0');
        char search[256] = "";
    } picker_;
    std::map<std::string, Draft> drafts_;
    Draft* liveTextDraft_ = nullptr;
    uint64_t liveTextSession_ = 0;
    ImGuiID liveTextInput_ = 0;
    int liveTextFrame_ = -1;
    void finishTextEdit();
    std::map<std::string, Draft> referenceDrafts_;
    std::string referenceIdentity_;
    std::vector<Action> actions_;
    std::shared_ptr<AssetCatalog> catalog_;
    std::thread catalogWorker_;
    std::thread fontNameWorker_;
    std::weak_ptr<AssetCatalog> fontNameCatalog_;
    struct ThumbnailInfo {
        bool loading = true;
        std::string error;
        int width = 0, height = 0;
        ImTextureID texture = 0;
    };
    struct Thumbnail : ThumbnailInfo { pr::Image image; uint64_t touched = 0; };
    std::thread imageWorker_;
    std::condition_variable imageWake_;
    uint64_t imageEpoch_ = 0;
    bool discardThumbnail_ = false;
    bool imageStopped_ = false;
    bool previewRequested_ = false;
    bool previewIsFont_ = false;
    FontPreviewSettings previewFontSettings_;
    std::string previewUuid_, thumbnailInFlight_;
    std::deque<std::string> thumbnailQueue_;
    std::map<std::string, Thumbnail> thumbnails_;
    uint64_t thumbnailGeneration_ = 1, thumbnailClock_ = 0;
    mutable std::mutex previewMutex_;
    PreviewInfo previewInfo_;
    pr::Image previewImage_;
    ImTextureID previewTexture_ = 0;
    std::string catalogProject_;
    std::string prefabPath_;
    std::string groupProject_;
    bool isDx_ = false;
    fs::path dxResources_, schemeFile_;
    fs::file_time_type schemeRevision_{};
    ordered_json schemeChoices_;
    std::string schemeError_;
    double nextSchemeCheck_ = 0;
    std::shared_ptr<const pr::DxTextCatalog> labelSchemeCatalog_;
    ordered_json labelFontChoices_;
    std::set<int> validLabelSchemes_;
    std::string labelSchemeError_;
    struct FontSchemeQuery {
        ImGuiID input = 0;
        int component = -1;
        std::string text;
        int highlighted = 0;
        bool refocus = false;
    } fontSchemeQuery_;
    void refreshDxLabelSchemes();
    bool dxLabelFontLocked(int labelId);
    bool dxLabelManualFontLocked(int id, const std::string& path);
    bool guardDxSchemeInputIme(ImGuiID inputId) const;
    void drawDxLabelScheme(int id, int depth, Property field);
    void drawDxFontSchemeInput(int id, const std::string& path, const Property& field, const ordered_json& value);
    void drawDxNamedColorInput(int id, const std::string& path, const ordered_json& value);
    void queueDxFontScheme(int id, const std::string& path, int schemeId);
    bool dxButtonGroup(int id, const Property& property);
    void drawDxHoverAnimation(int id, int depth, const std::vector<Property>& fields);
    void drawDxTogglePreview(int id);
    std::weak_ptr<const pr::AssetIndex> hoverAnimationIndex_;
    std::string hoverAnimationAtlas_;
    std::vector<pr::AtlasAnimationGroup> hoverAnimationGroups_;
    std::vector<std::string> stringPickerTables_;
    std::string pendingStringTable_, stringPickerError_;
    char stringPickerSearch_[160]{};
    struct PolygonEditor {
        EditDocument* document = nullptr;
        uint64_t token = 0;
        int id = -1, drag = -1;
        bool requested = false, edited = false;
        polygon::Outline points;
        std::string original, error, imageError;
        std::shared_ptr<void> image;
        ImVec2 size{};
        char maskPath[4096]{};
    } polygon_;
    void drawPolygonField(int id, const Property& property);
    void polygonEditor();
    void drawDxLocalizationBinding(int id);
    void drawDxStringBinding(int id);
    void drawDxStringPreview(const std::string& control, const std::string& table, const std::string& key);
    void drawDxTargetLabel(int id, int depth, const Property& property, bool toggle);
    ordered_json groups_;
    int drawnNode_ = -1;
    float scale_ = 1;
    ImGuiID wheelInput_ = 0, wheelWindow_ = 0;
    ImVec4 wheelRect_{};
    int wheelFrame_ = -1;
    double wheelRemainder_ = 0;
    bool wheelFast_ = false;
    bool wheelInPicker_ = false;
    bool wheelSlider_ = false, referenceOpacityFocused_ = false;
    EditDocument* document_ = nullptr;
    uint64_t richTextWidthRequest_ = 0;
    SfxPanelState sfx_;
    AnimationPanelState animation_;
    std::string copyTipText_;
    double copyTipUntil_ = 0;
    // 触发复制的按钮屏幕矩形(minx,miny,maxx,maxy)，提示固定锚在它旁边，不跟随鼠标
    ImVec4 copyTipAnchor_{};
    char componentSearch_[256] = {};
    int componentMenuNode_ = -1, newComponent_ = -1;
    std::string componentMenuPrefab_;
    ComponentClipboard* componentClipboard_ = nullptr;
    EditDocument* pasteDocument_ = nullptr;
    int pasteNode_ = -1;
    uint64_t pasteNodeToken_ = 0;
    std::set<uint64_t> pasteSelection_;
    std::set<uint64_t> pastePreviewSelection_;
    uint64_t pastePreviewRevision_ = UINT64_MAX, pasteClipboardRevision_ = UINT64_MAX;
    std::map<uint64_t, ComponentPasteItem> pastePreview_;
    bool pickerInvalidated_ = false;
    bool pickerSearchHistoryDirty_ = false;
    std::string componentMessage_;
    EditDocument* removalDocument_ = nullptr;
    int removalNode_ = -1, removalComponent_ = -1;
    uint64_t removalToken_ = 0;
    bool removalRequested_ = false;
    void drawAddComponent(int nodeId);
    void drawPasteComponents(int nodeId);
    void drawRemoveComponent(int nodeId);
    void drawProperties(int id, int depth = 0);
    void drawLabelExtWritingProperties(int id, int depth);
    void drawDxLabelOverflowOptions(int id, int depth);
    void drawDxRichTextSizeMode(int id, const std::string& widthPath, double width);
    bool labelUsesBitmapFont(const ordered_json& label, const std::vector<Property>& fields);
    void drawSkew(int id, int depth);
    void drawWidget(int id);
    void drawWidgetTargetType(int id, const char* key);
    void drawWidgetSizeFollow(int id);
    void drawSfx(int id);
    void drawAnimation(int id);
    void drawWidgetOffset(int id, const std::string& name, float width);
    void drawValue(int id, const std::string& path, const Property& property,
                   const ordered_json& value, int depth = 0, int removeIndex = -1,
                   const std::string& arrayPath = "", const std::string& controlKey = "");
    void drawTextColorPresets(int id, const std::string& path, const ordered_json& value);
    void drawLuaBindingHeaders(int id, const std::string& path, size_t count,
                               const char* nameCaption, const char* valueCaption, bool group = false);
    void drawArrayFooter(int id, const std::string& path, const Property& property, size_t count, int depth = 0);
    void drawLuaBindingRow(int id, const std::string& path, const Property& property,
                          int bindingId, int index, const std::string& arrayPath);
    void drawSpriteFrameReference(int id, const std::string& path, const Property& property,
                                  const ordered_json& value);
    void drawScalar(int id, const std::string& path, const Property& property,
                    const ordered_json& value, const char* label = "##value", const std::string& controlKey = "");
    void drawScalarInput(Draft& draft, const Property& property, const char* label, bool showError, bool liveText = false);
    bool commitDraft(Draft& draft);
    std::string setDxLocalizationId(int id, const std::string& previousTable, const std::string& key);
    void adjustWithWheel(Draft& draft, const Property& property);
    double numericWheelTicks(bool inPicker = false, bool slider = false);
    void queue(int id, const std::string& path, const ordered_json& value, bool luaArrayMember = false);
    void referencePicker();
    void openReferencePicker(int id, const std::string& path, const Property& property,
                             const ordered_json& value, const std::string& display, bool luaArrayMember = false);
    void drawNodeReference(int id, const std::string& path, const Property& property,
                           const ordered_json& value, const std::string& display, bool validReference = true,
                           float availableWidth = 0, bool luaArrayMember = false);
    std::vector<int> nodeReferenceCandidates(int id, const Property& property, int node, std::string& reason) const;
    void drawReferenceDropChoice();
    void spritePicker();
    void drawAtlasTree(const AtlasTreeNode& node);
    void syncAtlasTreeSelection(const std::string& source);
    void fontPicker();
    void pickerLabels();
    bool pickerSearch(const char* hint);
    // 画搜索输入框并返回本帧它是否拥有键盘输入（含 ImGui 因回车清掉焦点的这一帧）。
    bool pickerSearchInput(const char* hint, float width);
    void resetPickerSearch();
    void recordPickerSearchTerm();
    void pickerSearchHistoryButton();
    void pickerDetails();
    void pickerFooter(bool confirm, bool cancel);
    void legacyReferencePicker();
    void ensureCatalog();
    void ensureFontNames();
    void startPreview(const ordered_json& value, const std::string& label);
    void clearPreview();
    void ensureImageWorker();
    void requestThumbnails(const std::vector<std::string>& uuids);
    ThumbnailInfo thumbnailInfo(const std::string& uuid) const;
    void selectPending(const ordered_json& value, const std::string& label);
    void closePicker(bool commit);
    void resetNineSliceEditor();
    void loadNineSliceEditor(const std::string& uuid);
    bool applyNineSliceEditor();
    void drawNineSliceEditor(const PreviewInfo& preview, ImVec2 imageMin, ImVec2 imageMax,
                             ImVec2 clipMin, ImVec2 clipMax);
    void drawNineSliceInputs(const PreviewInfo& preview);
    void updateNineSliceDirty();
    void setReferenceLog(const std::string& text);
    std::string referenceName(const ordered_json& value) const;
    void record(const std::string& key);
    void copyButton(const char* id, const char* tooltip, const char* text);
    void drawCopyTip();
    void itemTooltip(const std::string& text, float scale);
};

// 引用弹窗的历史搜索词：跨 Inspector 共享，由宿主写入 gui_state.json。
ordered_json searchHistoryJson();
void loadSearchHistory(const ordered_json& data);

} // namespace inspector
