#pragma once
// 解析产品 UI 的预制登记表，把 PrefabID 名映射到制作工程中的 .prefab 路径。
// （对应参考实现的 prefab_id_resolver.py；供动态控件注入使用）
#include "prefab_cli.h"

#include <optional>
#include <utility>

namespace pr {

inline constexpr char kDxPrefabTablePath[] = "Scheme/Case/UIPrefabTab.tab";

// szPrefabName 值对：{szFilePath, szPrefabName}
struct PrefabIdInfo {
    std::string filePath;
    std::string prefabName;
};

class PrefabIdResolver {
public:
    explicit PrefabIdResolver(const fs::path& uiRoot, bool dx = false);

    const std::map<std::string, int>& nameToId() const { return vkNames_ ? *vkNames_ : dxNames_; }
    const std::map<int, PrefabIdInfo>& idToInfo() const { return vkInfo_ ? *vkInfo_ : dxInfo_; }

    // 给定 PREFAB_ID 名，返回 .prefab 绝对路径；失败返回 nullopt（不静默降级）
    std::optional<fs::path> resolvePrefabName(const std::string& name, const fs::path& prefabRoot) const;

private:
    std::map<std::string, int> dxNames_;
    std::map<int, PrefabIdInfo> dxInfo_;
    const std::map<std::string, int>* vkNames_ = nullptr;
    const std::map<int, PrefabIdInfo>* vkInfo_ = nullptr;
};

} // namespace pr
