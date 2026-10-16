// progress_bar_test.cpp — cc.ProgressBar 进度几何单测（对应引擎 CCProgressBar._updateBarStatus）
//
// 用内联 prefab 构造节点树，直接调用 applyProgressBarLayout，逐值核对水平/垂直/填充/反向四种
// 情形以及幂等性。构建/运行命令见 tests/README.md。
#include "progress_bar.h"
#include "json_util.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>

namespace {

int checks = 0;

void checkNear(double actual, double expected, const std::string& message) {
    checks++;
    if (std::fabs(actual - expected) > 1e-9) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "断言失败: %s（期望 %.10g，实际 %.10g）",
                      message.c_str(), expected, actual);
        throw std::runtime_error(buf);
    }
}

// 一个最小 prefab：ProgressBar 节点 + 其子节点 Bar（barSprite 所在节点）。
// Bar 的几何取自 WidgetSliderOtherDescribe.prefab：294x8、锚点 (0,0.5)、局部位置 -148。
std::string prefabJson(int mode, double totalLength, double progress, bool reverse,
                       double barWidth, double barHeight, int spriteType, double fillRange) {
    const char* tmpl = R"JSON([
  {"__type__":"cc.Prefab","data":{"__id__":1}},
  {"__type__":"cc.Node","_name":"ProgressBarRoot","_parent":null,"_children":[{"__id__":2}],
   "_active":true,"_components":[{"__id__":3}],"_contentSize":{"__type__":"cc.Size","width":300,"height":20},
   "_anchorPoint":{"__type__":"cc.Vec2","x":0.5,"y":0.5},
   "_trs":{"__type__":"TypedArray","ctor":"Float64Array","array":[0,0,0,0,0,0,1,1,1,1]}},
  {"__type__":"cc.Node","_name":"Bar","_parent":{"__id__":1},"_children":[],
   "_active":true,"_components":[{"__id__":4}],
   "_contentSize":{"__type__":"cc.Size","width":BAR_W,"height":BAR_H},
   "_anchorPoint":{"__type__":"cc.Vec2","x":0,"y":0.5},
   "_trs":{"__type__":"TypedArray","ctor":"Float64Array","array":[-148,0,0,0,0,0,1,1,1,1]}},
  {"__type__":"cc.ProgressBar","node":{"__id__":1},"_enabled":true,
   "_N$totalLength":TOTAL,"_N$barSprite":{"__id__":4},"_N$mode":MODE,
   "_N$progress":PROGRESS,"_N$reverse":REVERSE},
  {"__type__":"cc.Sprite","node":{"__id__":2},"_enabled":true,"_spriteFrame":{"__uuid__":"x"},
   "_type":SPRITE_TYPE,"_sizeMode":0,"_fillType":0,"_fillStart":0,"_fillRange":FILL_RANGE,
   "_fillCenter":{"__type__":"cc.Vec2","x":0,"y":0},"_isTrimmedMode":true}
])JSON";
    std::string out = tmpl;
    auto replace = [&out](const char* token, const std::string& value) {
        const size_t pos = out.find(token);
        if (pos == std::string::npos) throw std::runtime_error(std::string("模板缺少占位符: ") + token);
        out.replace(pos, std::string(token).size(), value);
    };
    replace("BAR_W", std::to_string(barWidth));
    replace("BAR_H", std::to_string(barHeight));
    replace("TOTAL", std::to_string(totalLength));
    replace("MODE", std::to_string(mode));
    replace("PROGRESS", std::to_string(progress));
    replace("REVERSE", reverse ? "true" : "false");
    replace("SPRITE_TYPE", std::to_string(spriteType));
    replace("FILL_RANGE", std::to_string(fillRange));
    return out;
}

struct Fixture {
    pr::PrefabTree tree;
    pr::Node* barNode = nullptr;

    // 当前 barSprite 组件里的 _fillRange（填充模式用）
    double fillRange() {
        pr::Comp* sprite = barNode->getEnabledComponent("cc.Sprite");
        if (sprite == nullptr) throw std::runtime_error("找不到 cc.Sprite");
        return pr::numOr(pr::member(sprite->json(), "_fillRange"), -999.0);
    }
};

Fixture build(int mode, double totalLength, double progress, bool reverse, double barWidth,
              double barHeight, int spriteType, double fillRange) {
    Fixture f;
    std::string err;
    if (!pr::parsePrefabTree(prefabJson(mode, totalLength, progress, reverse, barWidth, barHeight,
                                        spriteType, fillRange), f.tree, err)) {
        throw std::runtime_error("解析失败: " + err);
    }
    for (auto& kv : f.tree.byIdx) {
        if (kv.second->name == "Bar") f.barNode = kv.second;
    }
    if (f.barNode == nullptr) throw std::runtime_error("找不到 Bar 节点");
    return f;
}

// 默认 bar 尺寸 294x8、非 FILLED 的便利构造
Fixture build(int mode, double totalLength, double progress, bool reverse) {
    return build(mode, totalLength, progress, reverse, 294.0, 8.0, 0, 0.0);
}

