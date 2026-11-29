#pragma once
// asset_index.h — UUID → 资源索引（对应参考实现的 uuid_index.py 与 core.detect_paths）
//
// 说明：只索引"文本与 SpriteFrame 尺寸"这条状态链实际用到的东西——
// 字体文件路径、图集/贴图的 SpriteFrame 子资源尺寸。像素解码不在此范围内。
// 不读取 library/uuid-to-mtime.json：字体与 SpriteFrame 均由 assets/图集下的
// .meta 扫描得到，mtime 表里的普通路径映射既不能提供字体之外的信息，也不参与
// SpriteFrame 尺寸（后者只来自 subMetas）。
#include "render_cli.h"

#include <memory>
#include <optional>

namespace pr {

// Shared layout rule for an already located tools/CocosCreator/<project> root.
inline fs::path clientMuiForProject(const fs::path& project) {
    return project.parent_path().parent_path().parent_path() / "client" / "mui";
}

struct ProjectPaths {
    std::string projectRoot;
    std::string prefabRoot;
    std::string clientMui;
    std::string atlasRoot;
    std::string assetsRoot;
    std::string textureRoot;
    std::string fontRoot;
    std::string productUiRoot;
    bool isHd = false;
};

// Resolved project paths for a prefab, asset path, project directory or Creator container.
ProjectPaths detectProjectPaths(const std::string& path);
// A selected project/container opens its Prefab directory. Other list roots retain their scope.
std::string resolvePrefabDirectory(const std::string& directory);
// Existing physical roots, with explicit HD resource links resolved and duplicates removed.
std::vector<fs::path> projectAssetRoots(const ProjectPaths& paths);
void visitHdAssetFiles(const ProjectPaths& paths,
                       const std::function<void(const fs::path& root, const fs::path& file)>& visit);

struct DxFileInventory {
    std::map<std::string, std::pair<uintmax_t, fs::file_time_type>> files;
    std::map<std::string, std::string> metaPaths;
    uint64_t signature = 0;
};

// Windows-normalized physical path, shared by the DX inventory and its disk snapshot.
uint64_t dxFileSignature(const std::string& path, uintmax_t size, int64_t mtime);
struct AssetChoiceInfo { std::string uuid, name, path, type, source, searchText; };
struct AtlasAnimationGroup {
    std::string name;
    std::vector<std::string> frames;
    bool duplicateIndices = false;
};
std::string creatorAssetType(const ordered_json& meta, const fs::path& file);

struct SpriteMeta {
    std::string plist;   // 图集 .plist / 贴图 .png 路径
    std::string sprite;  // 帧名
    double width = 0.0;
    double height = 0.0;
    double rawWidth = 0.0;
    double rawHeight = 0.0;
    double trimX = 0.0;
    double trimY = 0.0;
    double offsetX = 0.0;
    double offsetY = 0.0;
    double borderTop = 0.0;
    double borderBottom = 0.0;
    double borderLeft = 0.0;
    double borderRight = 0.0;
    bool rotated = false;
    std::string rawTextureUuid;
};

class AssetIndex {
public:
    // 由 prefab 路径探测项目并建立索引（按 project+atlas 缓存，批量时只建一次）。
    // 返回 shared_ptr：调用方在使用期间持有它，即使期间发生 invalidateAll（界面刷新），
    // 手上这份也仍然有效——不需要「淘汰后不释放」那种会持续占内存的兜底。
    static std::shared_ptr<const AssetIndex> forPrefab(const std::string& prefabPath);

    // 首屏可先读取完整的 AIXC 快照。needsValidation 为 true 时，首帧后再在
    // 后台调用 validateStartupPreview：签名未变会返回同一份快照，变化则得到重建后的索引。
    static std::shared_ptr<const AssetIndex> forStartupPreview(const std::string& prefabPath,
                                                               bool& needsValidation);
    // 在首轮素材同步之后检查。即使其他调用在同步前已校验过，也会重新核对这份签名。
    static std::shared_ptr<const AssetIndex> validateStartupPreview(const std::string& prefabPath,
                                                                   bool onlyIfRequested = false,
                                                                   const DxFileInventory* inventory = nullptr);

    // 让一次预览内的布局、动态控件等嵌套调用共用快照。仅作用于当前线程、同一项目和代次。
    class PreviewScope {
    public:
        explicit PreviewScope(const std::shared_ptr<const AssetIndex>& snapshot);
        ~PreviewScope();
        PreviewScope(const PreviewScope&) = delete;
        PreviewScope& operator=(const PreviewScope&) = delete;
    private:
        std::shared_ptr<const AssetIndex> previous_;
    };

    // 只查询本进程已请求路径的就绪结果：不探测目录、不启动构建、不等待在途任务。
    // GUI 可轮询；首次加载由调用方管理的后台线程调用 forPrefab。
    static std::shared_ptr<const AssetIndex> peekReadyForPrefab(const std::string& prefabPath);
    static std::shared_ptr<const AssetIndex> peekReadyForProject(const ProjectPaths& paths);
    static uint64_t cacheGeneration();
    // Worker only. Readers keep using the previous immutable snapshot during preparation.
    struct DxUpdate { std::shared_ptr<const AssetIndex> base, next; };
    static DxUpdate prepareDx(const ProjectPaths& paths, const std::set<std::string>& changed,
                              uint64_t signature, size_t& parsed, bool remounted,
                              const DxUpdate& staged, const std::set<std::string>& unpublished,
                              const DxFileInventory* inventory = nullptr);
    static bool publishDx(const DxUpdate& update);
    static void persistDx(const std::shared_ptr<const AssetIndex>& snapshot);
    const std::vector<AssetChoiceInfo>& dxChoices() const { return *dxChoices_; }
    const std::map<std::string, bool>& dxFonts() const { return dxFonts_; }

