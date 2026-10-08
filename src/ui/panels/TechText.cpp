// TechText.cpp — 科技效果行绘制（科研弹窗 + 科技面板共用；见 TechText.h 的颜色约定）。
#include "ui/panels/TechText.h"

#include <imgui.h>

#include <cstddef>
#include <optional>
#include <string>

#include "core/TextRender.h"
#include "sim/Buff.h"
#include "ui/UiText.h"

namespace lw::ui {

namespace {

const ImVec4 kBaseColor(1.0f, 1.0f, 1.0f, 1.0f);

// 手写 effects 块：整块渲染（作者用内联标记自行强调；数值语义色由作者写标记表达）。
void drawManualEffects(const std::string& text, bool bullet, const char* indent) {
    if (bullet) {
        ImGui::Bullet();
        ImGui::SameLine();
    }
    std::vector<TextSeg> segs;
    if (!bullet && indent != nullptr && *indent != '\0') segs.push_back({indent, kBaseColor});
    for (TextSeg seg : parseRichText(text, kBaseColor)) segs.push_back(std::move(seg));
    drawSegmentedText(segs);
}

}  // namespace

void drawTechDesc(const Config& cfg, const Config::Tech::TechDef& def, int level,
                  const char* indent) {
    const std::string desc = cfg.techDesc(def.id, level);
    if (desc.empty()) return;
    // 短描述用正文色（不再整体压成次要灰）；文案里的内联标记仍可按需着色。
    std::vector<TextSeg> segs;
    if (indent != nullptr && *indent != '\0') segs.push_back({indent, kBaseColor});
    for (TextSeg seg : parseRichText(desc, kBaseColor)) segs.push_back(std::move(seg));
    drawSegmentedText(segs);
}

void drawTechDetail(const Config& cfg, const Config::Tech::TechDef& def, int level,
                    float wrapWidth) {
    const std::string detail = cfg.techDetail(def.id, level);
    if (detail.empty()) return;
    ImGui::PushTextWrapPos(wrapWidth);
    if (hasRichMarkup(detail)) drawRichTextWrapped(detail, kBaseColor, wrapWidth);
    else ImGui::TextUnformatted(detail.c_str());
    ImGui::PopTextWrapPos();
}

void drawTechEffects(const Config& cfg, const Config::Tech::TechDef& def, int level,
                     const std::vector<BuffDef>* oldLevel, bool bullet, const char* indent) {
    // 手写效果块（texts: tech.<id>.effects[.<level>]）存在时**整块替换**自动生成的效果行。
    if (const std::optional<std::string> manual = cfg.techEffects(def.id, level, TextVars{})) {
        drawManualEffects(*manual, bullet, indent);
        return;
    }
    if (level < 1 || level > static_cast<int>(def.levels.size())) return;
    const auto& effects = def.levels[static_cast<size_t>(level - 1)];
    for (size_t i = 0; i < effects.size(); ++i) {
        const BuffDef& buff = effects[i];
        // 旧值按"同下标 + 同类型"匹配（文案与数值都换了一类效果时不做无意义对比）。
        const BuffDef* oldBuff = nullptr;
        if (oldLevel != nullptr && i < oldLevel->size() && (*oldLevel)[i].type == buff.type)
            oldBuff = &(*oldLevel)[i];
        if (bullet) {
            ImGui::Bullet();
            ImGui::SameLine();
        }
        std::vector<TextSeg> segs;
        if (!bullet && indent != nullptr && *indent != '\0') segs.push_back({indent, kBaseColor});
        for (TextSeg seg : colorizeSegments(effectLineSegments(cfg, buff, oldBuff), kBaseColor))
            segs.push_back(std::move(seg));
        drawSegmentedText(segs);
    }
}

}  // namespace lw::ui
