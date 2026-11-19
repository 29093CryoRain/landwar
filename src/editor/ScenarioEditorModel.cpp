#include "editor/ScenarioEditorModel.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

#include <nlohmann/json.hpp>

#include "core/Paths.h"
#include "world/Map.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cstdio>
#endif

namespace lw::editor {

namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

std::string baseName(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string mapRelativePath(const std::string& path) {
    std::error_code error;
    const fs::path relative =
        fs::relative(fs::absolute(path, error), fs::absolute(kMapDataDir, error), error);
    if (error || relative.empty() || relative.is_absolute()
        || std::any_of(relative.begin(), relative.end(),
                       [](const fs::path& part) { return part == ".."; }))
        return baseName(path);
    return relative.generic_string();
}

void removeCell(ScenarioFaction& faction, int cell) {
    faction.cells.erase(std::remove(faction.cells.begin(), faction.cells.end(), cell),
                        faction.cells.end());
}

bool unitTypeInRange(int type) { return type >= 0 && type < kArmyTypeCount; }

bool writeJsonAtomically(const Json& root, const std::string& path, std::string* error) {
    const std::string temporary = path + ".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output.is_open()) {
            if (error) *error = "无法打开初始局势临时文件: " + temporary;
            return false;
        }
        output << root.dump(2) << '\n';
        output.flush();
        if (!output) {
            if (error) *error = "写入初始局势临时文件失败: " + temporary;
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExA(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (error) *error = "无法替换初始局势文件: " + path;
        return false;
    }
#else
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        if (error) *error = "无法替换初始局势文件: " + path;
        return false;
    }
#endif
    return true;
}

}  // namespace

bool ScenarioEditorModel::createFromMap(const std::string& mapPath, const Config& config,
                                        std::string* error) {
    MapDefinition definition;
    std::string mapError;
    if (!MapDefinition::loadFromFile(mapPath, definition, &mapError)) {
        if (error) *error = "无法载入底图 '" + mapPath + "': " + mapError;
        return false;
    }
    std::string fingerprintError;
    const std::string fingerprint =
        computeMapFingerprint(definition, config, &fingerprintError);
    if (fingerprint.empty()) {
        if (error) *error = "无法计算底图摘要 '" + mapPath + "': " + fingerprintError;
        return false;
    }
    ScenarioDefinition next;
    next.mapPath = mapPath;
    next.mapDefinition = std::move(definition);
    next.mapFingerprint = fingerprint;
    config_ = config;
    mapDefinition_ = next.mapDefinition;
    scenario_ = std::move(next);
    sourcePath_.clear();
    sourceError_.clear();
    validation_ = {};
    requiresMapRebind_ = false;
    undo_.clear();
    return true;
}

bool ScenarioEditorModel::load(const std::string& scenarioPath, const Config& config,
                               std::string* error) {
    sourceError_.clear();
    ScenarioDefinition loaded;
    ScenarioEditValidation validation;
    std::string loadError;
    if (!loadScenarioForEditing(scenarioPath, config, loaded, &validation, &loadError)) {
        sourceError_ = loadError;
        if (error) *error = loadError;
        return false;
    }
    for (const std::string& warning : validation.warnings) {
        if (!sourceError_.empty()) sourceError_ += '\n';
        sourceError_ += warning;
    }
    config_ = config;
    scenario_ = std::move(loaded);
    mapDefinition_ = scenario_.mapDefinition;
    sourcePath_ = scenarioPath;
    validation_ = std::move(validation);
    requiresMapRebind_ = false;
    undo_.clear();
    batchActive_ = false;
    batchChanged_ = false;
    return true;
}

