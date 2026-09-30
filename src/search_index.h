#pragma once
// search_index.h — prefab 搜索索引（对应参考实现的 search_index.py）
//
// 数据模型仍与 Python 原版的 schema 同构，且打分逻辑与 search_index.py 完全一致
// （用 Python↔C++ 结果对拍验收）。索引**不带版本号**：读写两端同源发布，格式变化
// 直接改，不保留旧数据兼容；JSON 索引仍可读（对拍与导出用）。
// 本文件只做索引/检索，不涉及渲染。
#include "index_binary.h"
#include "prefab_tree.h"

namespace pr {

// Python str.lower() 的 ASCII 等价实现（本项目语料为 ASCII + CJK，CJK 不受 lower 影响）
std::string asciiLower(const std::string& s);

// 对应 search_index._tokenize（驼峰切分 → 分隔符替换 → 取词并 lower），供
// screenshot_search 的文本打分复用。
std::vector<std::string> tokenizeText(const std::string& text);

// 对应 search_index._query_terms 的 tag_terms（命中别名的标签集合；顺序不保证）
std::vector<std::string> queryTagTerms(const std::string& query);

// 对应 search_index.item_matches_effective_tag：侧向结构标签（left_side/right_side）
// 走结构性判定，其余标签直接查 item["tags"]。供 GUI 的关键词过滤复用。
bool itemMatchesEffectiveTag(const ordered_json& item, const std::string& tag);

// 对应 search_index._score_query_against_item（返回 score 与诊断理由）
std::pair<int, std::vector<std::string>> scoreQueryAgainstItemResult(const std::string& query,
                                                                     const ordered_json& item);

// 载入 schema v9 索引；版本不符/文件损坏返回 false 并填 err（对应 load_search_index）
bool loadSearchIndex(const fs::path& path, ordered_json& out, std::string& err);

// 关键词搜索（对应 search_prefabs；返回按 (-score, bucket, rel_path) 排序的前 limit 条，
// limit <= 0 表示不限条数、返回全部命中）。
// 注：结果中的 reasons 保留**完整**诊断理由（参考实现为展示截断到前 10 条；排名不受影响，
// 且 Python 对 set 的迭代顺序依赖 PYTHONHASHSEED，无法逐序对齐，故以完整多重集对拍）。
std::vector<ordered_json> searchPrefabs(const ordered_json& index, const std::string& query, int limit);

// 按精灵文件名搜索（对应 search_prefabs_by_sprite_name；无 limit，返回全部命中）
std::vector<ordered_json> searchPrefabsBySpriteName(const ordered_json& index, const std::string& query);

// 相似 prefab（对应 find_similar_prefabs；target 为 analyzePrefab 的产物；
// limit <= 0 表示不限条数、返回全部命中）
std::vector<ordered_json> findSimilarPrefabs(const ordered_json& index, const ordered_json& target, int limit);

// 向上回溯查找规范的项目 Prefab 根（同时含 Public 与 PublicPanelSymbol 的那一层）。
// 传入任意层级（含 Prefab 的子目录）都返回规范根；找不到返回空。
fs::path canonicalPrefabRoot(const fs::path& prefabRoot);

// 分析单个 prefab，产出 schema v9 的一个 item（对应 analyze_prefab）。
// tree 需已载入；prefabRoot 用于计算 rel_path（存进 item，目录列表按所选根匹配它）。
// auxRoot 为规范 Prefab 根：与 prefabRoot 不同（选中了子目录）时，tab_descs 与
// bucket/tags/路径词元改按「相对 auxRoot 的逻辑路径」计算——tab 描述表的键始终按
// 规范根归一化，用子目录相对路径查会全部落空。为空则一律用 rel_path。
// spriteAliasesByUuid / tabDescsByRel 为空时行为与 Python 传 None 一致。
// mtimeEpoch >= 0 时直接采用（调用方通常已经 stat 过文件），否则自行读取文件时间。
ordered_json analyzePrefab(PrefabTree& tree,
                           const fs::path& prefabPath,
                           const fs::path& prefabRoot,
                           const fs::path& auxRoot = {},
                           const std::map<std::string, std::vector<std::string>>& spriteAliasesByUuid = {},
                           const std::map<std::string, std::vector<std::string>>& tabDescsByRel = {},
                           double mtimeEpoch = -1.0);

// ---- 索引构建（对应 build_search_index 及其辅助）----
// 向上回溯查找 client/mui/Tab（同时含 UIViewTab.xls 与 UIPrefabTab.xls）
fs::path findMuiTabDir(const fs::path& prefabRoot);
// 解析 szDesc 描述表（对应 load_tab_descriptions；键为归一化小写相对路径）
std::map<std::string, std::vector<std::string>> loadTabDescriptions(const fs::path& prefabRoot);
// 扫描 *.plist.meta 派生 sprite uuid → 别名（对应 _build_sprite_aliases_by_uuid）
std::map<std::string, std::vector<std::string>> buildSpriteAliasesByUuid(const fs::path& prefabRoot);
// 全量构建索引并写盘（对应 build_search_index）
bool buildSearchIndex(const fs::path& prefabRoot, const fs::path& outputPath,
                      ordered_json& out, std::string& err);

// 增量构建的结果统计
struct BuildStats {
    int analyzed = 0;          // 本次真正重新分析的 prefab 数
    int reused = 0;            // 从既有索引直接沿用的条目数
    int removed = 0;           // 既有索引里有、磁盘上已消失的条目数
    bool auxChanged = false;   // 图集 *.plist.meta 或 MUI Tab 表变了 → 全部重算
    bool incremental = false;  // 是否走了增量路径（false = 退化为全量）
    bool wroteIndex = false;   // 是否回写了索引文件
};

// 增量构建：以 outputPath 上已有的 PBIX 索引为基线，只重算 mtime 变化的 prefab，
// 其余条目直接沿用；图集/Tab 表签名变化则退化为全量。
// 内容完全没变时不回写文件，此时 out 只填信封字段（total_prefabs 取基线值）、items 为空数组，
// 调用方应沿用磁盘上已有的索引（stats->wroteIndex 为 false 即表示这种情况）。
// outputPath 不存在、不是 PBIX、或 prefab_root 与基线不同时，自动退化为全量构建。
bool buildSearchIndexIncremental(const fs::path& prefabRoot, const fs::path& outputPath,
                                 ordered_json& out, BuildStats* stats, std::string& err);

// 读取 PBIX 索引里记录的外部输入签名（非 PBIX 或读取失败返回全 0）
AuxSignatures readIndexAuxSignatures(const fs::path& indexPath);

} // namespace pr