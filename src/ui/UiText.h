// UiText.h — UI 文本渲染统一辅助（2026-08 工程改进）。
// 历史：势力色→ImVec4 转换在各面板 5 份副本（DebugPanel/Menu/TechPanel/StatsPanel/
// MessagePanel 各写一份）；彩色文本（消息"前缀白+势力名着色+后缀白"、科技旧值黄/新值绿）
// 各写各的。本文件收敛：
//   - rgbToImVec4 / factionColor：颜色转换单点
//   - TextSeg + drawSegmentedText：分段彩色文本（单行；段间无缝拼接）
//   - drawTextWithHighlight：文本中定位 token（如势力名）并着色，其余用 base 色
// 纯展示层（依赖 ImGui），编入应用目标；不可单测（无 ImGui 上下文）。
#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include <imgui.h>

#include "core/RichText.h"
#include "core/Simulation.h"

namespace lw::ui {

// 固定界面文案（texts: ui.<name>.text）。缺失时返回完整 key（玩家可直接看到，
// 便于发现漏项），并只告警一次；调用点集中，不在各面板写静默兜底。
std::string uiText(const Config& config, std::string_view key);

// array<int,3>（势力色等 0-255）→ ImVec4。
inline ImVec4 rgbToImVec4(const std::array<int, 3>& rgb, float a = 1.0f) {
    return ImVec4(rgb[0] / 255.0f, rgb[1] / 255.0f, rgb[2] / 255.0f, a);
}

// 势力色（0=中立/越界 → 灰 180）。消息/科技/统计/排行榜共用。
inline ImVec4 factionColor(const Simulation& sim, int factionId) {
    std::array<int, 3> rgb{180, 180, 180};
    if (factionId >= 1 && factionId < static_cast<int>(sim.factions().size()))
        rgb = sim.faction(factionId).color;
    return rgbToImVec4(rgb);
}

// 一段彩色文本（纯单段 → 等价 TextUnformatted；空段自动跳过）。
struct TextSeg {
    std::string text;
    ImVec4 color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
};

// 绘制分段彩色文本：单行，段间以 SameLine(0,0) 无缝拼接，颜色按段 Push/Pop。
void drawSegmentedText(const std::vector<TextSeg>& segs);

// ---- 内联标记（文本系统扩展 §5，2026-10）----
// 解析在 core/RichText.h（纯字符串、可单测）；本层只负责"语义样式 → 调色板颜色"与绘制。
// 数据里只写具名样式（up/down/new/old/warn/dim/accent），**不允许**写 RGB；换配色只改这里。
ImVec4 richStyleColor(RichStyle style, const ImVec4& base = ImVec4(1, 1, 1, 1));

// 文本里是否含内联标记（`[`）。用于"没有标记就走原来的纯文本路径"，保证旧文案渲染逐字不变。
inline bool hasRichMarkup(std::string_view text) { return lw::hasRichMarkup(text); }

// 解析 + 上色：未标记部分用 base 色，标记段取对应语义样式色。
// 未知样式/未闭合等：按字面显示并把首个问题写进 error（不静默）。
std::vector<TextSeg> parseRichText(std::string_view text, const ImVec4& base = ImVec4(1, 1, 1, 1),
                                   std::string* error = nullptr);

// 语义分段（core/RichText.h 的 RichSeg）→ 彩色分段。已经算好分段的调用方（如效果行）用它上色。
std::vector<TextSeg> colorizeSegments(const std::vector<RichSeg>& segs, const ImVec4& base);

// 绘制（单行 / 按宽度折行）。解析问题每个不同消息只告警一次（避免逐帧刷日志）。
void drawRichText(std::string_view text, const ImVec4& base = ImVec4(1, 1, 1, 1));
// wrapWidth <= 0 → 用当前可用宽度。
void drawRichTextWrapped(std::string_view text, const ImVec4& base = ImVec4(1, 1, 1, 1),
                         float wrapWidth = 0.0f);

// 便捷：在 text 中定位 token（如势力名）并高亮（highlight 色），其余 base 色；
// 找不到 token → 整段 base 色。MessagePanel 势力名着色即此。
void drawTextWithHighlight(const std::string& text, const std::string& token,
                           const ImVec4& highlight, const ImVec4& base = ImVec4(1, 1, 1, 1));

// 按 Config::Faction.nameColors 绘制势力名；颜色规则按 UTF-8 字符而不是字节应用。
// 这是"画一个势力名"的唯一入口（消息段、排行榜成员列等都走它）。
void drawFactionName(const Config::Faction& faction);
void drawFactionName(const Simulation& sim, int factionId);
bool factionNameSelectable(const Config::Faction& faction, bool selected, const char* id);

}  // namespace lw::ui
