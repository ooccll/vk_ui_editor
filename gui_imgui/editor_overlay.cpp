#include "editor_context.h"
#include "editor_selection.h"
#include "editor_overlay.h"

namespace editor {

static bool overlaySkipComp(const std::string& shortName);

static bool overlaySkipComp(const std::string& shortName) {
    static const std::set<std::string> kSkip = {"Widget", "SpriteExt", "PrefabInfo", "ClearFlag",
                                                "Sprite"};
    return kSkip.count(shortName) > 0;
}

// dl == nullptr 时只统计不绘制（供自检打印核对）
void drawOverlayNode(const ordered_json& e, int depth, const WorkspaceState& st, ImDrawList* dl,
                     const ImVec2& org, float zoom, OverlayStats& stats) {
    const bool active = pr::truthy(pr::member(e, "active"));
    const int idx = pr::intOr(pr::member(e, "itemIndex"), -1);
    if (!nodeVisibleWith(st.selection.hiddenNodes, st.selection.forcedVisibleNodes, idx, active)) return;
    if (!pr::truthy(pr::member(e, "effectiveVisible"))) return;

    auto rectFilled = [&](const ImVec2& p0, const ImVec2& p1, ImU32 c) {
        if (dl != nullptr) dl->AddRectFilled(p0, p1, c);
    };
    auto rect = [&](const ImVec2& p0, const ImVec2& p1, ImU32 c) {
        if (dl != nullptr) dl->AddRect(p0, p1, c);
    };
    auto text = [&](const ImVec2& p, ImU32 c, const char* s) {
        if (dl != nullptr) dl->AddText(p, c, s);
    };

    const ordered_json& b = pr::member(e, "bounds");
    const float l = static_cast<float>(pr::numOr(pr::member(b, "left"), 0.0));
    const float t = static_cast<float>(pr::numOr(pr::member(b, "top"), 0.0));
    const float r = l + static_cast<float>(pr::numOr(pr::member(b, "width"), 0.0));
    const float bo = t + static_cast<float>(pr::numOr(pr::member(b, "height"), 0.0));
    const ImVec2 a(org.x + l * zoom, org.y + t * zoom);
    const ImVec2 bb(org.x + r * zoom, org.y + bo * zoom);
    const float sw = (r - l) * zoom;
    const float sh = (bo - t) * zoom;

    const ordered_json& comps = pr::member(e, "components");
    const bool hasSprite = st.preview.sprites && pr::member(e, "sprite").is_object();
    const bool hasLabel = pr::member(e, "text").is_object();

    if (st.canvas.showWireframe) {
        if (!hasSprite && comps.is_array()) {
            for (const ordered_json& c : comps) {
                if (!c.is_string()) continue;
                const std::string type = c.get<std::string>();
                ImU32 fill = 0;
                if (type == "cc.Button") fill = IM_COL32(80, 180, 80, 35);
                else if (type == "cc.Toggle") fill = IM_COL32(180, 130, 60, 35);
                else if (type == "cc.ScrollView") fill = IM_COL32(60, 130, 180, 35);
                if (fill == 0) continue;
                rectFilled(a, bb, fill);
                stats.fills++;
            }
        }
        if (depth > 0 && sw > 4.0f && sh > 4.0f) {
            rect(a, bb, IM_COL32(60, 100, 140, 200));   // WIREFRAME_ACTIVE
            stats.outline++;
        }
    }

    if (st.canvas.showNames && !st.preview.noText && sw > 30.0f && sh > 12.0f && !hasLabel) {
        std::string badges;
        if (comps.is_array() && sh > 18.0f) {
            int taken = 0;
            for (const ordered_json& c : comps) {
                if (taken >= 2 || !c.is_string()) break;
                std::string shortName = c.get<std::string>();
                if (shortName.rfind("cc.", 0) == 0) shortName = shortName.substr(3);
                if (overlaySkipComp(shortName)) continue;
                if (!badges.empty()) badges += " ";
                badges += shortName;
                taken++;
            }
        }
        if (!badges.empty()) {
            text(ImVec2(a.x + 2.0f, a.y + sh - 13.0f), IM_COL32(180, 220, 255, 220), badges.c_str());
            stats.names++;
        }
        if (sw > 50.0f && sh > 22.0f && !hasSprite) {
            const std::string nodeName = pr::strOr(pr::member(e, "name"), "");
            text(ImVec2(a.x + 2.0f, a.y + 1.0f), IM_COL32(100, 160, 200, 180), nodeName.c_str());
            stats.names++;
        }
    }

    const ordered_json& kids = pr::member(e, "children");
    if (kids.is_array()) {
        for (const ordered_json& k : kids) drawOverlayNode(k, depth + 1, st, dl, org, zoom, stats);
    }
}

// 动态控件的叠加标签（原版 _draw_dynamic_label：[Dynamic]/[Cond] + 名称）
void drawDynamicLabels(const WorkspaceState& st, ImDrawList* dl, const ImVec2& org, float zoom,
                       int& labelCount) {
    if (dl == nullptr || st.preview.noText) return;
    if (!st.canvas.showNames && !st.preview.injectLua) return;   // 原版：show_names or show_dynamic_widget_names
    for (const DynGeom& g : st.canvas.dynGeom) {
        if (g.r <= g.l || g.b <= g.t) continue;
        const DynamicRow& row = st.search.dynRows[g.rowIndex];
        const ImU32 col =
            row.conditional ? IM_COL32(180, 120, 220, 200) : IM_COL32(255, 180, 50, 220);
        const std::string label =
            (row.conditional ? "[Cond] " : "[Dynamic] ") + row.name;
        dl->AddText(ImVec2(org.x + g.l * zoom + 2.0f, org.y + g.t * zoom + 1.0f), col,
                    label.c_str());
        labelCount++;
    }
}

// 白虚线矩形：ImDrawList 没有虚线图元，按 Tk `dash=(4,2)` 的语义沿周长铺短线段
// （相位跨角点连续，起点左上角，顺时针——与原版 preview_canvas.create_rectangle 一致）
void addDashedRect(ImDrawList* dl, const ImVec2& a, const ImVec2& b, ImU32 col, float thickness,
                   float dash , float gap ) {
    const ImVec2 pts[5] = {a, ImVec2(b.x, a.y), b, ImVec2(a.x, b.y), a};
    const float period = dash + gap;
    float phase = 0.0f;
    for (int edge = 0; edge < 4; edge++) {
        const ImVec2 p0 = pts[edge];
        const ImVec2 p1 = pts[edge + 1];
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0.0f) continue;
        const float ux = dx / len;
        const float uy = dy / len;
        float t = 0.0f;
        while (t < len) {
            const float p = std::fmod(phase + t, period);
            const float remain = (p < dash) ? (dash - p) : (period - p);
            const float segEnd = std::min(len, t + remain);
            if (p < dash) {
                dl->AddLine(ImVec2(p0.x + ux * t, p0.y + uy * t),
                            ImVec2(p0.x + ux * segEnd, p0.y + uy * segEnd), col, thickness);
            }
            t = segEnd;
        }
        phase = std::fmod(phase + len, period);
    }
}
}
