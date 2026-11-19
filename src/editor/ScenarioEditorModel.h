#pragma once

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "campaign/Campaign.h"
#include "core/Config.h"
#include "world/MapDefinition.h"

namespace lw {
class Map;
}

namespace lw::editor {

// Editing model for initial situations. The base map is immutable. Every operation is one
// undoable unit; assigning any city base cell assigns the whole city to that faction.
class ScenarioEditorModel {
public:
    bool createFromMap(const std::string& mapPath, const Config& config,
                       std::string* error = nullptr);
    bool load(const std::string& scenarioPath, const Config& config,
              std::string* error = nullptr);
    bool rebindMap(const std::string& mapPath, const Config& config,
                   std::string* error = nullptr);
    bool review(const Config& config, std::string* error = nullptr);
    bool save(const std::string& scenarioPath, const Config& config,
              std::string* error = nullptr);

    const MapDefinition& mapDefinition() const { return mapDefinition_; }
    const ScenarioDefinition& scenario() const { return scenario_; }
    const std::string& sourcePath() const { return sourcePath_; }
    const std::string& sourceError() const { return sourceError_; }
    const ScenarioEditValidation& validation() const { return validation_; }
    // Set when save rejects a changed base-map fingerprint. Callers must use this state rather
    // than matching user-facing error text to decide whether to show the rebind confirmation.
    bool requiresMapRebind() const { return requiresMapRebind_; }
    int cellCount() const { return static_cast<int>(mapDefinition_.terrain.size()); }
    int ownerAt(int cell) const;
    bool cityExistsAt(int cell) const;
    bool cityFullyOwnedBy(int factionId, int cell) const;
    int cityOwnerAt(int cell) const;
    bool fingerprintMismatch(std::string* expected = nullptr,
                             std::string* current = nullptr) const;

    bool addFaction(int factionId);
    bool removeFaction(int factionId);
    ScenarioFaction* faction(int factionId);
    const ScenarioFaction* faction(int factionId) const;
    void setEconomy(int factionId, std::optional<double> value);
    void setTechPoints(int factionId, std::optional<double> value);
    void setTechLevel(int factionId, const std::string& techId, int level);

    bool paintTerritory(int factionId, int cell, std::string* error = nullptr);
    bool eraseTerritory(int cell);
    bool setCapital(int factionId, int cell, std::string* error = nullptr);
    bool addUnit(int factionId, int type, int cell, std::optional<double> facingRad = std::nullopt,
                 std::string* error = nullptr);
    bool removeUnit(int index);
    bool removeUnitAt(int cell);
    bool updateUnit(int index, int factionId, int type, int cell,
                    std::optional<double> facingRad, std::string* error = nullptr);
    bool setAllianceGroups(std::vector<std::vector<int>> groups);

    // A drag stroke is one undo step. Nested batches are not supported.
    bool beginBatch();
    bool endBatch();
    bool batchActive() const { return batchActive_; }
    bool undo();
    bool canUndo() const { return !undo_.empty(); }
    void clearUndo();

private:
    struct SnapshotState {
        ScenarioDefinition scenario;
    };

    void beginOperation();
    bool validParticipant(int factionId) const;
    bool loadRuntimeMap(Map& map, std::string* error) const;
    std::optional<std::vector<int>> cityCellsAt(int cell) const;
    void reconcileCapitals();

    Config config_;
    MapDefinition mapDefinition_;
    ScenarioDefinition scenario_;
    std::string sourcePath_;
    std::string sourceError_;
    ScenarioEditValidation validation_;
    bool requiresMapRebind_ = false;
    std::vector<SnapshotState> undo_;
    bool batchActive_ = false;
    bool batchChanged_ = false;
};

}  // namespace lw::editor