bool ScenarioEditorModel::rebindMap(const std::string& mapPath, const Config& config,
                                    std::string* error) {
    MapDefinition loaded;
    std::string mapError;
    if (!MapDefinition::loadFromFile(mapPath, loaded, &mapError)) {
        if (error) *error = "无法载入底图 '" + mapPath + "': " + mapError;
        return false;
    }
    std::string fingerprintError;
    const std::string fingerprint =
        computeMapFingerprint(loaded, config, &fingerprintError);
    if (fingerprint.empty()) {
        if (error) *error = "无法计算底图摘要 '" + mapPath + "': " + fingerprintError;
        return false;
    }
    ScenarioDefinition next = scenario_;
    next.mapPath = mapPath;
    next.mapDefinition = std::move(loaded);
    next.mapFingerprint = fingerprint;
    config_ = config;
    scenario_ = std::move(next);
    mapDefinition_ = scenario_.mapDefinition;
    requiresMapRebind_ = false;
    // Never remap or discard old indices automatically. The regular save validation
    // reports every stale reference after the author explicitly confirms the rebind.
    sourceError_.clear();
    validation_ = {};
    std::string reviewError;
    if (validateScenarioForEditing(config_, scenario_, false, &validation_,
                                   &reviewError)) {
        for (const std::string& warning : validation_.warnings) {
            if (!sourceError_.empty()) sourceError_ += '\n';
            sourceError_ += warning;
        }
    } else {
        sourceError_ = reviewError;
    }
    undo_.clear();
    batchActive_ = false;
    batchChanged_ = false;
    return true;
}

bool ScenarioEditorModel::review(const Config& config, std::string* error) {
    ScenarioDefinition candidate = scenario_;
    candidate.path = sourcePath_.empty() ? "scenario" : sourcePath_;
    validation_ = {};
    std::string reviewError;
    const bool structural =
        validateScenarioForEditing(config, candidate, false, &validation_, &reviewError);
    sourceError_.clear();
    if (structural) {
        for (const std::string& warning : validation_.warnings) {
            if (!sourceError_.empty()) sourceError_ += '\n';
            sourceError_ += warning;
        }
        if (error) error->clear();
    } else {
        sourceError_ = reviewError;
        if (error) *error = reviewError;
    }
    return structural;
}

bool ScenarioEditorModel::save(const std::string& scenarioPath, const Config& config,
                               std::string* error) {
    requiresMapRebind_ = false;
    std::string fingerprintError;
    const std::string currentFingerprint =
        computeMapFingerprint(mapDefinition_, config, &fingerprintError);
    if (currentFingerprint.empty()) {
        if (error) *error = "无法计算当前底图摘要: " + fingerprintError;
        return false;
    }
    if (scenario_.mapFingerprint != currentFingerprint) {
        requiresMapRebind_ = true;
        if (error) {
            *error = "底图摘要与 mapFingerprint 不一致；请检查旧索引后明确重绑当前底图";
        }
        return false;
    }
    const std::string relativeMapPath = mapRelativePath(scenario_.mapPath);
    MapDefinition referencedMap;
    std::string mapError;
    const std::string referencedPath =
        (fs::path(kMapDataDir) / relativeMapPath).generic_string();
    if (!MapDefinition::loadFromFile(referencedPath, referencedMap, &mapError)) {
        if (error) {
            *error = "初始局势底图必须保存在 " + std::string(kMapDataDir)
                     + " 下: " + mapError;
        }
        return false;
    }
    if (computeMapFingerprint(referencedMap, config, &mapError) != currentFingerprint) {
        if (error) {
            *error = "初始局势的 map 路径未引用当前载入的底图: " + referencedPath;
        }
        return false;
    }
    ScenarioDefinition candidate = scenario_;
    candidate.path = scenarioPath;
    candidate.mapPath = relativeMapPath;
    candidate.mapFingerprint = currentFingerprint;
    candidate.mapDefinition = mapDefinition_;
    // Empty alliance rows have no gameplay meaning. Drop them before validation and
    // serialization so a save can never preserve an editor-only placeholder group.
    std::erase_if(candidate.alliances,
                  [](const std::vector<int>& group) { return group.empty(); });
    std::sort(candidate.factions.begin(), candidate.factions.end(),
              [](const ScenarioFaction& a, const ScenarioFaction& b) { return a.id < b.id; });
    for (ScenarioFaction& faction : candidate.factions) {
        std::sort(faction.cells.begin(), faction.cells.end());
        faction.cells.erase(std::unique(faction.cells.begin(), faction.cells.end()),
                            faction.cells.end());
        std::sort(faction.techLevels.begin(), faction.techLevels.end());
    }
    ScenarioEditValidation validation;
    std::string validationError;
    if (!validateScenarioForEditing(config, candidate, true, &validation,
                                    &validationError)) {
        validation_ = validation;
        sourceError_ = validationError;
        if (error) *error = validationError;
        return false;
    }

    Json root;
    root["format"] = "landwar.scenario";
    root["version"] = 1;
    root["map"] = candidate.mapPath;
    root["mapFingerprint"] = candidate.mapFingerprint;
    root["factions"] = Json::array();
    for (const ScenarioFaction& faction : candidate.factions) {
        Json factionJson = {{"id", faction.id},
                            {"cells", faction.cells},
                            {"capital", faction.capitalAnchor}};
        if (faction.economy) factionJson["economy"] = *faction.economy;
        if (faction.techPoints) factionJson["techPoints"] = *faction.techPoints;
        if (!faction.techLevels.empty()) {
            factionJson["techLevels"] = Json::object();
            for (const auto& [techId, level] : faction.techLevels)
                factionJson["techLevels"][techId] = level;
        }
        root["factions"].push_back(std::move(factionJson));
    }
    root["alliances"] = candidate.alliances;
    root["units"] = Json::array();
    for (const ScenarioUnit& unit : candidate.units) {
        Json unitJson = {{"faction", unit.faction},
                         {"type", armyTypeName(static_cast<ArmyType>(unit.type))},
                         {"cell", unit.cell}};
        if (unit.facingRad) unitJson["facingRad"] = *unit.facingRad;
        root["units"].push_back(std::move(unitJson));
    }
    if (!writeJsonAtomically(root, scenarioPath, error)) return false;
    scenario_.alliances = candidate.alliances;
    sourcePath_ = scenarioPath;
    sourceError_.clear();
    validation_ = std::move(validation);
    return true;
}

