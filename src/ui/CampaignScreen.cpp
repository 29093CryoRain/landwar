#include "ui/CampaignScreen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL_image.h>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include "core/Paths.h"
#include "render/MapPreview.h"
#include "ui/UiScale.h"
#include "ui/UiText.h"
#include "world/Map.h"

namespace lw::ui {
namespace {

constexpr float kDetailWidth = 330.0f;
constexpr float kNodeWidth = 136.0f;
constexpr float kNodeHeight = 64.0f;
constexpr float kLayerGap = 58.0f;
constexpr float kRowGap = 24.0f;
constexpr float kCanvasPad = 42.0f;
constexpr float kNodeTitleScale = 1.4f;
constexpr int kDefaultPreviewWidth = 320;

std::string text(const Config& config, const char* key) { return uiText(config, key); }

void CampaignScreenState_releaseTextures(CampaignScreenState& state) {
    for (CampaignScreenState::TextureEntry& entry : state.textures) {
        if (entry.texture != nullptr) SDL_DestroyTexture(entry.texture);
    }
    state.textures.clear();
}

CampaignScreenState::TextureEntry* findTextureEntry(CampaignScreenState& state,
                                                    const std::string& key) {
    const auto found = std::find_if(
        state.textures.begin(), state.textures.end(),
        [&](const CampaignScreenState::TextureEntry& entry) { return entry.key == key; });
    return found == state.textures.end() ? nullptr : &*found;
}

CampaignScreenState::TextureEntry* storeTexture(CampaignScreenState& state,
                                                const std::string& key,
                                                SDL_Texture* texture) {
    CampaignScreenState::TextureEntry entry;
    entry.key = key;
    entry.texture = texture;
    if (texture == nullptr) {
        entry.failed = true;
    } else {
        Uint32 format = 0;
        int access = 0;
        if (SDL_QueryTexture(texture, &format, &access, &entry.width, &entry.height) != 0) {
            entry.width = 1;
            entry.height = 1;
        }
    }
    state.textures.push_back(std::move(entry));
    return &state.textures.back();
}

CampaignScreenState::TextureEntry* getCoverTexture(CampaignScreenState& state,
                                                   SDL_Renderer* renderer,
                                                   const CampaignLevel& level) {
    if (renderer == nullptr || level.cover.empty()) return nullptr;
    const std::string key = "cover:" + level.cover;
    if (CampaignScreenState::TextureEntry* cached = findTextureEntry(state, key)) return cached;

    const std::string path = std::string(kAssetDataDir) + "/" + level.cover;
    SDL_Texture* texture = IMG_LoadTexture(renderer, path.c_str());
    if (texture == nullptr) {
        spdlog::error("campaign cover '{}' could not be loaded: {}", path, IMG_GetError());
    }
    return storeTexture(state, key, texture);
}

CampaignScreenState::TextureEntry* getDefaultPreviewTexture(
    CampaignScreenState& state, SDL_Renderer* renderer, const CampaignLevelContent& content,
    const Config& config) {
    if (renderer == nullptr) return nullptr;
    const std::string key = "map-preview:" + content.level.id + ":" + content.scenario.path;
    if (CampaignScreenState::TextureEntry* cached = findTextureEntry(state, key)) return cached;

    const ScenarioDefinition& scenario = content.scenario;
    Map map;
    map.configureCanonical(scenario.mapDefinition.tiling, scenario.mapDefinition.cols,
                           scenario.mapDefinition.rows);
    map.setCityConfig(config.city);
    std::string error;
    if (!map.loadFromDefinition(scenario.mapDefinition, &error)) {
        spdlog::error("campaign preview '{}' map load failed: {}", content.level.id, error);
        return storeTexture(state, key, nullptr);
    }

    // 局势未列出的陆地格归 0 号势力；MapPreview 以 config.factionTileColor(0) 为默认底色，
    // 这里只覆盖实际参战领土。
    render::PreviewCellColors cellColors(
        static_cast<std::size_t>(map.cellCount()), std::array<Uint8, 4>{0, 0, 0, 0});
    for (const ScenarioFaction& faction : scenario.factions) {
        if (faction.id < 0 || faction.id >= static_cast<int>(config.factions.size())) continue;
        const auto rgb = config.factionTileColor(faction.id);
        for (int cell : faction.cells) {
            if (cell < 0 || cell >= map.cellCount()) continue;
            cellColors[static_cast<std::size_t>(cell)] = {
                static_cast<Uint8>(rgb[0]), static_cast<Uint8>(rgb[1]),
                static_cast<Uint8>(rgb[2]), 255};
        }
    }

    SDL_Texture* texture = render::renderMapPreview(
        renderer, map, kDefaultPreviewWidth, config, config.render.river, &cellColors);
    return storeTexture(state, key, texture);
}

int slotsPerColumn(float height, float uiScale) {
    const float row = scaled(kNodeHeight + kRowGap, uiScale);
    return std::max(1, static_cast<int>(std::floor(
                           (height - scaled(kCanvasPad * 2.0f, uiScale)) / row)));
}

ImU32 statusColor(const CampaignLevelContent& content, const CampaignProgressView& progress) {
    if (!content.valid()) return IM_COL32(139, 54, 54, 255);
    if (progress.isCompleted(content.level.id)) return IM_COL32(53, 132, 82, 255);
    if (progress.isUnlocked(content)) return IM_COL32(61, 102, 153, 255);
    return IM_COL32(80, 80, 86, 255);
}

std::string statusText(const CampaignLevelContent& content,
                       const CampaignProgressView& progress, const Config& config) {
    if (!content.valid()) return text(config, "ui.campaign_status_error.text");
    if (progress.isCompleted(content.level.id))
        return text(config, "ui.campaign_status_completed.text");
    if (progress.isUnlocked(content)) return text(config, "ui.campaign_status_unlocked.text");
    return text(config, "ui.campaign_status_locked.text");
}

std::string objectiveText(const Config& config, CampaignObjectiveType type) {
    switch (type) {
        case CampaignObjectiveType::Unify:
            return text(config, "ui.campaign_objective_unify.text");
        case CampaignObjectiveType::Survive:
            return text(config, "ui.campaign_objective_survive.text");
        case CampaignObjectiveType::Eliminate:
            return text(config, "ui.campaign_objective_eliminate.text");
        case CampaignObjectiveType::Rescue:
            return text(config, "ui.campaign_objective_rescue.text");
        case CampaignObjectiveType::CaptureCity:
            return text(config, "ui.campaign_objective_capture_city.text");
    }
    return {};
}

std::string factionName(const Config& config, int factionId) {
    if (factionId > 0 && factionId < static_cast<int>(config.factions.size()))
        return config.factions[static_cast<std::size_t>(factionId)].name;
    return std::to_string(factionId);
}

std::string firstUnlockedId(const CampaignLibrary& library,
                            const CampaignProgressView& progress) {
    for (const std::vector<std::string>& layer : library.layoutLayers()) {
        for (const std::string& id : layer) {
            const CampaignLevelContent* content = library.find(id);
            if (content != nullptr && progress.isUnlocked(*content)) return id;
        }
    }
    return library.levels().empty() ? std::string() : library.levels().front().level.id;
}

void drawTextureFit(CampaignScreenState::TextureEntry& entry, float maxHeight) {
    if (entry.texture == nullptr || entry.width <= 0 || entry.height <= 0) return;
    const float maxWidth = ImGui::GetContentRegionAvail().x;
    const float aspect = static_cast<float>(entry.width) / static_cast<float>(entry.height);
    float width = maxWidth;
    float height = width / aspect;
    if (height > maxHeight) {
        height = maxHeight;
        width = height * aspect;
    }
    if (width < maxWidth) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (maxWidth - width) * 0.5f);
    ImGui::Image(reinterpret_cast<ImTextureID>(entry.texture), ImVec2(width, height));
}

void drawObjectiveSummary(const CampaignLevelContent& content, const Config& config) {
    const CampaignObjective& objective = content.level.objective;
    ImGui::Text("%s: %s", text(config, "ui.campaign_objective_type.text").c_str(),
                objectiveText(config, objective.type).c_str());
    ImGui::TextWrapped("%s", objective.description.c_str());
    if (objective.timeLimitSeconds) {
        ImGui::Text("%s: %.1f", text(config, "ui.campaign_time_limit.text").c_str(),
                    *objective.timeLimitSeconds);
    }
    if (objective.durationSeconds) {
        ImGui::Text("%s: %.1f", text(config, "ui.campaign_duration.text").c_str(),
                    *objective.durationSeconds);
    }
    if (objective.targetFaction) {
        ImGui::Text("%s: %s", text(config, "ui.campaign_target_faction.text").c_str(),
                    factionName(config, *objective.targetFaction).c_str());
    }
    if (!objective.cityAnchors.empty()) {
        std::ostringstream anchors;
        for (std::size_t i = 0; i < objective.cityAnchors.size(); ++i) {
            if (i > 0) anchors << ", ";
            anchors << objective.cityAnchors[i];
        }
        ImGui::Text("%s: %s", text(config, "ui.campaign_target_city_anchor.text").c_str(),
                    anchors.str().c_str());
    }
}

void drawDetails(CampaignScreenState& state, SDL_Renderer* renderer,
                 const CampaignLibrary& library, const CampaignProgressView& progress,
                 const Config& config, float uiScale, CampaignScreenResult& result) {
    if (state.selectedLevelId.empty() && !library.levels().empty())
        state.selectedLevelId = firstUnlockedId(library, progress);
    const CampaignLevelContent* content = library.find(state.selectedLevelId);
    if (content == nullptr) {
        ImGui::TextDisabled("%s", text(config, "ui.campaign_select_prompt.text").c_str());
        return;
    }

    const CampaignLevel& level = content->level;
    ImGui::TextUnformatted(level.name.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("[%s]", statusText(*content, progress, config).c_str());
    ImGui::Separator();

    const float coverHeight = std::max(scaled(70.0f, uiScale),
                                       std::min(scaled(170.0f, uiScale),
                                                ImGui::GetIO().DisplaySize.y * 0.20f));
    CampaignScreenState::TextureEntry* cover = getCoverTexture(state, renderer, level);
    bool coverFailed = cover != nullptr && cover->failed;
    if (cover != nullptr && cover->texture != nullptr) {
        drawTextureFit(*cover, coverHeight);
    } else {
        CampaignScreenState::TextureEntry* preview =
            getDefaultPreviewTexture(state, renderer, *content, config);
        if (preview != nullptr && preview->texture != nullptr) {
            drawTextureFit(*preview, coverHeight);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled(
                "%s",
                coverFailed
                    ? text(config, "ui.campaign_cover_failed.text").c_str()
                    : text(config, "ui.campaign_cover_fallback.text").c_str());
            ImGui::PopTextWrapPos();
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1.0f), "%s",
                               text(config, "ui.campaign_preview_failed.text").c_str());
        }
    }

