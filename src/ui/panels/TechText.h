// TechText.h — 科技效果行的**唯一绘制入口**（2026-10：科研弹窗与科技面板共用，保证同文案同色）。
//
// 颜色约定（两处必须一致，改这里就同时改两处）：
//   - 效果行里的**数值**：新值/当前值绿（RichStyle::Up），升级对比的旧值黄（RichStyle::Down）；
//   - 其余文字用默认色；模板/文案里的内联标记（文本系统扩展 §5）照常生效，用于句内强调。
// 内容来源：`tech.<id>.effects[.<级别>]` 手写块存在 → 整块渲染；否则按 `levels` 逐条渲染
// （分段由 sim/Buff.h 的 effectLineSegments 计算，纯逻辑、可单测）。
#pragma once

#include <vector>

#include "core/Config.h"

namespace lw::ui {

// 科技短描述（texts: tech.<id>.desc[.<级别>]）：两处统一用正文色，单行；
// indent 为缩进前缀（科研弹窗传 "      "，Tooltip 传 ""）。文案里的内联标记照常生效。
void drawTechDesc(const Config& cfg, const Config::Tech::TechDef& def, int level,
                  const char* indent);

// 科技机制长说明（texts: tech.<id>.detail[.<级别>]）：两处统一按 wrapWidth 折行；
// 没有内联标记时走原来的纯文本路径（外观逐字不变），有标记时逐段上色。
void drawTechDetail(const Config& cfg, const Config::Tech::TechDef& def, int level,
                    float wrapWidth);

// 绘制某一级的效果行。
//   level   ：要显示的那一级（1 起）；也用于查级专用的 desc/detail/effects。
//   oldLevel：升级前的旧一级（可为 nullptr）——按**效果类型**匹配补 `（旧 <数值>）`。
//   bullet  ：true 用项目符号（面板 Tooltip），false 用 indent 缩进（科研弹窗）。
void drawTechEffects(const Config& cfg, const Config::Tech::TechDef& def, int level,
                     const std::vector<BuffDef>* oldLevel, bool bullet, const char* indent);

}  // namespace lw::ui
