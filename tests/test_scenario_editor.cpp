#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <nlohmann/json.hpp>

#include "campaign/Campaign.h"
#include "core/Paths.h"
#include "editor/ScenarioEditorModel.h"
#include "world/Map.h"
#include "world/MapDefinition.h"
#include "TestUtil.h"

namespace {

namespace fs = std::filesystem;

std::string uniqueArtifact(const std::string& directory, const std::string& stem,
                           const std::string& extension) {
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    return (fs::path(directory) / (stem + "_" + std::to_string(stamp) + extension))
        .generic_string();
}

lw::Map runtimeMap(const lw::ScenarioDefinition& scenario, const lw::Config& config) {
    lw::Map map;
    map.configureCanonical(scenario.mapDefinition.tiling, scenario.mapDefinition.cols,
                           scenario.mapDefinition.rows);
    map.setCityConfig(config.city);
    std::string error;
    EXPECT_TRUE(map.loadFromDefinition(scenario.mapDefinition, &error)) << error;
    return map;
}

TEST(ScenarioEditorModel, WholeCityDragIsOneUndoAndCapitalFollowsOwnership) {
    const lw::Config config = lwtest::loadCfg();
    const std::string mapPath = "data/maps/edited5.landmap";
    lw::editor::ScenarioEditorModel model;
    std::string error;
    ASSERT_TRUE(model.createFromMap(mapPath, config, &error)) << error;
    ASSERT_TRUE(model.addFaction(1));
    ASSERT_TRUE(model.addFaction(2));

    const lw::Map map = runtimeMap(model.scenario(), config);
    ASSERT_GE(map.cityCount(), 2);
    const std::vector<int> cityOne = map.cityCells(map.city(0));
    const std::vector<int> cityTwo = map.cityCells(map.city(1));
    ASSERT_FALSE(cityOne.empty());
    ASSERT_FALSE(cityTwo.empty());

    ASSERT_TRUE(model.paintTerritory(1, cityOne.front(), &error)) << error;
    ASSERT_TRUE(model.paintTerritory(2, cityTwo.front(), &error)) << error;
    ASSERT_TRUE(model.setCapital(1, cityOne.front(), &error)) << error;
    ASSERT_TRUE(model.setCapital(2, cityTwo.front(), &error)) << error;

    ASSERT_TRUE(model.beginBatch());
    for (int cell : cityOne)
        ASSERT_TRUE(model.paintTerritory(2, cell, &error)) << error;
    EXPECT_TRUE(model.endBatch());
    EXPECT_EQ(model.cityOwnerAt(cityOne.front()), 2);
    EXPECT_EQ(model.faction(1)->capitalAnchor, -1);
    EXPECT_EQ(model.faction(2)->capitalAnchor, map.city(1).baseIndex);

    EXPECT_TRUE(model.undo());
    EXPECT_EQ(model.cityOwnerAt(cityOne.front()), 1);
    EXPECT_EQ(model.faction(1)->capitalAnchor, map.city(0).baseIndex);
}

TEST(ScenarioEditorModel, AllianceEditsDropEmptyGroupsAndUndoAsOneStep) {
    const lw::Config config = lwtest::loadCfg();
    lw::editor::ScenarioEditorModel model;
    std::string error;
    ASSERT_TRUE(model.createFromMap("data/maps/edited.landmap", config, &error)) << error;
    ASSERT_TRUE(model.addFaction(1));
    ASSERT_TRUE(model.addFaction(2));
    model.clearUndo();

    ASSERT_TRUE(model.setAllianceGroups({{1}, {}}));
    EXPECT_EQ(model.scenario().alliances,
              std::vector<std::vector<int>>({{1}}));

    ASSERT_TRUE(model.setAllianceGroups({{1, 2}}));
    EXPECT_EQ(model.scenario().alliances,
              std::vector<std::vector<int>>({{1, 2}}));
    ASSERT_TRUE(model.undo());
    EXPECT_EQ(model.scenario().alliances,
              std::vector<std::vector<int>>({{1}}));
}

TEST(ScenarioEditorModel, SaveUsesCampaignValidationAndSupportsTwoScenarios) {
    const lw::Config config = lwtest::loadCfg();
    const std::string scenarioOne =
        lwtest::testArtifactPath("scenario_editor_one.jsonc");
    const std::string scenarioTwo =
        lwtest::testArtifactPath("scenario_editor_two.jsonc");
    lw::editor::ScenarioEditorModel model;
    std::string error;
    ASSERT_TRUE(model.createFromMap("data/maps/edited.landmap", config, &error)) << error;
    ASSERT_TRUE(model.addFaction(1));
    ASSERT_TRUE(model.addFaction(2));

    const lw::Map map = runtimeMap(model.scenario(), config);
    ASSERT_GE(map.cityCount(), 2);
    ASSERT_TRUE(model.paintTerritory(1, map.city(0).baseIndex, &error)) << error;
    ASSERT_TRUE(model.paintTerritory(2, map.city(1).baseIndex, &error)) << error;
    ASSERT_TRUE(model.setCapital(1, map.city(0).baseIndex, &error)) << error;
    ASSERT_TRUE(model.setCapital(2, map.city(1).baseIndex, &error)) << error;
    model.setEconomy(1, 42.0);
    model.setTechPoints(2, 9.0);
    model.setTechLevel(1, "throttle_normal", 1);
    ASSERT_TRUE(model.setAllianceGroups({{1, 2}}));
    ASSERT_TRUE(model.addUnit(1, static_cast<int>(lw::ArmyType::normal),
                              map.city(0).baseIndex, 0.5, &error))
        << error;

    ASSERT_TRUE(model.save(scenarioOne, config, &error)) << error;
    EXPECT_EQ(model.sourcePath(), scenarioOne);

    lw::ScenarioDefinition loaded;
    ASSERT_TRUE(lw::loadScenario(scenarioOne, config, loaded, &error)) << error;
    ASSERT_EQ(loaded.factions.size(), 2u);
    ASSERT_EQ(loaded.units.size(), 1u);
    ASSERT_EQ(loaded.alliances.size(), 1u);
    ASSERT_EQ(loaded.alliances[0], std::vector<int>({1, 2}));
    ASSERT_EQ(loaded.factions[0].techLevels[0].first, "throttle_normal");
    ASSERT_TRUE(loaded.units[0].facingRad.has_value());
    EXPECT_NEAR(*loaded.units[0].facingRad, 0.5, 1e-12);

    ASSERT_TRUE(model.load(scenarioOne, config, &error)) << error;
    ASSERT_TRUE(model.removeUnit(0));
    EXPECT_TRUE(model.scenario().units.empty());
    ASSERT_TRUE(model.undo());
    EXPECT_EQ(model.scenario().units.size(), 1u);
    model.setEconomy(2, 77.0);
    ASSERT_TRUE(model.save(scenarioTwo, config, &error)) << error;
    ASSERT_TRUE(lw::loadScenario(scenarioTwo, config, loaded, &error)) << error;
    ASSERT_NE(loaded.factions.size(), 0u);
    EXPECT_EQ(loaded.factions[1].economy.value_or(-1.0), 77.0);

    fs::remove(scenarioOne);
    fs::remove(scenarioTwo);
}

TEST(ScenarioEditorModel, SaveRejectsMissingCapital) {
    const lw::Config config = lwtest::loadCfg();
    lw::editor::ScenarioEditorModel model;
    std::string error;
    ASSERT_TRUE(model.createFromMap("data/maps/edited.landmap", config, &error)) << error;
    ASSERT_TRUE(model.addFaction(1));
    ASSERT_FALSE(model.save(lwtest::testArtifactPath("invalid_scenario_editor.jsonc"),
                            config, &error));
    EXPECT_NE(error.find("capital"), std::string::npos) << error;
}

TEST(ScenarioEditorModel, OldFingerprintLoadsForReviewAndRequiresExplicitRebind) {
    const lw::Config config = lwtest::loadCfg();
    lw::MapDefinition definition;
    definition.cols = 10;
    definition.rows = 8;
    definition.tiling = lw::TilingType::Square;
    definition.terrain.assign(80, lw::MapTerrain::Land);
    definition.cities = {{1.0, 12, 0}, {1.0, 57, 0}};

    const std::string mapPath =
        uniqueArtifact(lw::kMapDataDir, "scenario_editor_fingerprint", ".landmap");
    const std::string scenarioPath =
        lwtest::testArtifactPath("scenario_editor_old_fingerprint.jsonc");
    std::string error;
    ASSERT_TRUE(definition.saveToFile(mapPath, &error)) << error;

    lw::editor::ScenarioEditorModel model;
    ASSERT_TRUE(model.createFromMap(mapPath, config, &error)) << error;
    ASSERT_TRUE(model.addFaction(1));
    ASSERT_TRUE(model.addFaction(2));
    ASSERT_TRUE(model.paintTerritory(1, 12, &error)) << error;
    ASSERT_TRUE(model.paintTerritory(2, 57, &error)) << error;
    ASSERT_TRUE(model.setCapital(1, 12, &error)) << error;
    ASSERT_TRUE(model.setCapital(2, 57, &error)) << error;
    ASSERT_TRUE(model.save(scenarioPath, config, &error)) << error;

    definition.terrain[0] = lw::MapTerrain::Swamp;
    ASSERT_TRUE(definition.saveToFile(mapPath, &error)) << error;

    lw::editor::ScenarioEditorModel oldModel;
    ASSERT_TRUE(oldModel.load(scenarioPath, config, &error)) << error;
    EXPECT_TRUE(oldModel.fingerprintMismatch());
    EXPECT_FALSE(fs::exists(scenarioPath + ".editor-fingerprint-check.jsonc"));
    EXPECT_FALSE(oldModel.save(scenarioPath, config, &error));
    EXPECT_TRUE(oldModel.requiresMapRebind()) << error;
    EXPECT_NE(error.find("mapFingerprint"), std::string::npos) << error;

    const std::vector<int> cellsBefore = oldModel.faction(1)->cells;
    const int capitalBefore = oldModel.faction(1)->capitalAnchor;
    EXPECT_FALSE(oldModel.rebindMap("data/maps/does_not_exist.landmap", config, &error));
    ASSERT_NE(oldModel.faction(1), nullptr);
    EXPECT_EQ(oldModel.faction(1)->cells, cellsBefore);
    EXPECT_EQ(oldModel.faction(1)->capitalAnchor, capitalBefore);

    ASSERT_TRUE(oldModel.rebindMap(mapPath, config, &error)) << error;
    EXPECT_FALSE(oldModel.fingerprintMismatch());
    EXPECT_FALSE(oldModel.requiresMapRebind());
    ASSERT_TRUE(oldModel.save(scenarioPath, config, &error)) << error;
    lw::ScenarioDefinition reopened;
    ASSERT_TRUE(lw::loadScenario(scenarioPath, config, reopened, &error)) << error;
    EXPECT_EQ(reopened.factions.size(), 2u);

    fs::remove(scenarioPath);
    fs::remove(mapPath);
}

TEST(ScenarioEditorModel, InvalidReferencesOpenForReviewWithoutOverwritingOnSave) {
    const lw::Config config = lwtest::loadCfg();
    const std::string mapPath =
        uniqueArtifact(lw::kMapDataDir, "scenario_editor_invalid", ".landmap");
    const std::string scenarioPath =
        lwtest::testArtifactPath("scenario_editor_invalid.jsonc");
    lw::MapDefinition definition;
    definition.cols = 10;
    definition.rows = 8;
    definition.tiling = lw::TilingType::Square;
    definition.terrain.assign(80, lw::MapTerrain::Land);
    definition.cities = {{1.0, 12, 0}, {1.0, 57, 0}};
    std::string error;
    ASSERT_TRUE(definition.saveToFile(mapPath, &error)) << error;

    lw::editor::ScenarioEditorModel valid;
    ASSERT_TRUE(valid.createFromMap(mapPath, config, &error)) << error;
    ASSERT_TRUE(valid.addFaction(1));
    ASSERT_TRUE(valid.addFaction(2));
    ASSERT_TRUE(valid.paintTerritory(1, 12, &error)) << error;
    ASSERT_TRUE(valid.paintTerritory(2, 57, &error)) << error;
    ASSERT_TRUE(valid.setCapital(1, 12, &error)) << error;
    ASSERT_TRUE(valid.setCapital(2, 57, &error)) << error;
    ASSERT_TRUE(valid.save(scenarioPath, config, &error)) << error;

    std::ifstream input(scenarioPath, std::ios::binary);
    nlohmann::json root;
    input >> root;
    input.close();
    root["units"].push_back({{"faction", 1}, {"type", "normal"}, {"cell", 9999}});
    root["factions"][0]["cells"].push_back(9998);
    {
        std::ofstream output(scenarioPath, std::ios::binary | std::ios::trunc);
        output << root.dump(2) << '\n';
    }
    const std::string original = [&]() {
        std::ifstream file(scenarioPath, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }();

    lw::editor::ScenarioEditorModel review;
    ASSERT_TRUE(review.load(scenarioPath, config, &error)) << error;
    EXPECT_EQ(review.scenario().units.size(), 1u);
    EXPECT_EQ(review.faction(1)->cells.size(), 2u);
    EXPECT_FALSE(review.sourceError().empty());
    const std::vector<int> retainedCells = review.faction(1)->cells;
    EXPECT_FALSE(review.load("data/scenarios/does_not_exist.jsonc", config, &error));
    ASSERT_NE(review.faction(1), nullptr);
    EXPECT_EQ(review.faction(1)->cells, retainedCells);
    EXPECT_FALSE(review.save(scenarioPath, config, &error));

    const std::string after = [&]() {
        std::ifstream file(scenarioPath, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }();
    EXPECT_EQ(after, original);

    fs::remove(scenarioPath);
    fs::remove(mapPath);
}

}  // namespace