void ScenarioEditorModel::beginOperation() {
    if (batchActive_) {
        batchChanged_ = true;
        return;
    }
    undo_.push_back({scenario_});
}

bool ScenarioEditorModel::beginBatch() {
    if (batchActive_) return false;
    undo_.push_back({scenario_});
    batchActive_ = true;
    batchChanged_ = false;
    return true;
}

bool ScenarioEditorModel::endBatch() {
    if (!batchActive_) return false;
    batchActive_ = false;
    if (!batchChanged_) {
        undo_.pop_back();
        return false;
    }
    batchChanged_ = false;
    return true;
}

void ScenarioEditorModel::clearUndo() {
    undo_.clear();
    batchActive_ = false;
    batchChanged_ = false;
}

bool ScenarioEditorModel::validParticipant(int factionId) const {
    return faction(factionId) != nullptr;
}

int ScenarioEditorModel::ownerAt(int cell) const {
    if (cell < 0 || cell >= cellCount()) return 0;
    for (const ScenarioFaction& owner : scenario_.factions) {
        if (std::binary_search(owner.cells.begin(), owner.cells.end(), cell)) return owner.id;
    }
    return 0;
}

bool ScenarioEditorModel::loadRuntimeMap(Map& map, std::string* error) const {
    map.configureCanonical(mapDefinition_.tiling, mapDefinition_.cols, mapDefinition_.rows);
    map.setCityConfig(config_.city);
    return map.loadFromDefinition(mapDefinition_, error);
}

std::optional<std::vector<int>> ScenarioEditorModel::cityCellsAt(int cell) const {
    if (cell < 0 || cell >= cellCount()) return std::nullopt;
    Map map;
    std::string error;
    if (!loadRuntimeMap(map, &error)) return std::nullopt;
    for (const City& city : map.cities()) {
        std::vector<int> cells = map.cityCells(city);
        if (std::find(cells.begin(), cells.end(), cell) != cells.end()) return cells;
    }
    return std::nullopt;
}

