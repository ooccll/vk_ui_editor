#pragma once
// math_match.h — 与参考实现同源的 libm
//
// 参考实现（CPython + Pillow）在 Windows 上用的是 UCRT（ucrtbase.dll）里的 sin/cos/tan；
// zig 自带的 libm 在**同一参数**上会差 1 ulp——实测 2000 个角度里 sin 31 个、cos 42 个、
// tan 84 个不一致（差值都在 1 ulp 内）。这足以让旋转采样/遮罩判定的取整结果翻像素，
// 所以凡是要与参考实现逐位对齐的三角函数都走这里。
//
// 实现：启动时从 ucrtbase.dll 解析同名导出；拿不到就回落到 std::（并可通过
// mathMatchSource 报告，渲染入口会因此报错，不做静默降级）。
#include <string>
#include <vector>

namespace pr {

// ucrtbase 是否已解析成功
bool mathMatchReady();
// "ucrtbase" 或 "std-fallback"
const std::string& mathMatchSource();

double msSin(double x);
double msCos(double x);
double msTan(double x);
double msAtan2(double y, double x);

// CPython 的 sum()：3.12 起对 float 走 Neumaier 补偿求和，与朴素左到右累加**不等价**
// （实测 2003 组真实宽度里 723 组相差 1 ulp，约 36%）。
// 参考实现用 sum() 求几何量（Layout 容器自适应尺寸、RichText 行宽）的地方都必须走这里，
// 否则容器宽度会差 1 ulp 并传播给该布局下的全部子节点。
double pySum(const std::vector<double>& values);

} // namespace pr