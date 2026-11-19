#pragma once

#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

#include <SDL.h>

#include "campaign/Campaign.h"
#include "ui/panels/Panel.h"

namespace lw::ui {

struct CampaignScreenState {
    struct TextureEntry {
        std::string key;
        SDL_Texture* texture = nullptr;
        int width = 0;
        int height = 0;
        bool failed = false;
    };

    CampaignScreenState() = default;
    CampaignScreenState(const CampaignScreenState&) = delete;
    CampaignScreenState& operator=(const CampaignScreenState&) = delete;
    ~CampaignScreenState() { releaseTextures(); }

    void releaseTextures();

    std::string selectedLevelId;
    double viewX = 0.0;
    std::string pressedLevelId;
    bool dragging = false;
    bool dragged = false;
    float pressMouseX = 0.0f;
    float pressMouseY = 0.0f;
    bool confirmReset = false;
    std::unordered_map<std::string, std::string> startErrors;
    std::vector<TextureEntry> textures;
};

struct CampaignScreenResult {
    enum class Action { None, Start, Back, ResetProgress, RetrySave };
    Action action = Action::None;
    std::string levelId;
};

struct CampaignProgressView {
    std::vector<std::string> completedLevelIds;
    std::string loadError;
    std::string contentError;
    std::string saveError;

    bool isCompleted(const std::string& levelId) const {
        return std::find(completedLevelIds.begin(), completedLevelIds.end(), levelId)
               != completedLevelIds.end();
    }

    bool isUnlocked(const CampaignLevelContent& content) const {
        return std::all_of(content.level.prerequisites.begin(),
                           content.level.prerequisites.end(),
                           [&](const std::string& prerequisite) {
                               return isCompleted(prerequisite);
                           });
    }
};

struct CampaignObjectivePanelView {
    const CampaignObjective* objective = nullptr;
    std::string progress;
    bool completed = false;
    bool settled = false;
    std::uint64_t settledTick = 0;
    int locateIndex = 0;
};

class CampaignObjectivePanel final : public Panel {
public:
    CampaignObjectivePanel();
    const std::string& id() const override { return state.id; }
    void draw(PanelCtx& ctx) override;
};

CampaignScreenResult drawCampaignScreen(CampaignScreenState& state, SDL_Renderer* renderer,
                                        const CampaignLibrary& library,
                                        const CampaignProgressView& progress,
                                        const Config& config,
                                        float uiScale);

}  // namespace lw::ui