// 水平模式：宽度取 totalLength*progress，高度不变；锚点 (0,0.5) 与序列化锚点一致，故位置不变
void testHorizontal() {
    {
        Fixture f = build(0, 244.0, 1.0, false);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.barNode->width, 244.0, "progress=1 时宽度");
        checkNear(f.barNode->height, 8.0, "progress=1 时高度");
        checkNear(f.barNode->anchorX, 0.0, "水平锚点 X");
        checkNear(f.barNode->anchorY, 0.5, "水平锚点 Y");
        checkNear(f.barNode->posX, -148.0, "锚点已对齐时位置不变");
    }
    {
        Fixture f = build(0, 244.0, 0.5, false);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.barNode->width, 122.0, "progress=0.5 时宽度");
        checkNear(f.barNode->posX, -148.0, "progress=0.5 时位置不变");
    }
    {
        Fixture f = build(0, 244.0, 0.0, false);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.barNode->width, 0.0, "progress=0 时宽度");
    }
    {
        Fixture f = build(0, 244.0, 1.5, false);   // 越界按引擎 clamp01 处理
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.barNode->width, 244.0, "progress>1 被夹到 1");
    }
}

// 反向水平：锚点变 (1,0.5)，位置按 totalLength*(1-旧锚点) 补偿一次
void testHorizontalReverse() {
    Fixture f = build(0, 244.0, 1.0, true);
    pr::applyProgressBarLayout(f.tree.root);
    checkNear(f.barNode->anchorX, 1.0, "反向锚点 X");
    checkNear(f.barNode->width, 244.0, "反向宽度");
    checkNear(f.barNode->posX, -148.0 + 244.0, "反向位置补偿一次");
}

// 垂直模式：高度取 totalLength*progress，宽度不变；锚点变 (0.5,0)（反向 (0.5,1)），
// X/Y 都按 totalWidth/totalHeight 补偿
void testVertical() {
    {
        Fixture f = build(1, 244.0, 0.5, false);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.barNode->height, 122.0, "垂直 progress=0.5 时高度");
        checkNear(f.barNode->width, 294.0, "垂直宽度不变");
        checkNear(f.barNode->anchorX, 0.5, "垂直锚点 X");
        checkNear(f.barNode->anchorY, 0.0, "垂直锚点 Y");
        checkNear(f.barNode->posX, -148.0 + 294.0 * 0.5, "垂直位置补偿 X");
        checkNear(f.barNode->posY, 244.0 * (0.0 - 0.5), "垂直位置补偿 Y");
    }
    {
        Fixture f = build(1, 244.0, 0.5, true);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.barNode->anchorY, 1.0, "垂直反向锚点 Y");
        checkNear(f.barNode->posY, 244.0 * (1.0 - 0.5), "垂直反向位置补偿 Y");
    }
}

// 填充模式：只写 barSprite 的 _fillRange，节点几何不动
void testFilled() {
    {
        Fixture f = build(2, 1.0, 0.4, false, 294.0, 8.0, 3, 0.0);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.fillRange(), 0.4, "填充模式 fillRange");
        checkNear(f.barNode->width, 294.0, "填充模式不改节点宽度");
        checkNear(f.barNode->anchorX, 0.0, "填充模式不改锚点");
    }
    {
        Fixture f = build(2, 1.0, 0.4, true, 294.0, 8.0, 3, 0.0);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.fillRange(), -0.4, "填充模式反向取负");
    }
    {
        // barSprite 不是 FILLED 类型：引擎只告警，什么都不改
        Fixture f = build(2, 1.0, 0.4, false, 294.0, 8.0, 0, 0.0);
        pr::applyProgressBarLayout(f.tree.root);
        checkNear(f.fillRange(), 0.0, "非 FILLED barSprite 时 fillRange 不变");
    }
}

// 幂等：预览每帧重建后会重跑，连调两次结果必须一致
void testIdempotent() {
    Fixture f = build(0, 244.0, 0.5, true);
    pr::applyProgressBarLayout(f.tree.root);
    const double width = f.barNode->width;
    const double posX = f.barNode->posX;
    const double anchorX = f.barNode->anchorX;
    pr::applyProgressBarLayout(f.tree.root);
    checkNear(f.barNode->width, width, "幂等：宽度");
    checkNear(f.barNode->posX, posX, "幂等：位置");
    checkNear(f.barNode->anchorX, anchorX, "幂等：锚点");

    Fixture vertical = build(1, 244.0, 0.5, true);
    pr::applyProgressBarLayout(vertical.tree.root);
    const double posY = vertical.barNode->posY;
    const double height = vertical.barNode->height;
    pr::applyProgressBarLayout(vertical.tree.root);
    checkNear(vertical.barNode->posY, posY, "幂等：垂直位置");
    checkNear(vertical.barNode->height, height, "幂等：垂直高度");

    Fixture filled = build(2, 1.0, 0.4, false, 294.0, 8.0, 3, 0.0);
    pr::applyProgressBarLayout(filled.tree.root);
    pr::applyProgressBarLayout(filled.tree.root);
    checkNear(filled.fillRange(), 0.4, "幂等：填充模式 fillRange");
}

} // namespace

int main() {
    try {
        testHorizontal();
        testHorizontalReverse();
        testVertical();
        testFilled();
        testIdempotent();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    std::printf("PASS %d progress_bar checks\n", checks);
    return 0;
}