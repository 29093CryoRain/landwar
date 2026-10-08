// TechPanel.cpp — 科技面板实现（开发计划 P8，思路 6.2 / "科技细节"）。
#include "ui/panels/TechPanel.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cstdio>
#include <optional>

#include "core/Simulation.h"
#include "ui/panels/TechText.h"
#include "ui/UiText.h"  // factionColor（势力色 → ImVec4，2026-08 统一）
#include "world/Faction.h"

namespace lw::ui {

namespace {

// 科技悬浮说明（texts: tech.<id>.desc / tech.<id>.detail，级专用优先）+ 当前等级的效果文案
// （手写 effects 块优先，否则逐条 buff 模板）。
void drawTechTooltip(const Config& cfg, const Config::Tech::TechDef& def, int level) {
    const int lv = std::clamp(level, 1, std::max(1, static_cast<int>(def.levels.size())));
    if (cfg.techDesc(def.id, lv).empty() && cfg.techDetail(def.id, lv).empty()) return;
    ImGui::BeginTooltip();
    // 短描述（正文色）与机制长说明（折行）：与科研弹窗共用 TechText 的同一入口。
    drawTechDesc(cfg, def, lv, "");
    if (!cfg.techDetail(def.id, lv).empty()) {
        ImGui::Separator();
        drawTechDetail(cfg, def, lv, ImGui::GetFontSize() * 24.0f);
    }
    if (!def.levels.empty() && !def.levels[static_cast<size_t>(lv - 1)].empty()) {
        ImGui::Separator();
        // 当前等级效果行：与科研弹窗共用唯一入口（数值当前值绿；模板内联标记照常生效）。
        drawTechEffects(cfg, def, lv, nullptr, /*bullet=*/true, "");
    }
    ImGui::EndTooltip();
}

}  // namespace

TechPanel::TechPanel() {
    state.id = "tech";       // 唯一 id（ImGui 窗口 id / 布局持久化键）
    state.title = "科技";
    state.movable = true;    // 可移动、可隐藏（主面板开关控制）
    state.visible = false;   // 默认隐藏，用户从主面板"面板"区打开
}

void TechPanel::draw(PanelCtx& ctx) {
    const Simulation& sim = *ctx.sim;
    const auto& cfg = sim.config();
    if (cfg.tech.techs.empty()) {
        ImGui::TextUnformatted("无科技定义（config.tech 为空）");
        return;
    }
    char buf[128];
    for (int fid : sim.selectedFactionIds()) {
        const Faction& f = sim.faction(fid);
        drawFactionName(sim, fid);
        ImGui::SameLine();
        std::snprintf(buf, sizeof(buf), "科技等级 %d", f.techLevel());
        ImGui::TextUnformatted(buf);
        // 科技点进度（到阈值获得科研机会）。
        if (f.tech.threshold > 0.0) {
            const double ratio = f.tech.points / f.tech.threshold;
            const float frac = ratio > 1.0 ? 1.0f : (ratio < 0.0 ? 0.0f : static_cast<float>(ratio));
            std::snprintf(buf, sizeof(buf), "科技点 %.0f/%.0f", f.tech.points, f.tech.threshold);
            ImGui::ProgressBar(frac, ImVec2(-FLT_MIN, 0.0f), buf);
        }
        // 已拥有科技 + 等级。
        const size_t n = std::min(f.tech.levels.size(), cfg.tech.techs.size());
        bool any = false;
        for (size_t i = 0; i < n; ++i) {
            if (f.tech.levels[i] <= 0) continue;
            any = true;
            const auto& def = cfg.tech.techs[i];
            std::snprintf(buf, sizeof(buf), "  %s Lv %d", def.name.c_str(), f.tech.levels[i]);
            ImGui::TextUnformatted(buf);
            // 悬浮显示机制长描述与当前等级效果（texts + buff 模板）。
            if (ImGui::IsItemHovered()) drawTechTooltip(cfg, def, f.tech.levels[i]);
        }
        if (!any) ImGui::TextUnformatted("  （暂无科技）");
        ImGui::Separator();
    }
}

}  // namespace lw::ui
