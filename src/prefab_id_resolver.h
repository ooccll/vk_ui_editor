#pragma once
// prefab_id_resolver.h — 解析 PREFAB_ID.lua / UIPrefabTab.lua，把 PrefabID 名映射到 .prefab 路径
// （对应参考实现的 prefab_id_resolver.py；供动态控件注入使用）
#include "prefab_cli.h"

#include <optional>
#include <utility>

namespace pr {

// szPrefabName 值对：{szFilePath, szPrefabName}
struct PrefabIdInfo {
    std::string filePath;
    std::string prefabName;
};

class PrefabIdResolver {
public:
    // 幂等：与 Python 模块级 _loaded 一致，重复调用只在首次生效
    void load(const fs::path& clientMuiRoot);
    bool loaded() const { return loaded_; }

    const std::map<std::string, int>& nameToId() const { return nameToId_; }
    const std::map<int, PrefabIdInfo>& idToInfo() const { return idToInfo_; }

    // 给定 PREFAB_ID 名，返回 .prefab 绝对路径；失败返回 nullopt（不静默降级）
    std::optional<fs::path> resolvePrefabName(const std::string& name, const fs::path& prefabRoot) const;

private:
    bool loaded_ = false;
    std::map<std::string, int> nameToId_;
    std::map<int, PrefabIdInfo> idToInfo_;
};

// 进程内共享实例（对应 Python 模块级状态）
PrefabIdResolver& globalPrefabIdResolver();

} // namespace pr