#pragma once
// html_parser.h — 极简 HTML 解析（对应 Python html.parser.HTMLParser，convert_charrefs=True）
//
// 只需要覆盖参考实现 rich_text._RichParser 用到的行为：起始/结束/自闭合标签、
// 标签属性（名小写、值去引号并解实体）、文本数据（解字符引用）。
#include "render_cli.h"

namespace pr {

using HtmlAttrs = std::vector<std::pair<std::string, std::string>>;

struct HtmlHandler {
    virtual ~HtmlHandler() = default;
    virtual void handleData(const std::string& text) = 0;
    virtual void handleStartTag(const std::string& tag, const HtmlAttrs& attrs) = 0;
    virtual void handleEndTag(const std::string& tag) = 0;
};

// 解析文本；自闭合标签会先调 handleStartTag 再调 handleEndTag
void parseHtml(const std::string& text, HtmlHandler& handler);

// 解 HTML 字符引用（HTMLParser 的 convert_charrefs）
std::string unescapeHtml(const std::string& text);

} // namespace pr