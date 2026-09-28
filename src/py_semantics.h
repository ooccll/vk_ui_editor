#pragma once
// py_semantics.h — Python 标量/真值语义在 ordered_json 上的内联实现
// （`x or default`、`bool(...)`、`str(x or "")` 等；供 slice_exporter 各片段共用）
#include "json_util.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace pr {

// Python str(x or "")：None/空串/0/False/空容器 → ""
inline std::string orEmpty(const ordered_json& v) {
    switch (v.type()) {
        case ordered_json::value_t::string:  return v.get<std::string>();
        case ordered_json::value_t::boolean: return v.get<bool>() ? "True" : "";
        case ordered_json::value_t::number_integer: {
            const long long n = v.get<long long>();
            return n != 0 ? std::to_string(n) : "";
        }
        case ordered_json::value_t::number_unsigned: {
            const unsigned long long n = v.get<unsigned long long>();
            return n != 0 ? std::to_string(n) : "";
        }
        case ordered_json::value_t::number_float: {
            const double d = v.get<double>();
            if (d == 0.0) return "";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%g", d);
            return buf;
        }
        default: return "";   // null / array / object
    }
}

// Python float(x or default)：None/0/""/False → default
inline double pyFloatOr(const ordered_json& v, double def) {
    if (v.is_number()) {
        const double d = v.get<double>();
        return d != 0.0 ? d : def;
    }
    if (v.is_boolean()) return v.get<bool>() ? 1.0 : def;
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (s.empty()) return def;
        char* end = nullptr;
        const double d = std::strtod(s.c_str(), &end);
        if (end != nullptr && *end == '\0') return d;
    }
    return def;
}

// Python int(x or default)：None/0/""/False → default（浮点向零截断）
inline int pyIntOr(const ordered_json& v, int def) {
    if (v.is_number()) {
        const double d = v.get<double>();
        return d != 0.0 ? static_cast<int>(std::trunc(d)) : def;
    }
    if (v.is_boolean()) return v.get<bool>() ? 1 : def;
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        if (s.empty()) return def;
        char* end = nullptr;
        const long long n = std::strtoll(s.c_str(), &end, 10);
        if (end != nullptr && *end == '\0') return static_cast<int>(n);
    }
    return def;
}

inline double numFieldOr(const ordered_json& o, const char* k1, const char* k2, double def) {
    return pyFloatOr(firstNonNull(o, k1, k2), def);
}

inline int intFieldOr(const ordered_json& o, const char* k1, const char* k2, int def) {
    // 对应 `int(_first_non_none(o, k1, k2, default=def) or 0)`：
    // 键缺失/null → def；键存在 → int(value or 0)（value 为 0 时不再是 def）。
    // 后置回落恒为 0——现有调用点（对齐/枚举字段）的 default 只在键缺失时生效。
    const ordered_json& v = firstNonNull(o, k1, k2);
    if (v.is_null()) return def;
    return pyIntOr(v, 0);
}

inline bool boolField(const ordered_json& o, const char* k1, const char* k2) {
    return truthy(firstNonNull(o, k1, k2));
}

inline std::string strFieldOr(const ordered_json& o, const char* k1, const char* k2) {
    return orEmpty(firstNonNull(o, k1, k2));
}

// dict.get(key, default) 的布尔值：键存在但为 null → bool(null)=False
inline bool boolMemberOr(const ordered_json& o, const char* key, bool def) {
    if (!o.is_object()) return def;
    auto it = o.find(key);
    if (it == o.end()) return def;
    return truthy(*it);
}

// os.path.join 在 Windows 产出反斜杠；资产索引内部可能保留 "/"。输出 JSON 前统一为
// 本地分隔符，与参考实现的字符串形态一致（文件访问仍用原值）。
inline std::string nativePathSlashes(const std::string& utf8) {
    if (utf8.empty()) return utf8;
    fs::path p = u8path(utf8);
    p.make_preferred();
    return p.u8string();
}

} // namespace pr