    // 丢弃进程内已建的资源索引：下次 forPrefab 会重新探测并（按源文件签名）读回磁盘缓存
    // 或完整重扫，使重新导出的图集不必重启进程就能生效。仍在使用的调用方由各自的
    // shared_ptr 保活，不受影响。
    static void invalidateAll();

    const ProjectPaths& paths() const { return paths_; }

    // uuid → 资源文件路径（SpriteFrame 子资源返回空，与参考实现的可解析行为一致）
    std::string resolvePath(const std::string& uuid) const;
    // uuid → 图集 .plist 路径
    std::string resolveAtlasPath(const std::string& uuid) const;
    // uuid → SpriteFrame 子资源元数据
    const SpriteMeta* resolveSpriteFrame(const std::string& uuid) const;
    // 图集 uuid + 帧名 → SpriteFrame 子资源（对应 uuid_index.resolve_atlas_frame）
    const SpriteMeta* resolveAtlasFrame(const std::string& atlasUuid, const std::string& name) const;
    std::vector<AtlasAnimationGroup> atlasAnimationGroups(const std::string& atlasUuid) const;
    // uuid → 贴图 .png 路径（对应 uuid_index.resolve_texture_path）
    std::string resolveTexturePath(const std::string& uuid) const;

    // 索引收录的字体文件路径（ttf/otf/ttc/otc，去重、小写）。供启动时后台预热字体显示名用。
    std::vector<std::string> fontFiles() const;

private:
    static std::shared_ptr<const AssetIndex> forPrefabWithInventory(const std::string& prefabPath,
                                                                    const DxFileInventory* inventory);
    struct Entry {
        bool isSprite = false;
        std::string path;
        SpriteMeta sprite;
    };

    using Entries = std::map<std::string, Entry>;
    struct DxSource {
        std::string path, key;
        int priority = 0;
        Entries entries;
        std::vector<AssetChoiceInfo> choices;
    };
    using SourcePtr = std::shared_ptr<const DxSource>;
    struct DxSourceStamp {
        uint64_t size = 0, mtime = 0;
        bool siblingPresent = false;
        bool operator==(const DxSourceStamp& other) const {
            return size == other.size && mtime == other.mtime && siblingPresent == other.siblingPresent;
        }
    };
    std::map<std::string, SourcePtr> dxSources_;
    std::map<std::string, DxSourceStamp> dxSourceStamps_;
    std::map<std::string, std::vector<const DxSource*>> dxOwners_;
    std::shared_ptr<const std::vector<AssetChoiceInfo>> dxChoices_;
    std::map<std::string, bool> dxFonts_;
    void updateDxChoices(const std::set<std::string>* affected = nullptr);
    std::map<std::string, std::string> dxMounts_;
    void findDxMounts();
    void prepareDxSourceChoices(DxSource& source) const;
    void replaceDxSource(const std::string& key, SourcePtr source);
    SourcePtr readDxSource(const fs::path& meta, bool strict, const DxSourceStamp* stamp = nullptr);
    static DxSourceStamp dxSourceStamp(const std::string& key, const DxFileInventory& inventory);
    bool dxSnapshotMatches(const DxFileInventory& inventory) const;
    bool dxStampsComplete_ = false;
    void rebuildDxSources(const DxFileInventory& inventory, bool reuse);
    const Entry* lookup(const std::string& uuid) const;
    void build(const ProjectPaths& paths, const DxFileInventory* inventory = nullptr);
    // 磁盘缓存（AIXC）：把 entries_ 落盘/读回。签名由索引消费的源文件集合决定，
    // DX v3 记录每份元数据的版本，签名变化时只解析变化的来源。
    // 旧版 DX 缓存可供首屏预览，验证通过后补写版本记录。
    // 落点为 userDataDir()（%LOCALAPPDATA%\PrefabPreview），取得空串时不落盘。
    bool loadCache(const std::string& cachePath, const uint64_t* expectedSignature, bool allowStaleDx = false);
    void saveCache(const std::string& cachePath, uint64_t signature,
                   const DxFileInventory* verifiedDx = nullptr) const;
    void scanDir(const std::string& root, const std::string& suffix,
                 std::vector<std::string>& out) const;
    void parsePlistMeta(const std::string& metaPath, const ordered_json& meta,
                        std::optional<bool> pngPresent = {});
    void parseTextureMeta(const std::string& metaPath, const ordered_json& meta,
                          std::optional<bool> pngPresent = {});
    void cacheSpriteSubMetas(const ordered_json& subMetas, const std::string& resourcePath);

    ProjectPaths paths_;
    uint64_t generation_ = 0;
    uint64_t sourceSignature_ = 0;
    std::map<std::string, Entry> entries_;
};

} // namespace pr