bool ScenarioEditorModel::cityExistsAt(int cell) const {
    return cityCellsAt(cell).has_value();
}

bool ScenarioEditorModel::cityFullyOwnedBy(int factionId, int cell) const {
    const auto cells = cityCellsAt(cell);
    if (!cells || !validParticipant(factionId)) return false;
    const ScenarioFaction* value = faction(factionId);
    return std::all_of(cells->begin(), cells->end(), [&](int cityCell) {
        return std::binary_search(value->cells.begin(), value->cells.end(), cityCell);
    });
}

int ScenarioEditorModel::cityOwnerAt(int cell) const {
    const auto cells = cityCellsAt(cell);
    if (!cells) return 0;
    int owner = 0;
    for (int cityCell : *cells) {
        const int value = ownerAt(cityCell);
        if (value == 0) return 0;
        if (owner != 0 && owner != value) return 0;
        owner = value;
    }
    return owner;
}

bool ScenarioEditorModel::fingerprintMismatch(std::string* expected,
                                              std::string* current) const {
    std::string error;
    const std::string fingerprint = computeMapFingerprint(mapDefinition_, config_, &error);
    if (expected) *expected = scenario_.mapFingerprint;
    if (current) *current = fingerprint;
    return !fingerprint.empty() && fingerprint != scenario_.mapFingerprint;
}

ScenarioFaction* ScenarioEditorModel::faction(int factionId) {
    const auto it = std::find_if(scenario_.factions.begin(), scenario_.factions.end(),
                                 [&](const ScenarioFaction& value) {
                                     return value.id == factionId;
                                 });
    return it == scenario_.factions.end() ? nullptr : &*it;
}

const ScenarioFaction* ScenarioEditorModel::faction(int factionId) const {
    const auto it = std::find_if(scenario_.factions.begin(), scenario_.factions.end(),
                                 [&](const ScenarioFaction& value) {
                                     return value.id == factionId;
                                 });
    return it == scenario_.factions.end() ? nullptr : &*it;
}

bool ScenarioEditorModel::addFaction(int factionId) {
    if (factionId <= 0 || factionId >= static_cast<int>(config_.factions.size())
        || faction(factionId) != nullptr)
        return false;
    beginOperation();
    ScenarioFaction value;
    value.id = factionId;
    scenario_.factions.push_back(value);
    std::sort(scenario_.factions.begin(), scenario_.factions.end(),
              [](const ScenarioFaction& a, const ScenarioFaction& b) { return a.id < b.id; });
    return true;
}

bool ScenarioEditorModel::removeFaction(int factionId) {
    if (faction(factionId) == nullptr) return false;
    beginOperation();
    std::erase_if(scenario_.factions, [&](const ScenarioFaction& value) {
        return value.id == factionId;
    });
    std::erase_if(scenario_.units, [&](const ScenarioUnit& value) {
        return value.faction == factionId;
    });
    for (auto& group : scenario_.alliances)
        std::erase(group, factionId);
    std::erase_if(scenario_.alliances,
                  [](const std::vector<int>& group) { return group.empty(); });
    return true;
}

void ScenarioEditorModel::setEconomy(int factionId, std::optional<double> value) {
    if (value && (!std::isfinite(*value) || *value < 0.0)) return;
    if (ScenarioFaction* valueFaction = faction(factionId)) {
        if (valueFaction->economy == value) return;
        beginOperation();
        valueFaction->economy = value;
    }
}

void ScenarioEditorModel::setTechPoints(int factionId, std::optional<double> value) {
    if (value && (!std::isfinite(*value) || *value < 0.0)) return;
    if (ScenarioFaction* valueFaction = faction(factionId)) {
        if (valueFaction->techPoints == value) return;
        beginOperation();
        valueFaction->techPoints = value;
    }
}

