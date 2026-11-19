#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/Config.h"
#include "core/Paths.h"
#include "world/MapDefinition.h"

namespace lw {

class Simulation;

enum class CampaignObjectiveType {
    Unify,
    Survive,
    Eliminate,
    Rescue,
    CaptureCity,
};

const char* objectiveTypeName(CampaignObjectiveType type);
bool objectiveTypeFromName(const std::string& name, CampaignObjectiveType& out);

struct CampaignObjective {
    CampaignObjectiveType type = CampaignObjectiveType::CaptureCity;
    std::string description;
    std::optional<double> durationSeconds;
    std::optional<double> timeLimitSeconds;
    std::optional<int> targetFaction;
    std::vector<int> cityAnchors;
    std::uint64_t durationTicks = 0;
    std::uint64_t timeLimitTicks = 0;
};

struct ScenarioFaction {
    int id = 0;
    int capitalAnchor = -1;
    std::optional<double> economy;
    std::optional<double> techPoints;
    std::vector<std::pair<std::string, int>> techLevels;
    std::vector<int> cells;
};

struct ScenarioUnit {
    int faction = 0;
    int type = -1;
    int cell = -1;
    std::optional<double> facingRad;
};

struct ScenarioDefinition {
    std::string path;
    std::string mapPath;
    std::string mapFingerprint;
    MapDefinition mapDefinition;
    std::vector<ScenarioFaction> factions;
    std::vector<std::vector<int>> alliances;
    std::vector<ScenarioUnit> units;
};

struct CampaignLevel {
    std::string path;
    std::string id;
    std::string name;
    std::string description;
    std::string cover;
    std::string scenarioPath;
    std::uint32_t seed = 0;
    CampaignObjective objective;
    std::vector<std::pair<int, std::vector<int>>> npcTechOrder;
    std::vector<std::string> prerequisites;
    std::string loadError;
};

struct CampaignLevelContent {
    CampaignLevel level;
    ScenarioDefinition scenario;

    bool valid() const { return level.loadError.empty(); }
};

// Non-fatal editor diagnostics from scenario parsing/validation. The stored fingerprint remains
// unchanged so the editor can require an explicit rebind/confirmation before save.
struct ScenarioEditValidation {
    std::string storedMapFingerprint;
    std::string currentMapFingerprint;
    bool fingerprintMismatch = false;
    std::vector<std::string> warnings;
};

class CampaignLibrary {
public:
    bool load(const Config& config, const std::string& levelDirectory = kLevelDataDir,
              const std::string& scenarioDirectory = kScenarioDataDir,
              const std::string& mapDirectory = kMapDataDir,
              std::string* error = nullptr);
    bool loadFromFiles(const Config& config, const std::vector<std::string>& levelFiles,
                       const std::string& scenarioDirectory = kScenarioDataDir,
                       const std::string& mapDirectory = kMapDataDir,
                       std::string* error = nullptr);

    const std::vector<CampaignLevelContent>& levels() const { return levels_; }
    const std::string& graphError() const { return graphError_; }
    const CampaignLevelContent* find(const std::string& id) const;
    CampaignLevelContent* find(const std::string& id);
    std::vector<std::vector<std::string>> layoutLayers() const;

private:
    void validateGraph();

    std::vector<CampaignLevelContent> levels_;
    std::string graphError_;
};

std::string computeMapFingerprint(const MapDefinition& definition, const Config& config,
                                  std::string* error = nullptr);

bool loadScenario(const std::string& path, const Config& config, ScenarioDefinition& out,
                  std::string* error = nullptr,
                  const std::string& mapDirectory = kMapDataDir);

// Reuses the game parser/validator while collecting semantic diagnostics so the editor can open
// content for review. Format/type/field-shape errors and an unreadable base map remain fatal.
bool loadScenarioForEditing(const std::string& path, const Config& config,
                            ScenarioDefinition& out,
                            ScenarioEditValidation* validation = nullptr,
                            std::string* error = nullptr,
                            const std::string& mapDirectory = kMapDataDir);

// Validates an already parsed/serialized in-memory scenario without temporary files.
// requireCurrentMapFingerprint=true is the editor save gate; false is the review/rebind gate.
bool validateScenarioForEditing(const Config& config, ScenarioDefinition& scenario,
                                bool requireCurrentMapFingerprint,
                                ScenarioEditValidation* validation = nullptr,
                                std::string* error = nullptr);

struct CampaignOutcome {
    enum class Kind { None, Victory, Defeat };
    enum class Reason {
        None,
        PlayerEliminated,
        RescueTargetEliminated,
        ObjectiveCompleted,
        TimeExpired,
    };
    Kind kind = Kind::None;
    std::uint64_t tick = 0;
    std::string reason;  // Display text retained for existing UI callers.
    Reason reasonCode = Reason::None;
};

// Stable machine-readable reason token for headless output and structured consumers.
const char* campaignOutcomeReasonName(CampaignOutcome::Reason reason);

bool buildCampaignSimulation(const CampaignLevelContent& content, const Config& config,
                             Simulation& out,
                             std::string* error = nullptr);

}  // namespace lw
