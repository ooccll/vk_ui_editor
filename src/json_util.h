#pragma once
// json_util.h — ordered_json 读取小工具（Python dict.get 的等价语义）
#include "render_cli.h"

namespace pr {

// 取成员；不存在时返回一个静态 null（对应 dict.get 的默认值语义）
inline const ordered_json& member(const ordered_json& o, const char* key) {
    static const ordered_json kNull;
    if (!o.is_object()) return kNull;
    auto it = o.find(key);
    return it == o.end() ? kNull : *it;
}

// Python 的 bool(value) 语义
inline bool truthy(const ordered_json& v) {
    switch (v.type()) {
        case ordered_json::value_t::boolean:        return v.get<bool>();
        case ordered_json::value_t::number_integer:  return v.get<int64_t>() != 0;
        case ordered_json::value_t::number_unsigned: return v.get<uint64_t>() != 0;
        case ordered_json::value_t::number_float:    return v.get<double>() != 0.0;
        case ordered_json::value_t::string:          return !v.get_ref<const std::string&>().empty();
        case ordered_json::value_t::array:           return !v.empty();
        case ordered_json::value_t::object:          return !v.empty();
        default:                                     return false;   // null / 其他
    }
}

inline double numOr(const ordered_json& v, double def) {
    return v.is_number() ? v.get<double>() : def;
}

// 对应 Python dict.get(key, default)：键不存在时才用默认值（键存在但为 null 时保留 null）
inline ordered_json memberOr(const ordered_json& o, const char* key, const ordered_json& def) {
    if (!o.is_object()) return def;
    auto it = o.find(key);
    return it == o.end() ? def : *it;
}

inline int intOr(const ordered_json& v, int def) {
    return v.is_number() ? static_cast<int>(v.get<double>()) : def;
}

inline std::string strOr(const ordered_json& v, const std::string& def) {
    return v.is_string() ? v.get<std::string>() : def;
}

inline std::string typeOf(const ordered_json& o) {
    return strOr(member(o, "__type__"), "");
}

// 按候选键顺序取第一个"存在且非 null"的值（对应 renderer._first_non_none）
template <typename... Keys>
inline const ordered_json& firstNonNull(const ordered_json& o, Keys... keys) {
    static const ordered_json kNull;
    const char* candidates[] = {keys...};
    for (const char* key : candidates) {
        if (!o.is_object()) break;
        auto it = o.find(key);
        if (it != o.end() && !it->is_null()) return *it;
    }
    (void)kNull;
    return kNull;
}

} // namespace pr