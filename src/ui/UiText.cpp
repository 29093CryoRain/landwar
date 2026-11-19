// UiText.cpp — 分段彩色文本绘制实现（2026-08 工程改进 + 2026-10 内联标记，见 UiText.h 说明）。
#include "ui/UiText.h"

#include <cstddef>
#include <string_view>
#include <unordered_set>

#include <spdlog/spdlog.h>

namespace lw::ui {

namespace {

bool sameColor(const ImVec4& a, const ImVec4& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

// 已告警过的解析问题（"warn 一次"，避免逐帧刷日志）。UI 单线程。
std::unordered_set<std::string>& warnedRichTextProblems() {
    static std::unordered_set<std::string> warned;
    return warned;
}

std::unordered_set<std::string>& warnedMissingUiText() {
    static std::unordered_set<std::string> warned;
    return warned;
}

size_t utf8CharLength(const std::string& text, size_t offset) {
    const unsigned char lead = static_cast<unsigned char>(text[offset]);
    size_t length = lead < 0x80 ? 1 : (lead < 0xE0 ? 2 : (lead < 0xF0 ? 3 : 4));
    if (offset + length > text.size()) length = 1;
    return length;
}

std::vector<TextSeg> factionNameSegments(const Config::Faction& faction) {
    std::vector<TextSeg> result;
    for (size_t pos = 0, index = 0; pos < faction.name.size(); ++index) {
        const size_t length = utf8CharLength(faction.name, pos);
        const std::string source = index < faction.nameColors.size()
                                       ? faction.nameColors[index]
                                       : "primary";
        const auto& color = source == "secondary" ? faction.secondary : faction.color;
        result.push_back({faction.name.substr(pos, length), rgbToImVec4(color)});
        pos += length;
    }
    return result;
}

}  // namespace

std::string uiText(const Config& config, std::string_view key) {
    const std::string keyText(key);
    if (const std::string* text = config.text(keyText)) return *text;
    if (warnedMissingUiText().insert(keyText).second)
        spdlog::error("texts missing UI key '{}'", keyText);
    return keyText;
}

ImVec4 richStyleColor(RichStyle style, const ImVec4& base) {
    switch (style) {
        case RichStyle::Up: return ImVec4(0.35f, 0.95f, 0.35f, 1.0f);    // 提升/新值
        case RichStyle::Down: return ImVec4(0.95f, 0.90f, 0.20f, 1.0f);  // 降低/旧值
        case RichStyle::Warn: return ImVec4(1.00f, 0.55f, 0.25f, 1.0f);  // 警示
        case RichStyle::Dim: return ImVec4(0.62f, 0.62f, 0.62f, 1.0f);   // 次要
        case RichStyle::Accent: return ImVec4(0.55f, 0.85f, 1.00f, 1.0f); // 强调
        case RichStyle::Base:
        default: return base;
    }
}

std::vector<TextSeg> colorizeSegments(const std::vector<RichSeg>& segs, const ImVec4& base) {
    std::vector<TextSeg> out;
    out.reserve(segs.size());
    for (const RichSeg& seg : segs) out.push_back({seg.text, richStyleColor(seg.style, base)});
    return out;
}

std::vector<TextSeg> parseRichText(std::string_view text, const ImVec4& base, std::string* error) {
    std::string localError;
    std::string* target = error != nullptr ? error : &localError;
    std::vector<TextSeg> segs = colorizeSegments(lw::parseRichText(text, target), base);
    // 调用方没接错误通道时，本层负责"告警一次"（drawRichText* 自己传 error，不会重复）。
    if (error == nullptr && !localError.empty() && warnedRichTextProblems().insert(localError).second)
        spdlog::warn("text markup: {}", localError);
    return segs;
}

void drawSegmentedText(const std::vector<TextSeg>& segs) {
    bool first = true;
    for (const auto& seg : segs) {
        if (seg.text.empty()) continue;
        if (!first) ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, seg.color);
        ImGui::TextUnformatted(seg.text.c_str());
        ImGui::PopStyleColor();
        first = false;
    }
}

void drawRichText(std::string_view text, const ImVec4& base) {
    std::string error;
    const std::vector<TextSeg> segs = parseRichText(text, base, &error);
    if (!error.empty() && warnedRichTextProblems().insert(error).second)
        spdlog::warn("text markup: {}", error);
    drawSegmentedText(segs);
}

void drawRichTextWrapped(std::string_view text, const ImVec4& base, float wrapWidth) {
    std::string error;
    const std::vector<TextSeg> segs = parseRichText(text, base, &error);
    if (!error.empty() && warnedRichTextProblems().insert(error).second)
        spdlog::warn("text markup: {}", error);
    if (wrapWidth <= 0.0f) wrapWidth = ImGui::GetContentRegionAvail().x;
    std::vector<TextSeg> line;
    std::string lineText;
    const auto flushLine = [&] {
        if (!line.empty()) drawSegmentedText(line);
        line.clear();
        lineText.clear();
    };
    for (const auto& seg : segs) {
        for (size_t pos = 0; pos < seg.text.size();) {
            const size_t length = utf8CharLength(seg.text, pos);
            const std::string unit = seg.text.substr(pos, length);
            if (!line.empty() && ImGui::CalcTextSize((lineText + unit).c_str()).x > wrapWidth)
                flushLine();
            if (!line.empty() && sameColor(line.back().color, seg.color)) line.back().text += unit;
            else line.push_back({unit, seg.color});
            lineText += unit;
            pos += length;
        }
    }
    flushLine();
}

void drawTextWithHighlight(const std::string& text, const std::string& token,
                           const ImVec4& highlight, const ImVec4& base) {
    const std::size_t pos = token.empty() ? std::string::npos : text.find(token);
    if (pos == std::string::npos) {
        drawSegmentedText({{text, base}});
        return;
    }
    std::vector<TextSeg> segs;
    if (pos > 0) segs.push_back({text.substr(0, pos), base});
    segs.push_back({text.substr(pos, token.size()), highlight});
    if (pos + token.size() < text.size())
        segs.push_back({text.substr(pos + token.size()), base});
    drawSegmentedText(segs);
}

void drawFactionName(const Config::Faction& faction) {
    if (faction.name.empty()) {
        ImGui::TextUnformatted("?");
        return;
    }
    drawSegmentedText(factionNameSegments(faction));
}

void drawFactionName(const Simulation& sim, int factionId) {
    if (factionId < 0 || factionId >= sim.factionCount()) {
        ImGui::TextUnformatted("?");
        return;
    }
    drawFactionName(sim.config().factions[static_cast<size_t>(factionId)]);
}

bool factionNameSelectable(const Config::Faction& faction, bool selected, const char* id) {
    const ImVec2 textPos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = ImGui::GetTextLineHeight();
    if (selected) {
        ImGui::GetWindowDrawList()->AddRectFilled(
            textPos, ImVec2(textPos.x + width, textPos.y + height),
            ImGui::GetColorU32(ImGuiCol_Header));
    }
    drawFactionName(faction);
    ImGui::SetCursorScreenPos(textPos);
    return ImGui::InvisibleButton(id, ImVec2(width, height));
}

}  // namespace lw::ui
