#pragma once
// screenshot_structure.h — 截图搜图的结构推断、结构打分与总入口（对应 screenshot_search
// 的 _infer_structure_from_image / _apply_structure_keyword_override /
// _score_structure_signature_against_item / search_prefabs_by_image）
//
// 明示边界：`_collect_visual_candidates` 及其图像特征链（_extract_image_features_from_pil /
// _make_binary_hash / _make_difference_hash / _prefilter_visual_score / 特征缓存）在参考
// 实现中**无任何调用点**（死代码），故未移植；`search_prefabs_by_image` 实为 index_only
// （只用结构分 + 文本分）。见 doc/archive/STAGE2_screenshot_structure.md。
#include "prefab_cli.h"
#include "raster_image.h"

namespace pr {

// 内容掩码（对应 _make_content_mask）：返回按行主序的 0/1 字节
struct ContentMask {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> values;   // 0/1
};

ContentMask makeContentMask(const Image& img);

// 对应 _crop_to_content：返回裁剪后的 RGBA 图与其掩码（长度对齐裁剪图）
struct CroppedContent {
    Image image;
    ContentMask mask;
};

CroppedContent cropToContent(const Image& img);

// 对应 _find_profile_peak
std::pair<double, double> findProfilePeak(const std::vector<float>& profile, double startRatio,
                                          double endRatio);

// 对应 _infer_structure_from_image
ordered_json inferStructureFromImage(const Image& queryImage, const ordered_json& ocrSignature,
                                     const std::string& extraQuery = "");

// 对应 _apply_structure_keyword_override
ordered_json applyStructureKeywordOverride(const ordered_json& structureSignature,
                                           const std::vector<std::string>& structureKeywords);

// 对应 _score_structure_signature_against_item（score 与 reasons；reasons 顺序确定，可逐项对齐）
std::pair<double, std::vector<std::string>> scoreStructureSignatureAgainstItem(
    const ordered_json& structureSignature, const ordered_json& item);

// 对应 search_prefabs_by_image（index_only）：results 为排序后的结果数组，meta 为元信息。
bool searchPrefabsByImage(const std::string& imagePath, const ordered_json& indexData, int limit,
                          const std::string& extraQuery,
                          const std::vector<std::string>& structureKeywords, ordered_json& results,
                          ordered_json& meta, std::string& err);

} // namespace pr