void ScenarioEditorModel::setTechLevel(int factionId, const std::string& techId, int level) {
    ScenarioFaction* valueFaction = faction(factionId);
    if (valueFaction == nullptr) return;
    const int techIndex = config_.tech.techIndex(techId);
    if (techIndex < 0
        || level < 0
        || level > static_cast<int>(
            config_.tech.techs[static_cast<std::size_t>(techIndex)].levels.size()))
        return;
    auto it = std::find_if(valueFaction->techLevels.begin(), valueFaction->techLevels.end(),
                           [&](const auto& item) { return item.first == techId; });
    const int current = it == valueFaction->techLevels.end() ? 0 : it->second;
    if (current == level) return;
    beginOperation();
    if (level <= 0) {
        if (it != valueFaction->techLevels.end()) valueFaction->techLevels.erase(it);
    } else if (it == valueFaction->techLevels.end()) {
        valueFaction->techLevels.emplace_back(techId, level);
    } else {
        it->second = level;
    }
}

bool ScenarioEditorModel::paintTerritory(int factionId, int cell, std::string* error) {
    if (!validParticipant(factionId)) {
        if (error) *error = "绘制领土需要选择参战势力";
        return false;
    }
    if (cell < 0 || cell >= cellCount()
        || !isLandTerrain(mapDefinition_.terrain[static_cast<std::size_t>(cell)])) {
        if (error) *error = "领土只能在陆地上绘制";
        return false;
    }
    std::vector<int> affected{cell};
    if (const auto cityCells = cityCellsAt(cell)) affected = *cityCells;
    if (std::all_of(affected.begin(), affected.end(), [&](int target) {
            const ScenarioFaction& owner = *faction(factionId);
            return std::binary_search(owner.cells.begin(), owner.cells.end(), target);
        })) {
        return true;
    }
    beginOperation();
    for (ScenarioFaction& owner : scenario_.factions)
        for (int target : affected) removeCell(owner, target);
    ScenarioFaction& owner = *faction(factionId);
    for (int target : affected) owner.cells.push_back(target);
    std::sort(owner.cells.begin(), owner.cells.end());
    reconcileCapitals();
    return true;
}

bool ScenarioEditorModel::eraseTerritory(int cell) {
    if (cell < 0 || cell >= cellCount()) return false;
    std::vector<int> affected{cell};
    if (const auto cityCells = cityCellsAt(cell)) affected = *cityCells;
    if (std::all_of(affected.begin(), affected.end(),
                    [&](int target) { return ownerAt(target) == 0; }))
        return true;
    beginOperation();
    for (ScenarioFaction& owner : scenario_.factions)
        for (int target : affected) removeCell(owner, target);
    reconcileCapitals();
    return true;
}

bool ScenarioEditorModel::setCapital(int factionId, int cell, std::string* error) {
    ScenarioFaction* valueFaction = faction(factionId);
    if (valueFaction == nullptr) {
        if (error) *error = "设置首都需要选择参战势力";
        return false;
    }
    Map map;
    map.configureCanonical(mapDefinition_.tiling, mapDefinition_.cols, mapDefinition_.rows);
    map.setCityConfig(config_.city);
    std::string mapError;
    if (!map.loadFromDefinition(mapDefinition_, &mapError)) {
        if (error) *error = "无法读取首都所在的底图 '" + scenario_.mapPath + "': " + mapError;
        return false;
    }
    const auto city = std::find_if(
        map.cities().begin(), map.cities().end(),
        [&](const City& value) {
            const std::vector<int> cells = map.cityCells(value);
            return std::find(cells.begin(), cells.end(), cell) != cells.end();
        });
    if (city == map.cities().end()) {
        if (error) *error = "首都必须设置在城市的基建格上";
        return false;
    }
    const std::vector<int> cells = map.cityCells(*city);
    if (!std::all_of(cells.begin(), cells.end(), [&](int value) {
            return std::find(valueFaction->cells.begin(), valueFaction->cells.end(), value)
                   != valueFaction->cells.end();
        })) {
        if (error) *error = "势力必须先拥有整座城市，才能将其设为首都";
        return false;
    }
    if (valueFaction->capitalAnchor == city->baseIndex) return true;
    beginOperation();
    valueFaction->capitalAnchor = city->baseIndex;
    return true;
}

