#pragma once
// screenshot_text.h — 截图搜图的文本侧（对应 screenshot_search 的 OCR 文本特征与打分）
//
// 覆盖：_flatten_cjk_text / _compact_ocr_text / _unique_preserve_order / _build_cjk_grams /
// _gram_weight / _make_structure_terms / _build_ocr_signature /
// _score_text_signature_against_item / _collect_text_score_map。
// 图像特征与结构推断（bHASH/dHASH/内容裁剪/结构签名）尚未移植，见文档。
#include "prefab_cli.h"

namespace pr {

// 对应 _flatten_cjk_text：只保留 U+4E00–U+9FFF 的字符
std::string flattenCjkText(const std::string& text);
// 对应 _compact_ocr_text：先按 _normalize_spaces 归一，再去掉汉字之间的空白
std::string compactOcrText(const std::string& text);
// 对应 _unique_preserve_order
std::vector<std::string> uniquePreserveOrder(const std::vector<std::string>& values);
// 对应 _build_cjk_grams
std::vector<std::string> buildCjkGrams(const std::string& flatCjkText, int maxCount = 80);
// 对应 _gram_weight
double gramWeight(const std::string& gram);
// 对应 _make_structure_terms
std::vector<std::string> makeStructureTerms(const std::vector<std::string>& tags);

// 对应 _build_ocr_signature
ordered_json buildOcrSignature(const std::string& ocrText, const std::string& extraQuery = "");

// 对应 _score_text_signature_against_item（返回 score 与诊断理由）。
// reasons 为**完整**多重集：参考实现截断（base[:3] 后 [:8]）的前缀受 Python set 迭代
// 顺序影响，不可逐序/逐项对齐（见 search_index.h）；score 与命中集合一致。
std::pair<double, std::vector<std::string>> scoreTextSignatureAgainstItem(
    const ordered_json& ocrSignature, const std::string& extraQuery, const ordered_json& item);

// 对应 _collect_text_score_map：query → { abspath(item.path): {score, reasons} }
ordered_json collectTextScoreMap(const ordered_json& indexData, const std::string& query);

} // namespace pr