#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <imgui.h>

#include "core/Config.h"
#include "ui/UiText.h"

namespace lw::ui {

// Shared free-mode/scenario-editor controls. Keep these header-only so every executable
// that owns its own source list can reuse them without a later CMake dependency.
struct AddFactionPickerState {
    int selectedId = 0;
    int aiId = 0;
    std::array<char, 32> idInput{};
    std::string error;
};

struct AddFactionPickerResult {
    int factionId = 0;
    int aiId = 0;
};

inline bool factionAlreadySelected(const std::vector<int>& selectedIds, int factionId) {
    return std::find(selectedIds.begin(), selectedIds.end(), factionId) != selectedIds.end();
}

inline std::string_view trimAsciiWhitespace(std::string_view value) {
    while (!value.empty()
           && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
        value.remove_prefix(1);
    }
    while (!value.empty()
           && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.remove_suffix(1);
    }
    return value;
}

inline std::optional<int> parseFactionId(
    const Config& config, std::string_view input, const std::vector<int>& selectedIds,
    std::string* error, int minimumFactionId = 1) {
    const std::string_view text = trimAsciiWhitespace(input);
    if (text.empty()) {
        if (error) *error = "请输入整数势力 ID";
        return std::nullopt;
    }

    int factionId = 0;
    const auto [end, result] =
        std::from_chars(text.data(), text.data() + text.size(), factionId);
    if (result == std::errc::result_out_of_range) {
        if (error) *error = "势力 ID 超出整数范围";
        return std::nullopt;
    }
    if (result != std::errc{} || end != text.data() + text.size()) {
        if (error) *error = "势力 ID 必须是整数";
        return std::nullopt;
    }

    const int maximum = static_cast<int>(config.factions.size()) - 1;
    const int minimum = std::max(1, minimumFactionId);
    if (factionId == 0) {
        if (error) *error = "势力 ID 0 是中立，未分配领土固定使用该势力";
        return std::nullopt;
    }
    if (factionId < minimum || factionId > maximum) {
        if (error) {
            *error = maximum > 0
                         ? "势力 ID 必须在 " + std::to_string(minimum) + " 到 "
                               + std::to_string(maximum) + " 之间"
                         : "势力库中还没有可参战的势力";
        }
        return std::nullopt;
    }
    if (factionAlreadySelected(selectedIds, factionId)) {
        if (error) *error = "势力 ID " + std::to_string(factionId) + " 已在参战势力中";
        return std::nullopt;
    }
    return factionId;
}

inline void drawFactionPickerDetails(const Config& config, int factionId) {
    if (factionId <= 0 || factionId >= static_cast<int>(config.factions.size())) return;
    const Config::Faction& faction = config.factions[static_cast<std::size_t>(factionId)];
    ImGui::PushID(factionId);
    const std::array<int, 3> color = faction.color;
    ImGui::ColorButton(
        "##faction-color",
        ImVec4(color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, 1.0f),
        ImGuiColorEditFlags_NoTooltip, ImVec2(18.0f, 18.0f));
    ImGui::SameLine();
    drawFactionName(faction);
    ImGui::SameLine();
    ImGui::Text("ID %d", factionId);
    if (!faction.description.empty()) ImGui::TextWrapped("%s", faction.description.c_str());
    ImGui::PopID();
}

// Caller opens popupId before calling. Returns true exactly once when a faction is confirmed.
inline bool drawAddFactionPopup(const Config& config, const char* popupId,
                                const std::vector<int>& selectedIds, bool allowAi,
                                AddFactionPickerState& state,
                                AddFactionPickerResult* confirmed,
                                int minimumFactionId = 1) {
    ImGui::SetNextWindowSize(ImVec2(420.0f, 0.0f), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup(popupId)) return false;

    const int maximum = static_cast<int>(config.factions.size()) - 1;
    const int minimum = std::max(1, minimumFactionId);
    const auto available = [&](int factionId) {
        return factionId >= minimum && factionId <= maximum
               && !factionAlreadySelected(selectedIds, factionId);
    };
    if (!available(state.selectedId)) {
        state.selectedId = 0;
        for (int factionId = minimum; factionId <= maximum; ++factionId) {
            if (available(factionId)) {
                state.selectedId = factionId;
                break;
            }
        }
    }

    bool accepted = false;
    const auto accept = [&](int factionId) {
        if (!available(factionId)) return;
        if (confirmed) {
            confirmed->factionId = factionId;
            confirmed->aiId = state.aiId;
        }
        state.error.clear();
        accepted = true;
        ImGui::CloseCurrentPopup();
    };

    ImGui::TextUnformatted("势力库");
    if (ImGui::BeginChild("##available-factions", ImVec2(0.0f, 150.0f), true)) {
        bool hasAvailable = false;
        if (ImGui::BeginTable("##available-factions-grid", 2,
                              ImGuiTableFlags_SizingStretchSame |
                                  ImGuiTableFlags_BordersInnerV)) {
            for (int factionId = minimum; factionId <= maximum; ++factionId) {
                if (!available(factionId)) continue;
                hasAvailable = true;
                ImGui::TableNextColumn();
                ImGui::PushID(factionId);
                if (factionNameSelectable(
                        config.factions[static_cast<std::size_t>(factionId)],
                        factionId == state.selectedId, "##pick-faction")) {
                    state.selectedId = factionId;
                    state.error.clear();
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        if (!hasAvailable) ImGui::TextUnformatted("没有可添加的势力");
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::TextUnformatted("势力详情");
    if (ImGui::BeginChild("##faction-detail", ImVec2(0.0f, 80.0f), false)) {
        drawFactionPickerDetails(config, state.selectedId);
    }
    ImGui::EndChild();

    if (allowAi) {
        const char* aiItems[] = {"默认AI", "玩家"};
        ImGui::SetNextItemWidth(130.0f);
        ImGui::Combo("AI", &state.aiId, aiItems, 2);
    }

    const float actionWidth =
        (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    ImGui::BeginDisabled(state.selectedId <= 0);
    if (ImGui::Button("添加所选势力", ImVec2(actionWidth, 0.0f)))
        accept(state.selectedId);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("取消", ImVec2(actionWidth, 0.0f))) ImGui::CloseCurrentPopup();

    ImGui::Separator();
    ImGui::TextUnformatted("直接输入整数 ID");
    ImGui::SetNextItemWidth(180.0f);
    bool submitId = ImGui::InputText(
        "##faction-id", state.idInput.data(), state.idInput.size(),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsDecimal);
    if (ImGui::IsItemEdited()) state.error.clear();
    ImGui::SameLine();
    submitId = ImGui::Button("按 ID 添加") || submitId;
    if (submitId) {
        const std::optional<int> factionId = parseFactionId(
            config, std::string_view(state.idInput.data()), selectedIds, &state.error,
            minimum);
        if (factionId) accept(*factionId);
    }

    if (!state.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.32f, 1.0f));
        ImGui::TextWrapped("%s", state.error.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::EndPopup();
    return accepted;
}

using AllianceCommit = std::function<bool(const std::vector<std::vector<int>>&)>;

inline bool inAlliance(const std::vector<std::vector<int>>& groups, int factionId) {
    return std::any_of(groups.begin(), groups.end(), [&](const std::vector<int>& group) {
        return std::find(group.begin(), group.end(), factionId) != group.end();
    });
}

// Draws one alliance row per group. Every button commits one complete group snapshot.
// Empty groups are removed before commit so the editor cannot persist a meaningless row.
inline void drawAllianceEditor(const Config& config, const char* scopeId,
                               const std::vector<int>& participants,
                               const std::vector<std::vector<int>>& groups,
                               const AllianceCommit& commit, std::string* error) {
    ImGui::PushID(scopeId);
    std::vector<std::vector<int>> working = groups;
    std::erase_if(working, [](const std::vector<int>& group) {
        return group.empty();
    });
    bool changed = false;

    const auto commitWorking = [&]() {
        std::erase_if(working, [](const std::vector<int>& group) {
            return group.empty();
        });
        if (commit(working)) {
            if (error) error->clear();
        } else if (error) {
            *error = "联盟修改被拒绝";
        }
        changed = false;
    };

    ImGui::BeginChild("##alliance-list", ImVec2(0.0f, 145.0f), true);
    for (int groupIndex = 0; groupIndex < static_cast<int>(working.size()); ++groupIndex) {
        ImGui::PushID(groupIndex);
        std::vector<int>& group = working[static_cast<std::size_t>(groupIndex)];
        ImGui::Text("联盟 %d", groupIndex + 1);
        ImGui::SameLine();
        for (int memberIndex = 0; memberIndex < static_cast<int>(group.size()); ++memberIndex) {
            const int factionId = group[static_cast<std::size_t>(memberIndex)];
            ImGui::PushID(memberIndex);
            if (factionId > 0 && factionId < static_cast<int>(config.factions.size())) {
                drawFactionName(config.factions[static_cast<std::size_t>(factionId)]);
            } else {
                ImGui::Text("ID %d", factionId);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("×##remove-member")) {
                group.erase(group.begin() + memberIndex);
                changed = true;
                ImGui::PopID();
                --memberIndex;
                continue;
            }
            ImGui::PopID();
            ImGui::SameLine();
        }

        if (ImGui::Button("添加成员")) ImGui::OpenPopup("##pick-alliance-member");
        if (ImGui::BeginPopup("##pick-alliance-member")) {
            bool hasAvailable = false;
            for (int factionId : participants) {
                if (factionId <= 0
                    || factionId >= static_cast<int>(config.factions.size())
                    || inAlliance(working, factionId))
                    continue;
                hasAvailable = true;
                ImGui::PushID(factionId);
                if (factionNameSelectable(
                        config.factions[static_cast<std::size_t>(factionId)], false,
                        "##pick-ally")) {
                    group.push_back(factionId);
                    changed = true;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
            }
            if (!hasAvailable) ImGui::TextUnformatted("没有已参战且未入盟的势力");
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("删除联盟")) {
            working.erase(working.begin() + groupIndex);
            changed = true;
            ImGui::PopID();
            --groupIndex;
            continue;
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    if (ImGui::Button("新建联盟", ImVec2(-1.0f, 0.0f)))
        ImGui::OpenPopup("##pick-new-alliance-member");
    if (ImGui::BeginPopup("##pick-new-alliance-member")) {
        bool hasAvailable = false;
        for (int factionId : participants) {
            if (factionId <= 0
                || factionId >= static_cast<int>(config.factions.size())
                || inAlliance(working, factionId))
                continue;
            hasAvailable = true;
            ImGui::PushID(factionId);
            if (factionNameSelectable(
                    config.factions[static_cast<std::size_t>(factionId)], false,
                    "##pick-new-ally")) {
                working.push_back({factionId});
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        if (!hasAvailable) ImGui::TextUnformatted("没有已参战且未入盟的势力");
        ImGui::EndPopup();
    }

    if (changed) commitWorking();
    ImGui::PopID();
}

}  // namespace lw::ui
