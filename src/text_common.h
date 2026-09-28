#pragma once
// text_common.h — 文本判定的公共谓词（rich_text.py / font_metrics.py / label_wrap.py 用到）
#include "render_cli.h"

namespace pr {

// rich_text._word_character 对一个码点的判定（调用方需先取簇的首码点）
bool isWordCharacterCp(uint32_t cp);
// rich_text._is_cjk（中文/日文/韩文范围）
bool isCjk(uint32_t cp);
// rich_text._is_unicode_space
bool isUnicodeSpace(uint32_t cp);
// JS 正则 \s（ECMAScript WhiteSpace + LineTerminator），供 \S 的等价实现使用
bool isJsWhitespace(uint32_t cp);
// Python str.isspace() 的单字符判定（Unicode White_Space）
bool isPySpace(uint32_t cp);

// rich_text.word_tokens：按 grapheme 聚类后合并相邻"词字符"簇
std::vector<std::string> wordTokens(const std::string& text);

// 与 Python 的 .replace("\r\n","\n").replace("\r","\n") 一致
std::string normalizeNewlines(const std::string& text);
// Python str.split("\n")：空串也返回一个空元素
std::vector<std::string> splitLines(const std::string& text);
// Python str.lstrip()：去掉前导空白（按 Unicode White_Space）
std::string lstrip(const std::string& text);

} // namespace pr