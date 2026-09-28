// math_match.cpp — 与参考实现同源的 libm（见 math_match.h 的说明）
#include "math_match.h"

#include <cmath>

#ifdef _WIN32
#include <windows.h>
#endif

namespace pr {

namespace {

using UnaryFn = double (*)(double);
using Atan2Fn = double (*)(double, double);

struct MathFns {
    UnaryFn sin = nullptr;
    UnaryFn cos = nullptr;
    UnaryFn tan = nullptr;
    Atan2Fn atan2 = nullptr;
    bool ready = false;
};

const MathFns& fns() {
    static const MathFns resolved = [] {
        MathFns out;
#ifdef _WIN32
        // 显式从 UCRT 解析：与 CPython/Pillow 用的是同一份实现
        if (HMODULE module = LoadLibraryA("ucrtbase.dll")) {
            out.sin = reinterpret_cast<UnaryFn>(GetProcAddress(module, "sin"));
            out.cos = reinterpret_cast<UnaryFn>(GetProcAddress(module, "cos"));
            out.tan = reinterpret_cast<UnaryFn>(GetProcAddress(module, "tan"));
            out.atan2 = reinterpret_cast<Atan2Fn>(GetProcAddress(module, "atan2"));
            out.ready = out.sin != nullptr && out.cos != nullptr && out.tan != nullptr
                     && out.atan2 != nullptr;
        }
#endif
        return out;
    }();
    return resolved;
}

} // namespace

bool mathMatchReady() { return fns().ready; }

const std::string& mathMatchSource() {
    static const std::string source = mathMatchReady() ? "ucrtbase" : "std-fallback";
    return source;
}

double msSin(double x) { return fns().ready ? fns().sin(x) : std::sin(x); }
double msCos(double x) { return fns().ready ? fns().cos(x) : std::cos(x); }
double msTan(double x) { return fns().ready ? fns().tan(x) : std::tan(x); }
double msAtan2(double y, double x) { return fns().ready ? fns().atan2(y, x) : std::atan2(y, x); }

// CPython builtin_sum 的浮点快速路径（3.12 起为 Neumaier 补偿求和）：逐项累加 s，
// 同时把每步的舍入误差补进 c，最后返回 s + c。
double pySum(const std::vector<double>& values) {
    double s = 0.0;
    double c = 0.0;
    for (double x : values) {
        const double t = s + x;
        if (std::fabs(s) >= std::fabs(x)) {
            c += (s - t) + x;
        } else {
            c += (x - t) + s;
        }
        s = t;
    }
    return s + c;
}

} // namespace pr