    ImGui::Spacing();
    ImGui::TextWrapped("%s", level.description.c_str());
    ImGui::Spacing();
    ImGui::Text("%s: %s", text(config, "ui.campaign_player_faction.text").c_str(),
                factionName(config, kCampaignPlayerFaction).c_str());
    drawObjectiveSummary(*content, config);
    ImGui::Separator();

    ImGui::TextUnformatted(text(config, "ui.campaign_prerequisites.text").c_str());
    if (level.prerequisites.empty()) {
        ImGui::TextDisabled("%s", text(config, "ui.campaign_none.text").c_str());
    } else {
        for (const std::string& prerequisite : level.prerequisites) {
            const CampaignLevelContent* prerequisiteContent = library.find(prerequisite);
            const std::string label =
                prerequisiteContent != nullptr ? prerequisiteContent->level.name : prerequisite;
            const bool done = progress.isCompleted(prerequisite);
            const std::string stateText =
                done ? text(config, "ui.campaign_prerequisite_done.text")
                     : text(config, "ui.campaign_prerequisite_pending.text");
            ImGui::BulletText("%s [%s] %s", label.c_str(), prerequisite.c_str(),
                              stateText.c_str());
        }
    }

    if (!content->valid()) {
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
        ImGui::TextWrapped("%s", level.loadError.c_str());
        ImGui::PopStyleColor();
    }
    const auto startError = state.startErrors.find(level.id);
    if (startError != state.startErrors.end()) {
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
        ImGui::TextWrapped("%s: %s", text(config, "ui.campaign_start_failed.text").c_str(),
                           startError->second.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    ImGui::Separator();
    const bool canStart = library.graphError().empty() && content->valid()
                          && startError == state.startErrors.end()
                          && progress.isUnlocked(*content);
    ImGui::BeginDisabled(!canStart);
    if (ImGui::Button(text(config, "ui.campaign_start_button.text").c_str(),
                      ImVec2(-1.0f, 0.0f))) {
        result.action = CampaignScreenResult::Action::Start;
        result.levelId = level.id;
    }
    ImGui::EndDisabled();
    if (ImGui::Button(text(config, "ui.campaign_back_home.text").c_str(),
                      ImVec2(-1.0f, 0.0f)))
        result.action = CampaignScreenResult::Action::Back;
}

void drawProgressStatus(CampaignScreenState& state, const CampaignProgressView& progress,
                        const CampaignLibrary& library, const Config& config,
                        CampaignScreenResult& result) {
    if (!progress.loadError.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        ImGui::TextWrapped("%s: %s",
                           text(config, "ui.campaign_progress_load_error.text").c_str(),
                           progress.loadError.c_str());
        ImGui::PopStyleColor();
        if (!state.confirmReset) {
            if (ImGui::Button(text(config, "ui.campaign_reset_button.text").c_str()))
                state.confirmReset = true;
        } else {
            ImGui::TextWrapped("%s",
                               text(config, "ui.campaign_reset_confirm.text").c_str());
            if (ImGui::Button(
                    text(config, "ui.campaign_reset_confirm_button.text").c_str())) {
                state.confirmReset = false;
                result.action = CampaignScreenResult::Action::ResetProgress;
            }
            ImGui::SameLine();
            if (ImGui::Button(text(config, "ui.campaign_cancel.text").c_str()))
                state.confirmReset = false;
        }
    }
    if (!progress.contentError.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        ImGui::TextWrapped("%s: %s",
                           text(config, "ui.campaign_content_load_error.text").c_str(),
                           progress.contentError.c_str());
        ImGui::PopStyleColor();
    }
    if (!progress.saveError.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        ImGui::TextWrapped("%s: %s",
                           text(config, "ui.campaign_progress_save_error.text").c_str(),
                           progress.saveError.c_str());
        ImGui::PopStyleColor();
        if (ImGui::Button(text(config, "ui.campaign_retry_save.text").c_str()))
            result.action = CampaignScreenResult::Action::RetrySave;
    }
    if (!library.graphError().empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
        ImGui::TextWrapped("%s: %s", text(config, "ui.campaign_graph_error.text").c_str(),
                           library.graphError().c_str());
        ImGui::PopStyleColor();
    }
}

}  // namespace

void CampaignScreenState::releaseTextures() { CampaignScreenState_releaseTextures(*this); }

CampaignObjectivePanel::CampaignObjectivePanel() {
    state.id = "campaign-objective";
    state.title = "关卡目标";
    state.visible = true;
    state.movable = true;
    state.available = false;
}

void CampaignObjectivePanel::draw(PanelCtx& ctx) {
    const CampaignObjectivePanelView* view = ctx.campaignObjective;
    if (view == nullptr || view->objective == nullptr || ctx.sim == nullptr
        || ctx.requests == nullptr) {
        return;
    }

    const Config& config = ctx.sim->config();
    const CampaignObjective& objective = *view->objective;
    ImGui::TextWrapped("%s", objective.description.c_str());
    if (view->completed) {
        ImGui::TextDisabled("%s", text(config, "ui.campaign_hud_completed.text").c_str());
    } else {
        ImGui::TextDisabled("%s", view->progress.c_str());
    }
    if (view->settled) {
        ImGui::TextDisabled("%s %llu",
                            text(config, "ui.campaign_hud_settled_at.text").c_str(),
                            static_cast<unsigned long long>(view->settledTick));
    }

    if (!view->completed && objective.type == CampaignObjectiveType::CaptureCity
        && !objective.cityAnchors.empty()) {
        ImGui::Spacing();
        if (ImGui::Button(text(config, "ui.campaign_objective_locate.text").c_str(),
                          ImVec2(-1.0f, 0.0f))) {
            ctx.requests->locateCampaignObjective = true;
        }
        const int total = static_cast<int>(objective.cityAnchors.size());
        const int current = std::clamp(view->locateIndex, 0, total - 1) + 1;
        ImGui::TextDisabled("%s %d/%d",
                            text(config, "ui.campaign_objective_locate_position.text").c_str(),
                            current, total);
    }
}

CampaignScreenResult drawCampaignScreen(CampaignScreenState& state, SDL_Renderer* renderer,
                                        const CampaignLibrary& library,
                                        const CampaignProgressView& progress,
                                        const Config& config, float uiScale) {
    CampaignScreenResult result;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(display, ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                                   ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (!ImGui::Begin("###campaign", nullptr, flags)) {
        ImGui::End();
        return result;
    }

    ImGui::TextUnformatted(text(config, "ui.campaign_title.text").c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", text(config, "ui.campaign_drag_hint.text").c_str());
    if (ImGui::Button(text(config, "ui.campaign_back_home.text").c_str()))
        result.action = CampaignScreenResult::Action::Back;
    ImGui::Separator();
    drawProgressStatus(state, progress, library, config, result);

    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float availableHeight = ImGui::GetContentRegionAvail().y;
    const float minGraphHeight = scaled(210.0f, uiScale);
    float equipmentHeight = scaled(78.0f, uiScale);
    if (availableHeight < minGraphHeight + equipmentHeight + spacing) {
        equipmentHeight = std::max(scaled(40.0f, uiScale),
                                   availableHeight - minGraphHeight - spacing);
    }
    equipmentHeight = std::min(equipmentHeight, std::max(0.0f, availableHeight * 0.24f));
    const float rowHeight = std::max(1.0f, availableHeight - equipmentHeight - spacing);

    ImGui::BeginChild("##campaign-row", ImVec2(0.0f, rowHeight), false,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const float rowWidth = ImGui::GetContentRegionAvail().x;
    const float detailMin = std::min(scaled(180.0f, uiScale), rowWidth * 0.45f);
    const float detailMax = std::max(detailMin, rowWidth * 0.46f);
    const float detailWidth =
        std::clamp(scaled(kDetailWidth, uiScale), detailMin, detailMax);
    ImGui::BeginChild("##campaign-left", ImVec2(detailWidth, 0.0f), true);
    drawDetails(state, renderer, library, progress, config, uiScale, result);
    ImGui::EndChild();
    ImGui::SameLine();

    ImGui::BeginChild("##campaign-graph", ImVec2(0.0f, 0.0f), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 area = ImGui::GetContentRegionAvail();
    const ImVec2 canvasMin = ImGui::GetCursorScreenPos();
    const ImVec2 canvasMax(canvasMin.x + area.x, canvasMin.y + area.y);
    const auto layers = library.layoutLayers();
    const int rows = slotsPerColumn(area.y, uiScale);
    std::unordered_map<std::string, ImVec2> positions;
    const float columnStride = scaled(kNodeWidth + kLayerGap, uiScale);
    std::size_t occupiedColumns = 0;
    float contentWidth = area.x;
    for (std::size_t layer = 0; layer < layers.size(); ++layer) {
        const std::size_t columnCount =
            std::max<std::size_t>(1, (layers[layer].size() + static_cast<std::size_t>(rows) - 1)
                                         / static_cast<std::size_t>(rows));
        for (std::size_t item = 0; item < layers[layer].size(); ++item) {
            const std::size_t column = item / static_cast<std::size_t>(rows);
            const std::size_t row = item % static_cast<std::size_t>(rows);
            const float x = scaled(kCanvasPad, uiScale)
                            + static_cast<float>(occupiedColumns + column) * columnStride;
            const float y = scaled(kCanvasPad, uiScale)
                            + static_cast<float>(row) * (kNodeHeight + kRowGap) * uiScale;
            positions[layers[layer][item]] = ImVec2(x, y);
            contentWidth = std::max(contentWidth, x + scaled(kNodeWidth, uiScale)
                                                      + scaled(kCanvasPad, uiScale));
        }
        occupiedColumns += columnCount;
    }
    const float maximumViewX = std::max(0.0f, contentWidth - area.x);
    state.viewX = std::clamp(state.viewX, 0.0, static_cast<double>(maximumViewX));
    ImGui::InvisibleButton("##campaign-canvas", area);
    const bool canvasHovered = ImGui::IsItemHovered();

    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float offsetX = static_cast<float>(state.viewX);
    const auto screenPoint = [&](const ImVec2& local) {
        return ImVec2(canvasMin.x + local.x - offsetX, canvasMin.y + local.y);
    };
    draw->PushClipRect(canvasMin, canvasMax, true);
    for (const CampaignLevelContent& content : library.levels()) {
        const auto endIt = positions.find(content.level.id);
        if (endIt == positions.end()) continue;
        const ImVec2 end = endIt->second;
        for (const std::string& prerequisite : content.level.prerequisites) {
            const auto beginIt = positions.find(prerequisite);
            if (beginIt == positions.end()) continue;
            const ImVec2 begin = screenPoint(beginIt->second);
            const ImVec2 target = screenPoint(end);
            const float x1 = begin.x + scaled(kNodeWidth, uiScale);
            const float y1 = begin.y + scaled(kNodeHeight * 0.5f, uiScale);
            const float x2 = target.x;
            const float y2 = target.y + scaled(kNodeHeight * 0.5f, uiScale);
            const float mid = (x1 + x2) * 0.5f;
            draw->AddBezierCubic(ImVec2(x1, y1), ImVec2(mid, y1), ImVec2(mid, y2),
                                 ImVec2(x2, y2), IM_COL32(155, 166, 180, 255),
                                 scaled(2.0f, uiScale));
        }
    }

    bool hoveredNode = false;
    std::string hoveredId;
    const ImGuiIO& io = ImGui::GetIO();
    const bool mouseInCanvas =
        io.MousePos.x >= canvasMin.x && io.MousePos.x <= canvasMax.x
        && io.MousePos.y >= canvasMin.y && io.MousePos.y <= canvasMax.y;
    for (const CampaignLevelContent& content : library.levels()) {
        const auto position = positions.find(content.level.id);
        if (position == positions.end()) continue;
        const ImVec2 minimum = screenPoint(position->second);
        const ImVec2 maximum(minimum.x + scaled(kNodeWidth, uiScale),
                             minimum.y + scaled(kNodeHeight, uiScale));
        const bool hovered = mouseInCanvas && ImGui::IsMouseHoveringRect(minimum, maximum);
        if (hovered) {
            hoveredNode = true;
            hoveredId = content.level.id;
        }
        const bool completed = progress.isCompleted(content.level.id);
        ImU32 fill = statusColor(content, progress);
        if (!completed && (hovered || state.selectedLevelId == content.level.id)) {
            fill = content.valid() ? IM_COL32(76, 128, 190, 255) : IM_COL32(130, 52, 52, 255);
        } else if (completed && (hovered || state.selectedLevelId == content.level.id)) {
            fill = IM_COL32(69, 158, 100, 255);
        }
        draw->AddRectFilled(minimum, maximum, fill, scaled(10.0f, uiScale));
        const ImU32 outline =
            state.selectedLevelId == content.level.id
                ? IM_COL32(230, 242, 255, 255)
                : (hovered && completed ? IM_COL32(192, 235, 207, 255)
                                        : IM_COL32(35, 38, 45, 255));
        draw->AddRect(minimum, maximum,
                      outline,
                      scaled(10.0f, uiScale), 0, scaled(2.0f, uiScale));
        const float textPadding = scaled(12.0f, uiScale);
        const float textX = minimum.x + textPadding;
        const ImVec4 textClip(textX, minimum.y, maximum.x - textPadding, maximum.y);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * kNodeTitleScale,
                      ImVec2(textX, minimum.y + scaled(9.0f, uiScale)),
                      IM_COL32(248, 248, 248, 255), content.level.name.c_str(),
                      nullptr, 0.0f, &textClip);
        const std::string status = statusText(content, progress, config);
        draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(),
                      ImVec2(textX, minimum.y + scaled(38.0f, uiScale)),
                      IM_COL32(216, 220, 228, 255), status.c_str(), nullptr, 0.0f, &textClip);
        if (hovered)
            ImGui::SetTooltip("%s\n%s", content.level.name.c_str(),
                              content.level.description.c_str());
    }
    draw->PopClipRect();

    if (hoveredNode) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && canvasHovered) {
        state.pressedLevelId = hoveredNode ? hoveredId : std::string{};
        state.dragging = true;
        state.dragged = false;
        state.pressMouseX = io.MousePos.x;
        state.pressMouseY = io.MousePos.y;
    }
    if (state.dragging && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (std::hypot(io.MousePos.x - state.pressMouseX, io.MousePos.y - state.pressMouseY)
            > ImGui::GetIO().MouseDragThreshold) {
            state.dragged = true;
        }
        if (state.dragged && io.MouseDelta.x != 0.0f) {
            state.viewX = std::clamp(state.viewX - static_cast<double>(io.MouseDelta.x), 0.0,
                                     static_cast<double>(maximumViewX));
        }
    }
    if (state.dragging && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (!state.dragged && !state.pressedLevelId.empty())
            state.selectedLevelId = state.pressedLevelId;
        state.pressedLevelId.clear();
        state.dragging = false;
        state.dragged = false;
    }

    ImGui::EndChild();
    ImGui::EndChild();

    ImGui::BeginChild("##campaign-equipment", ImVec2(0.0f, equipmentHeight), true);
    ImGui::TextUnformatted(text(config, "ui.campaign_equipment_title.text").c_str());
    ImGui::TextDisabled("%s", text(config, "ui.campaign_equipment_hint.text").c_str());
    ImGui::EndChild();
    ImGui::End();
    return result;
}

}  // namespace lw::ui