bool ScenarioEditorModel::addUnit(int factionId, int type, int cell,
                                  std::optional<double> facingRad, std::string* error) {
    if (!validParticipant(factionId) || !unitTypeInRange(type) || cell < 0 || cell >= cellCount()
        || !isLandTerrain(mapDefinition_.terrain[static_cast<std::size_t>(cell)])) {
        if (error) *error = "初始兵需要有效的参战势力、兵种和陆地格";
        return false;
    }
    if (facingRad && !std::isfinite(*facingRad)) {
        if (error) *error = "初始兵朝向必须是有限数值";
        return false;
    }
    if (scenario_.units.size() >= static_cast<std::size_t>(config_.sim.maxArmyGuard)) {
        if (error) *error = "初始兵数量超出模拟容量";
        return false;
    }
    beginOperation();
    scenario_.units.push_back(ScenarioUnit{factionId, type, cell, facingRad});
    return true;
}

bool ScenarioEditorModel::removeUnit(int index) {
    if (index < 0 || index >= static_cast<int>(scenario_.units.size())) return false;
    beginOperation();
    scenario_.units.erase(scenario_.units.begin() + index);
    return true;
}

bool ScenarioEditorModel::removeUnitAt(int cell) {
    const auto it = std::find_if(scenario_.units.rbegin(), scenario_.units.rend(),
                                 [&](const ScenarioUnit& unit) { return unit.cell == cell; });
    if (it == scenario_.units.rend()) return false;
    beginOperation();
    scenario_.units.erase(std::next(it).base());
    return true;
}

bool ScenarioEditorModel::updateUnit(int index, int factionId, int type, int cell,
                                     std::optional<double> facingRad, std::string* error) {
    if (index < 0 || index >= static_cast<int>(scenario_.units.size())
        || !validParticipant(factionId) || !unitTypeInRange(type) || cell < 0
        || cell >= cellCount()
        || !isLandTerrain(mapDefinition_.terrain[static_cast<std::size_t>(cell)])
        || (facingRad && !std::isfinite(*facingRad))) {
        if (error) *error = "初始兵修改无效";
        return false;
    }
    beginOperation();
    scenario_.units[static_cast<std::size_t>(index)] =
        ScenarioUnit{factionId, type, cell, facingRad};
    return true;
}

bool ScenarioEditorModel::setAllianceGroups(std::vector<std::vector<int>> groups) {
    std::set<int> seen;
    std::erase_if(groups, [](const std::vector<int>& group) { return group.empty(); });
    for (auto& group : groups) {
        std::sort(group.begin(), group.end());
        for (int factionId : group)
            if (!validParticipant(factionId) || !seen.insert(factionId).second) return false;
    }
    if (scenario_.alliances == groups) return true;
    beginOperation();
    scenario_.alliances = std::move(groups);
    return true;
}

bool ScenarioEditorModel::undo() {
    if (batchActive_ || undo_.empty()) return false;
    SnapshotState state = std::move(undo_.back());
    undo_.pop_back();
    scenario_ = std::move(state.scenario);
    return true;
}

void ScenarioEditorModel::reconcileCapitals() {
    Map map;
    std::string error;
    if (!loadRuntimeMap(map, &error)) return;
    for (ScenarioFaction& value : scenario_.factions) {
        const auto city = std::find_if(
            map.cities().begin(), map.cities().end(), [&](const City& candidate) {
                return candidate.baseIndex == value.capitalAnchor;
            });
        if (city == map.cities().end()) {
            value.capitalAnchor = -1;
            continue;
        }
        const std::vector<int> cells = map.cityCells(*city);
        const bool owned = std::all_of(cells.begin(), cells.end(), [&](int cityCell) {
            return std::binary_search(value.cells.begin(), value.cells.end(), cityCell);
        });
        if (!owned) value.capitalAnchor = -1;
    }
}

}  // namespace lw::editor
