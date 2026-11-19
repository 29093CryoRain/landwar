#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#include "campaign/Campaign.h"
#include "campaign/CampaignRun.h"
#include "core/Config.h"
#include "core/Simulation.h"
#include "core/Paths.h"
#include "replay/Snapshot.h"
#include "sim/ConquestRules.h"
#include "sim/systems/TechSystem.h"
#include "TestUtil.h"

namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

lw::Config campaignConfig() { return lw::Config::loadFromFile(lw::kDefaultConfigPath); }

int presetUnitCount(const lw::CampaignLevelContent& content, int factionId) {
    return static_cast<int>(std::count_if(
        content.scenario.units.begin(), content.scenario.units.end(),
        [&](const lw::ScenarioUnit& unit) { return unit.faction == factionId; }));
}

lw::CampaignObjective objective(lw::CampaignObjectiveType type) {
    lw::CampaignObjective out;
    out.type = type;
    out.description = "test objective";
    return out;
}

std::optional<int> cityIdAtAnchor(const lw::Simulation& sim, int anchor) {
    const auto& cities = sim.map().cities();
    for (std::size_t i = 0; i < cities.size(); ++i) {
        if (cities[i].baseIndex == anchor) return static_cast<int>(i);
    }
    return std::nullopt;
}

lw::CampaignLevelContent syntheticLevel(const lw::CampaignObjective& objectiveDefinition) {
    lw::CampaignLevelContent content;
    lw::MapDefinition& map = content.scenario.mapDefinition;
    map.cols = 25;
    map.rows = 25;
    map.terrain.assign(static_cast<std::size_t>(map.cols * map.rows), lw::MapTerrain::Land);

    const int leftCapital = 6 * map.cols + 6;
    const int rightCapital = 18 * map.cols + 18;
    map.cities.push_back({1.0, leftCapital, 0});
    map.cities.push_back({1.0, rightCapital, 0});

    lw::ScenarioFaction left;
    left.id = 1;
    left.capitalAnchor = leftCapital;
    left.cells = {leftCapital, leftCapital + 1, leftCapital + map.cols};
    lw::ScenarioFaction right;
    right.id = 2;
    right.capitalAnchor = rightCapital;
    right.cells = {rightCapital, rightCapital - 1, rightCapital - map.cols};
    content.scenario.factions = {left, right};
    content.scenario.mapPath = "synthetic.landmap";

    content.level.path = "synthetic.jsonc";
    content.level.id = "synthetic";
    content.level.name = "Synthetic";
    content.level.description = "test";
    content.level.seed = 1729;
    content.level.objective = objectiveDefinition;
    return content;
}

Json baseLevelJson(const std::string& id, const std::string& scenario,
                   const Json& objectiveValue, const std::vector<std::string>& prerequisites = {}) {
    return Json{{"format", "landwar.level"},
                {"version", 1},
                {"id", id},
                {"name", id},
                {"description", "test"},
                {"scenario", scenario},
                {"seed", 1729},
                {"objective", objectiveValue},
                {"prerequisites", prerequisites}};
}

class CampaignFileTest : public testing::Test {
protected:
    static constexpr const char* kFixtureScenario = "fixture.jsonc";

    void SetUp() override {
        static std::atomic_uint64_t sequence{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = fs::temp_directory_path()
               / ("landwar-campaign-" + std::to_string(stamp) + "-"
                  + std::to_string(sequence++));
        levels = root / "levels";
        scenarios = root / "scenarios";
        maps = root / "maps";
        ASSERT_TRUE(fs::create_directories(levels));
        ASSERT_TRUE(fs::create_directories(scenarios));
        ASSERT_TRUE(fs::create_directories(maps));

        const auto fixture = syntheticLevel(objective(lw::CampaignObjectiveType::Unify));
        sampleMap = fixture.scenario.mapDefinition;
        std::string error;
        auto fingerprint = lw::computeMapFingerprint(sampleMap, campaignConfig(), &error);
        ASSERT_FALSE(fingerprint.empty()) << error;
        ASSERT_TRUE(sampleMap.saveToFile((maps / fixture.scenario.mapPath).string(), &error))
            << error;
        Json factions = Json::array();
        for (const auto& faction : fixture.scenario.factions) {
            factions.push_back({{"id", faction.id}, {"cells", faction.cells},
                                {"capital", faction.capitalAnchor}});
        }
        scenarioFixture = {{"format", "landwar.scenario"}, {"version", 1},
                           {"map", fixture.scenario.mapPath}, {"mapFingerprint", fingerprint},
                           {"factions", factions}, {"units", Json::array()}};
        writeJson(scenarios / kFixtureScenario, scenarioFixture);
    }

    void TearDown() override {
        std::error_code error;
        fs::remove_all(root, error);
        EXPECT_FALSE(error) << error.message();
    }

    void writeJson(const fs::path& path, const Json& value) const {
        std::ofstream output(path, std::ios::binary);
        ASSERT_TRUE(output.is_open()) << path;
        output << value.dump(2) << '\n';
        ASSERT_TRUE(output.good()) << path;
    }

    Json sampleScenario() const { return scenarioFixture; }

    fs::path root;
    fs::path levels;
    fs::path scenarios;
    fs::path maps;
    lw::MapDefinition sampleMap;

private:
    Json scenarioFixture;
};

TEST(Campaign, LoadsShippedGraphAndPresetScenario) {
    const lw::Config config = campaignConfig();
    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, lw::kLevelDataDir, lw::kScenarioDataDir,
                             lw::kMapDataDir, &error))
        << error;
    EXPECT_TRUE(library.graphError().empty()) << library.graphError();
    ASSERT_EQ(library.levels().size(), 4u);
    for (const auto& content : library.levels()) {
        ASSERT_TRUE(content.valid()) << content.level.loadError;
        EXPECT_EQ(content.scenario.mapPath, "edited8.landmap") << content.level.id;
    }
    const lw::CampaignLevelContent* frontline = library.find("frontline");
    ASSERT_NE(frontline, nullptr);
    EXPECT_TRUE(frontline->valid()) << frontline->level.loadError;
    EXPECT_EQ(frontline->scenario.factions.size(), 2u);
    EXPECT_EQ(frontline->level.prerequisites.size(), 0u);

    const auto layers = library.layoutLayers();
    ASSERT_FALSE(layers.empty());
    ASSERT_GE(layers.front().size(), 2u);
    EXPECT_NE(std::find(layers.front().begin(), layers.front().end(), "frontline"),
              layers.front().end());
    EXPECT_NE(std::find(layers.front().begin(), layers.front().end(), "ferry"),
              layers.front().end());
}

TEST(Campaign, PresetStartUsesExactOwnershipAndDoesNotCountPresetUnits) {
    const lw::Config config = campaignConfig();
    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, lw::kLevelDataDir, lw::kScenarioDataDir,
                             lw::kMapDataDir, &error))
        << error;
    const lw::CampaignLevelContent* frontline = library.find("frontline");
    ASSERT_NE(frontline, nullptr);

    lw::Simulation sim;
    lw::CampaignRun run;
    ASSERT_TRUE(run.start(config, *frontline, sim, &error)) << error;
    EXPECT_EQ(sim.tickCount(), 0u);
    std::vector<int> expectedOwners(sim.map().cellCount(), 0);
    for (const auto& definition : frontline->scenario.factions) {
        const auto& faction = sim.faction(definition.id);
        EXPECT_EQ(faction.aiId, definition.id == lw::kCampaignPlayerFaction ? 1 : 0);
        for (int cell : definition.cells) expectedOwners.at(cell) = definition.id;
        const auto capital = cityIdAtAnchor(sim, definition.capitalAnchor);
        ASSERT_TRUE(capital.has_value());
        EXPECT_EQ(faction.capitalState.capitalCityId, *capital);
        ASSERT_FALSE(faction.cityIds.empty());
        EXPECT_EQ(faction.cityIds.front(), *capital);
        EXPECT_EQ(sim.countArmies(definition.id), presetUnitCount(*frontline, definition.id));
        EXPECT_EQ(sim.stats().factionProduced[definition.id], 0);
    }
    for (int cell = 0; cell < sim.map().cellCount(); ++cell) {
        EXPECT_EQ(sim.map().atIndex(cell).belongi, expectedOwners[cell]) << cell;
    }
    EXPECT_FALSE(run.completed());
}

TEST(Campaign, ObjectiveEvaluatesAtExactSettlementTick) {
    const lw::Config config = campaignConfig();
    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, lw::kLevelDataDir, lw::kScenarioDataDir,
                             lw::kMapDataDir, &error))
        << error;
    const auto* level = library.find("frontline");
    ASSERT_NE(level, nullptr);
    ASSERT_EQ(level->level.objective.cityAnchors.size(), 1u);
    lw::Simulation sim;
    lw::CampaignRun run;
    ASSERT_TRUE(run.start(config, *level, sim, &error)) << error;
    const auto target = cityIdAtAnchor(sim, level->level.objective.cityAnchors.front());
    ASSERT_TRUE(target.has_value());
    sim.map().city(*target).ownerId = lw::kCampaignPlayerFaction;
    ASSERT_TRUE(run.advance(sim));
    EXPECT_EQ(run.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(run.outcome().tick, 1u);
}

TEST(Campaign, PlayerFactionIsFixedToOneForEveryCampaignEntryPoint) {
    const lw::Config config = campaignConfig();
    lw::CampaignLevelContent content =
        syntheticLevel(objective(lw::CampaignObjectiveType::Unify));
    EXPECT_EQ(lw::kCampaignPlayerFaction, 1);

    lw::Simulation sim;
    std::string error;
    ASSERT_TRUE(lw::buildCampaignSimulation(content, config, sim, &error)) << error;
    ASSERT_LT(1, sim.factionCount());
    EXPECT_EQ(sim.faction(1).aiId, 1);
    EXPECT_EQ(sim.faction(2).aiId, 0);

    lw::CampaignLevelContent missingPlayer = content;
    missingPlayer.scenario.factions.erase(missingPlayer.scenario.factions.begin());
    lw::Simulation rejected;
    EXPECT_FALSE(lw::buildCampaignSimulation(missingPlayer, config, rejected, &error));
    EXPECT_NE(error.find("玩家势力 1"), std::string::npos);

    lw::CampaignRun run;
    lw::Simulation untouched(config, 99);
    ASSERT_TRUE(untouched.init());
    untouched.setTickCount(7);
    EXPECT_FALSE(run.start(config, missingPlayer, untouched, &error));
    EXPECT_FALSE(run.started());
    EXPECT_EQ(untouched.tickCount(), 7u);
}

TEST(Campaign, UnifySuccessUsesSimulationFormalResultAndTimeoutIsExact) {
    const lw::Config config = campaignConfig();
    std::string error;

    lw::CampaignLevelContent success = syntheticLevel(
        objective(lw::CampaignObjectiveType::Unify));
    lw::Simulation successSim;
    lw::CampaignRun successRun;
    ASSERT_TRUE(successRun.start(config, success, successSim, &error)) << error;
    successSim.faction(2).alive = false;
    ASSERT_TRUE(successRun.advance(successSim));
    EXPECT_EQ(successRun.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(successRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::ObjectiveCompleted);
    EXPECT_EQ(successRun.outcome().tick, 1u);
    EXPECT_TRUE(successSim.unificationResult().achieved);
    EXPECT_EQ(successSim.unificationResult().factionIds, (std::vector<int>{1}));

    lw::CampaignLevelContent failure = syntheticLevel(
        objective(lw::CampaignObjectiveType::Unify));
    failure.level.objective.timeLimitTicks = 1;
    lw::Simulation failureSim;
    lw::CampaignRun failureRun;
    ASSERT_TRUE(failureRun.start(config, failure, failureSim, &error)) << error;
    ASSERT_TRUE(failureRun.advance(failureSim));
    EXPECT_EQ(failureRun.outcome().kind, lw::CampaignOutcome::Kind::Defeat);
    EXPECT_EQ(failureRun.outcome().reasonCode, lw::CampaignOutcome::Reason::TimeExpired);
    EXPECT_STREQ(lw::campaignOutcomeReasonName(failureRun.outcome().reasonCode),
                 "time_expired");
    EXPECT_EQ(failureRun.outcome().tick, 1u);
}

TEST(Campaign, SurviveUsesExactDurationAndPlayerDeathPriority) {
    const lw::Config config = campaignConfig();
    std::string error;

    lw::CampaignLevelContent success = syntheticLevel(
        objective(lw::CampaignObjectiveType::Survive));
    success.level.objective.durationTicks = 2;
    lw::Simulation successSim;
    lw::CampaignRun successRun;
    ASSERT_TRUE(successRun.start(config, success, successSim, &error)) << error;
    EXPECT_FALSE(successRun.advance(successSim));
    ASSERT_TRUE(successRun.advance(successSim));
    EXPECT_EQ(successRun.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(successRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::ObjectiveCompleted);
    EXPECT_EQ(successRun.outcome().tick, 2u);

    lw::CampaignLevelContent failure = syntheticLevel(
        objective(lw::CampaignObjectiveType::Survive));
    failure.level.objective.durationTicks = 2;
    lw::Simulation failureSim;
    lw::CampaignRun failureRun;
    ASSERT_TRUE(failureRun.start(config, failure, failureSim, &error)) << error;
    failureSim.faction(1).alive = false;
    ASSERT_TRUE(failureRun.advance(failureSim));
    EXPECT_EQ(failureRun.outcome().kind, lw::CampaignOutcome::Kind::Defeat);
    EXPECT_EQ(failureRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::PlayerEliminated);
    EXPECT_EQ(failureRun.outcome().tick, 1u);
}

TEST(Campaign, EliminateCountsThirdPartyDestructionAndUsesDeadline) {
    const lw::Config config = campaignConfig();
    std::string error;

    lw::CampaignLevelContent success = syntheticLevel(
        objective(lw::CampaignObjectiveType::Eliminate));
    success.level.objective.targetFaction = 2;
    lw::Simulation successSim;
    lw::CampaignRun successRun;
    ASSERT_TRUE(successRun.start(config, success, successSim, &error)) << error;
    successSim.faction(2).alive = false;
    ASSERT_TRUE(successRun.advance(successSim));
    EXPECT_EQ(successRun.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(successRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::ObjectiveCompleted);
    EXPECT_EQ(successRun.outcome().tick, 1u);

    lw::CampaignLevelContent failure = syntheticLevel(
        objective(lw::CampaignObjectiveType::Eliminate));
    failure.level.objective.targetFaction = 2;
    failure.level.objective.timeLimitTicks = 1;
    lw::Simulation failureSim;
    lw::CampaignRun failureRun;
    ASSERT_TRUE(failureRun.start(config, failure, failureSim, &error)) << error;
    ASSERT_TRUE(failureRun.advance(failureSim));
    EXPECT_EQ(failureRun.outcome().kind, lw::CampaignOutcome::Kind::Defeat);
    EXPECT_EQ(failureRun.outcome().reasonCode, lw::CampaignOutcome::Reason::TimeExpired);
    EXPECT_EQ(failureRun.outcome().tick, 1u);
}

TEST(Campaign, RescueNeedsAlliedSurvivorAndChecksTargetDeathFirst) {
    const lw::Config config = campaignConfig();
    std::string error;

    lw::CampaignLevelContent success = syntheticLevel(
        objective(lw::CampaignObjectiveType::Rescue));
    success.level.objective.targetFaction = 2;
    lw::Simulation successSim;
    lw::CampaignRun successRun;
    ASSERT_TRUE(successRun.start(config, success, successSim, &error)) << error;
    successSim.faction(1).allianceId = 0;
    successSim.faction(2).allianceId = 0;
    ASSERT_TRUE(successRun.advance(successSim));
    EXPECT_EQ(successRun.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(successRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::ObjectiveCompleted);
    EXPECT_EQ(successRun.outcome().tick, 1u);

    lw::CampaignLevelContent failure = syntheticLevel(
        objective(lw::CampaignObjectiveType::Rescue));
    failure.level.objective.targetFaction = 2;
    failure.level.objective.timeLimitTicks = 1;
    lw::Simulation failureSim;
    lw::CampaignRun failureRun;
    ASSERT_TRUE(failureRun.start(config, failure, failureSim, &error)) << error;
    failureSim.faction(1).allianceId = 0;
    failureSim.faction(2).alive = false;
    ASSERT_TRUE(failureRun.advance(failureSim));
    EXPECT_EQ(failureRun.outcome().kind, lw::CampaignOutcome::Kind::Defeat);
    EXPECT_EQ(failureRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::RescueTargetEliminated);
    EXPECT_EQ(failureRun.outcome().tick, 1u);
}

TEST(Campaign, CaptureCityCountsAlliesAtDeadlineAndPlayerDeathWinsPriority) {
    const lw::Config config = campaignConfig();
    std::string error;
    const int targetAnchor = 18 * 25 + 18;

    lw::CampaignLevelContent success = syntheticLevel(
        objective(lw::CampaignObjectiveType::CaptureCity));
    success.level.objective.cityAnchors = {targetAnchor};
    success.level.objective.timeLimitTicks = 1;
    lw::Simulation successSim;
    lw::CampaignRun successRun;
    ASSERT_TRUE(successRun.start(config, success, successSim, &error)) << error;
    successSim.faction(1).allianceId = 0;
    successSim.faction(2).allianceId = 0;
    const std::optional<int> targetCity = cityIdAtAnchor(successSim, targetAnchor);
    ASSERT_TRUE(targetCity);
    successSim.map().city(*targetCity).ownerId = 2;
    ASSERT_TRUE(successRun.advance(successSim));
    EXPECT_EQ(successRun.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(successRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::ObjectiveCompleted);
    EXPECT_EQ(successRun.outcome().tick, 1u);

    lw::CampaignLevelContent failure = syntheticLevel(
        objective(lw::CampaignObjectiveType::CaptureCity));
    failure.level.objective.cityAnchors = {targetAnchor};
    failure.level.objective.timeLimitTicks = 1;
    lw::Simulation failureSim;
    lw::CampaignRun failureRun;
    ASSERT_TRUE(failureRun.start(config, failure, failureSim, &error)) << error;
    const std::optional<int> failureCity = cityIdAtAnchor(failureSim, targetAnchor);
    ASSERT_TRUE(failureCity);
    failureSim.map().city(*failureCity).ownerId = 1;
    failureSim.faction(1).alive = false;
    ASSERT_TRUE(failureRun.advance(failureSim));
    EXPECT_EQ(failureRun.outcome().kind, lw::CampaignOutcome::Kind::Defeat);
    EXPECT_EQ(failureRun.outcome().reasonCode,
              lw::CampaignOutcome::Reason::PlayerEliminated);
    EXPECT_EQ(failureRun.outcome().tick, 1u);
}

TEST(Campaign, CaptureCityRequiresEveryTargetAtTheSameTick) {
    const lw::Config config = campaignConfig();
    std::string error;
    constexpr int playerAnchor = 6 * 25 + 6;
    constexpr int enemyAnchor = 18 * 25 + 18;

    lw::CampaignLevelContent content =
        syntheticLevel(objective(lw::CampaignObjectiveType::CaptureCity));
    content.level.objective.cityAnchors = {playerAnchor, enemyAnchor};
    content.level.objective.timeLimitTicks = 2;

    lw::Simulation sim;
    lw::CampaignRun run;
    ASSERT_TRUE(run.start(config, content, sim, &error)) << error;
    EXPECT_EQ(sim.faction(lw::kCampaignPlayerFaction).aiId, 1);
    EXPECT_FALSE(run.advance(sim));
    EXPECT_EQ(sim.tickCount(), 1u);

    sim.faction(1).allianceId = 0;
    sim.faction(2).allianceId = 0;
    const auto first = cityIdAtAnchor(sim, playerAnchor);
    const auto second = cityIdAtAnchor(sim, enemyAnchor);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    EXPECT_EQ(sim.map().city(*first).ownerId, 1);
    EXPECT_EQ(sim.map().city(*second).ownerId, 2);

    ASSERT_TRUE(run.advance(sim));
    EXPECT_EQ(run.outcome().kind, lw::CampaignOutcome::Kind::Victory);
    EXPECT_EQ(run.outcome().reasonCode,
              lw::CampaignOutcome::Reason::ObjectiveCompleted);
    EXPECT_EQ(run.outcome().tick, 2u);
}

TEST(Campaign, CaptureCityRejectsAlreadyCompleteButAllowsPartialProgress) {
    const lw::Config config = campaignConfig();
    std::string error;
    constexpr int playerAnchor = 6 * 25 + 6;
    constexpr int enemyAnchor = 18 * 25 + 18;

    lw::CampaignLevelContent complete =
        syntheticLevel(objective(lw::CampaignObjectiveType::CaptureCity));
    complete.level.objective.cityAnchors = {playerAnchor};
    lw::Simulation completeSim;
    lw::CampaignRun completeRun;
    EXPECT_FALSE(completeRun.start(config, complete, completeSim, &error));
    EXPECT_NE(error.find("已达成"), std::string::npos) << error;
    EXPECT_FALSE(completeRun.started());

    lw::CampaignLevelContent partial = complete;
    partial.level.objective.cityAnchors = {playerAnchor, enemyAnchor};
    lw::Simulation partialSim;
    lw::CampaignRun partialRun;
    ASSERT_TRUE(partialRun.start(config, partial, partialSim, &error)) << error;
    EXPECT_FALSE(partialRun.completed());
}

TEST(Campaign, FailedStartLeavesCallerSimulationUntouched) {
    const lw::Config config = campaignConfig();
    lw::CampaignLevelContent content = syntheticLevel(
        objective(lw::CampaignObjectiveType::Unify));
    content.level.loadError = "synthetic content error";

    lw::Simulation sim(config, 99);
    ASSERT_TRUE(sim.init());
    sim.setTickCount(17);
    const std::uint64_t beforeTick = sim.tickCount();
    const int beforeArmies = sim.countArmies(1);
    lw::CampaignRun run;
    std::string error;
    EXPECT_FALSE(run.start(config, content, sim, &error));
    EXPECT_NE(error.find("synthetic content error"), std::string::npos);
    EXPECT_EQ(sim.tickCount(), beforeTick);
    EXPECT_EQ(sim.countArmies(1), beforeArmies);
    EXPECT_FALSE(run.started());
}

TEST(Campaign, InitialTechThresholdNpcOrderAndRetryAreDeterministic) {
    const lw::Config config = campaignConfig();
    ASSERT_GE(config.tech.techs.size(), 2u);
    const int fullIndex = 0;
    int upgradeIndex = -1;
    for (std::size_t i = 0; i < config.tech.techs.size(); ++i) {
        if (i != static_cast<std::size_t>(fullIndex)
            && config.tech.techs[i].levels.size() >= 2) {
            upgradeIndex = static_cast<int>(i);
            break;
        }
    }
    ASSERT_GE(upgradeIndex, 0);

    lw::CampaignLevelContent content = syntheticLevel(
        objective(lw::CampaignObjectiveType::Survive));
    content.level.objective.durationTicks = 1000;
    content.scenario.factions[0].techLevels.push_back(
        {config.tech.techs[static_cast<std::size_t>(upgradeIndex)].id, 1});
    content.scenario.factions[0].techPoints = 7.5;
    content.scenario.factions[1].techLevels.push_back(
        {config.tech.techs[static_cast<std::size_t>(fullIndex)].id,
         static_cast<int>(config.tech.techs[static_cast<std::size_t>(fullIndex)].levels.size())});
    content.level.npcTechOrder = {
        {2, {fullIndex, upgradeIndex, upgradeIndex}},
    };

    lw::Simulation first;
    lw::Simulation second;
    lw::CampaignRun firstRun;
    lw::CampaignRun secondRun;
    std::string error;
    ASSERT_TRUE(firstRun.start(config, content, first, &error)) << error;
    ASSERT_TRUE(secondRun.start(config, content, second, &error)) << error;

    EXPECT_EQ(first.faction(1).tech.levels[static_cast<std::size_t>(upgradeIndex)], 1);
    EXPECT_DOUBLE_EQ(first.faction(1).tech.points, 7.5);
    EXPECT_DOUBLE_EQ(
        first.faction(1).tech.threshold,
        config.tech.thresholdBase + config.tech.thresholdStep);
    EXPECT_EQ(first.faction(2).npcTechCursor, 0);

    const auto forceNpcResearch = [](lw::Simulation& sim) {
        lw::Faction& faction = sim.faction(2);
        faction.tech.threshold = 0.0;
        faction.tech.points = 0.0;
        lw::TechSystem::update(sim);
    };
    forceNpcResearch(first);
    forceNpcResearch(second);
    EXPECT_EQ(first.faction(2).tech.levels[static_cast<std::size_t>(upgradeIndex)], 1);
    EXPECT_EQ(first.faction(2).npcTechCursor, 2);
    forceNpcResearch(first);
    forceNpcResearch(second);
    EXPECT_EQ(first.faction(2).tech.levels[static_cast<std::size_t>(upgradeIndex)], 2);
    EXPECT_EQ(first.faction(2).npcTechCursor, 3);
    EXPECT_EQ(first.faction(2).tech.levels, second.faction(2).tech.levels);
    EXPECT_EQ(first.faction(2).npcTechCursor, second.faction(2).npcTechCursor);
    EXPECT_EQ(lw::Snapshot::serialize(first), lw::Snapshot::serialize(second));
}

TEST(Campaign, PresetFacingDoesNotAdvanceAutomaticSpawnSequence) {
    const lw::Config config = campaignConfig();
    std::string error;
    lw::CampaignLevelContent withoutUnits = syntheticLevel(
        objective(lw::CampaignObjectiveType::Survive));
    withoutUnits.level.objective.durationTicks = 100;

    lw::CampaignLevelContent withUnits = withoutUnits;
    withUnits.scenario.units = {
        {1, static_cast<int>(lw::ArmyType::normal), 6 * 25 + 6, std::nullopt},
        {1, static_cast<int>(lw::ArmyType::normal), 6 * 25 + 7, 1.25},
    };

    lw::Simulation baseline;
    lw::Simulation preset;
    lw::CampaignRun baselineRun;
    lw::CampaignRun presetRun;
    ASSERT_TRUE(baselineRun.start(config, withoutUnits, baseline, &error)) << error;
    ASSERT_TRUE(presetRun.start(config, withUnits, preset, &error)) << error;
    EXPECT_DOUBLE_EQ(baseline.faction(1).spawnAngle, preset.faction(1).spawnAngle);
    EXPECT_EQ(preset.countArmies(1), 2);
    EXPECT_EQ(preset.stats().factionProduced[1], 0);

    bool foundExplicitFacing = false;
    for (auto entity : preset.registry()
                            .view<lw::comp::FactionId, lw::comp::Velocity>()) {
        if (preset.registry().get<lw::comp::FactionId>(entity).value == 1
            && std::abs(preset.registry().get<lw::comp::Velocity>(entity).angle - 1.25)
                   < 1e-12) {
            foundExplicitFacing = true;
        }
    }
    EXPECT_TRUE(foundExplicitFacing);
}

TEST(Campaign, GraphRejectsSelfAndCrossLevelCyclesWithIds) {
    const lw::Config config = campaignConfig();
    const std::string directory =
        (std::filesystem::temp_directory_path() / "landwar_campaign_graph_tests").string();
    std::filesystem::create_directories(directory);
    const auto write = [&](const std::string& name, const std::string& id,
                           const std::string& prerequisites) {
        std::ofstream out(directory + "/" + name);
        out << R"({"format":"landwar.level","version":1,"id":")" << id
            << R"(","name":"N","description":"D","scenario":"missing.jsonc",)"
            << R"("seed":1,"objective":{"type":"unify","description":"U"},)"
            << R"("prerequisites":[)" << prerequisites << "]}";
    };
    write("a.jsonc", "A", R"("B")");
    write("b.jsonc", "B", R"("A")");
    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.loadFromFiles(
        config, {directory + "/a.jsonc", directory + "/b.jsonc"}, lw::kScenarioDataDir,
        lw::kMapDataDir, &error));
    EXPECT_NE(library.graphError().find("A"), std::string::npos);
    EXPECT_NE(library.graphError().find("B"), std::string::npos);
    std::filesystem::remove_all(directory);
}

TEST_F(CampaignFileTest, ObjectiveSecondsCeilToTicksAndRangeIsValidated) {
    const lw::Config config = campaignConfig();
    const auto writeObjective = [&](const Json& objectiveValue, const std::string& id) {
        writeJson(levels / (id + ".jsonc"),
                  baseLevelJson(id, kFixtureScenario, objectiveValue));
    };

    writeObjective(Json{{"type", "unify"},
                        {"description", "ceil"},
                        {"timeLimitSeconds", 0.02}},
                  "ceil_ticks");
    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error))
        << error;
    const lw::CampaignLevelContent* content = library.find("ceil_ticks");
    ASSERT_NE(content, nullptr);
    ASSERT_TRUE(content->valid()) << content->level.loadError;
    EXPECT_EQ(content->level.objective.timeLimitTicks, 2u);
    EXPECT_DOUBLE_EQ(*content->level.objective.timeLimitSeconds, 0.02);

    writeObjective(Json{{"type", "unify"},
                        {"description", "zero"},
                        {"timeLimitSeconds", 0}},
                  "zero_ticks");
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error));
    content = library.find("zero_ticks");
    ASSERT_NE(content, nullptr);
    EXPECT_FALSE(content->valid());
    EXPECT_NE(content->level.loadError.find("objective.timeLimitSeconds"),
              std::string::npos);

    writeObjective(Json{{"type", "unify"},
                        {"description", "huge"},
                        {"timeLimitSeconds", 1e300}},
                  "huge_ticks");
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error));
    content = library.find("huge_ticks");
    ASSERT_NE(content, nullptr);
    EXPECT_FALSE(content->valid());
    EXPECT_NE(content->level.loadError.find("超出支持的 tick 范围"),
              std::string::npos);
}

TEST_F(CampaignFileTest, ObjectiveRejectsUnknownAndWrongTypeFields) {
    const lw::Config config = campaignConfig();
    writeJson(levels / "unknown.jsonc",
              baseLevelJson("unknown", kFixtureScenario,
                            Json{{"type", "unify"},
                                 {"description", "bad"},
                                 {"surprise", 10}}));
    writeJson(levels / "wrong_objective.jsonc",
              baseLevelJson("wrong_objective", kFixtureScenario,
                            Json{{"type", "unify"},
                                 {"description", "bad"},
                                 {"durationSeconds", 10}}));
    writeJson(levels / "eliminate_self.jsonc",
              baseLevelJson("eliminate_self", kFixtureScenario,
                            Json{{"type", "eliminate"},
                                 {"description", "bad"},
                                 {"targetFaction", 1}}));
    writeJson(levels / "bad_city.jsonc",
              baseLevelJson("bad_city", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "bad"},
                                 {"cityAnchor", -1}}));

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error))
        << error;
    const lw::CampaignLevelContent* unknown = library.find("unknown");
    const lw::CampaignLevelContent* wrong =
        library.find("wrong_objective");
    const lw::CampaignLevelContent* self = library.find("eliminate_self");
    const lw::CampaignLevelContent* city = library.find("bad_city");
    ASSERT_NE(unknown, nullptr);
    ASSERT_NE(wrong, nullptr);
    ASSERT_NE(self, nullptr);
    ASSERT_NE(city, nullptr);
    EXPECT_FALSE(unknown->valid());
    EXPECT_NE(unknown->level.loadError.find("surprise"), std::string::npos);
    EXPECT_FALSE(wrong->valid());
    EXPECT_NE(wrong->level.loadError.find("durationSeconds"), std::string::npos);
    EXPECT_FALSE(self->valid());
    EXPECT_NE(self->level.loadError.find("targetFaction"), std::string::npos);
    EXPECT_FALSE(city->valid());
    EXPECT_NE(city->level.loadError.find("cityAnchor"), std::string::npos);
}

TEST_F(CampaignFileTest, RemovedPlayerFactionFieldIsTreatedAsUnknown) {
    const lw::Config config = campaignConfig();
    Json legacyValue = baseLevelJson(
        "player_legacy_value", kFixtureScenario,
        Json{{"type", "unify"}, {"description", "legacy value"}});
    legacyValue["playerFaction"] = 2;
    writeJson(levels / "player_legacy_value.jsonc", legacyValue);

    Json legacyType = baseLevelJson(
        "player_legacy_type", kFixtureScenario,
        Json{{"type", "unify"}, {"description", "legacy type"}});
    legacyType["playerFaction"] = 1.5;
    writeJson(levels / "player_legacy_type.jsonc", legacyType);

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error))
        << error;
    const lw::CampaignLevelContent* numeric = library.find("player_legacy_value");
    const lw::CampaignLevelContent* fractional = library.find("player_legacy_type");
    ASSERT_NE(numeric, nullptr);
    ASSERT_NE(fractional, nullptr);
    EXPECT_TRUE(numeric->valid()) << numeric->level.loadError;
    EXPECT_TRUE(fractional->valid()) << fractional->level.loadError;
}

TEST_F(CampaignFileTest, CampaignRequiresPlayerFactionWithoutRestrictingStandaloneScenarios) {
    const lw::Config config = campaignConfig();
    Json scenario = sampleScenario();
    scenario["factions"].erase(0);
    const fs::path scenarioPath = scenarios / "missing_player.jsonc";
    writeJson(scenarioPath, scenario);

    lw::ScenarioDefinition standalone;
    std::string error;
    ASSERT_TRUE(lw::loadScenario(scenarioPath.string(), config, standalone, &error,
                                 maps.string()))
        << error;
    lw::ScenarioDefinition editable;
    lw::ScenarioEditValidation validation;
    ASSERT_TRUE(lw::loadScenarioForEditing(scenarioPath.string(), config, editable,
                                           &validation, &error, maps.string()))
        << error;
    EXPECT_TRUE(std::none_of(
        validation.warnings.begin(), validation.warnings.end(),
        [](const std::string& warning) {
            return warning.find("必须包含玩家势力 1") != std::string::npos;
        }));

    writeJson(levels / "missing_player.jsonc",
              baseLevelJson("missing_player", scenarioPath.filename().string(),
                            Json{{"type", "unify"}, {"description", "missing player"}}));
    lw::CampaignLibrary library;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(), maps.string(), &error))
        << error;
    const lw::CampaignLevelContent* content = library.find("missing_player");
    ASSERT_NE(content, nullptr);
    EXPECT_FALSE(content->valid());
    EXPECT_NE(content->level.loadError.find("必须包含玩家势力 1"), std::string::npos);
}

TEST_F(CampaignFileTest, CaptureCityAnchorsNormalizeAndRemainCompatible) {
    const lw::Config config = campaignConfig();
    constexpr int playerAnchor = 6 * 25 + 6;
    constexpr int enemyAnchor = 18 * 25 + 18;

    writeJson(levels / "legacy.jsonc",
              baseLevelJson("legacy", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "legacy"},
                                 {"cityAnchor", enemyAnchor}}));
    writeJson(levels / "multiple.jsonc",
              baseLevelJson("multiple", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "multiple"},
                                 {"cityAnchors",
                                  Json::array({playerAnchor, enemyAnchor, enemyAnchor})}}));
    writeJson(levels / "both.jsonc",
              baseLevelJson("both", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "both"},
                                 {"cityAnchor", enemyAnchor},
                                 {"cityAnchors", Json::array({enemyAnchor})}}));
    writeJson(levels / "empty.jsonc",
              baseLevelJson("empty", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "empty"},
                                 {"cityAnchors", Json::array()}}));
    writeJson(levels / "complete.jsonc",
              baseLevelJson("complete", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "complete"},
                                 {"cityAnchor", playerAnchor}}));
    writeJson(levels / "bad_element.jsonc",
              baseLevelJson("bad_element", kFixtureScenario,
                            Json{{"type", "captureCity"},
                                 {"description", "bad element"},
                                 {"cityAnchors", Json::array({enemyAnchor, "bad"})}}));

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error))
        << error;
    const lw::CampaignLevelContent* legacy = library.find("legacy");
    const lw::CampaignLevelContent* multiple = library.find("multiple");
    const lw::CampaignLevelContent* both = library.find("both");
    const lw::CampaignLevelContent* empty = library.find("empty");
    const lw::CampaignLevelContent* complete = library.find("complete");
    const lw::CampaignLevelContent* badElement = library.find("bad_element");
    ASSERT_NE(legacy, nullptr);
    ASSERT_NE(multiple, nullptr);
    ASSERT_NE(both, nullptr);
    ASSERT_NE(empty, nullptr);
    ASSERT_NE(complete, nullptr);
    ASSERT_NE(badElement, nullptr);

    ASSERT_TRUE(legacy->valid()) << legacy->level.loadError;
    EXPECT_EQ(legacy->level.objective.cityAnchors,
              (std::vector<int>{enemyAnchor}));
    ASSERT_TRUE(multiple->valid()) << multiple->level.loadError;
    EXPECT_EQ(multiple->level.objective.cityAnchors,
              (std::vector<int>{playerAnchor, enemyAnchor}));

    EXPECT_FALSE(both->valid());
    EXPECT_NE(both->level.loadError.find("同时使用"), std::string::npos);
    EXPECT_FALSE(empty->valid());
    EXPECT_NE(empty->level.loadError.find("至少需要一个"), std::string::npos);
    EXPECT_FALSE(complete->valid());
    EXPECT_NE(complete->level.loadError.find("已属于玩家一方"),
              std::string::npos);
    EXPECT_FALSE(badElement->valid());
    EXPECT_NE(badElement->level.loadError.find("整数"), std::string::npos);
}

TEST_F(CampaignFileTest, ScenarioValidationReportsDuplicateSeaAndPartialCities) {
    const lw::Config config = campaignConfig();
    const std::string levelName = "case.jsonc";
    const std::string scenarioName = "case.jsonc";
    writeJson(levels / levelName,
              baseLevelJson("case", scenarioName,
                            Json{{"type", "unify"}, {"description", "test"}}));

    const auto expectError = [&](const Json& scenario, const std::string& needle) {
        writeJson(scenarios / scenarioName, scenario);
        lw::CampaignLibrary library;
        std::string error;
        ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(), maps.string(),
                                 &error))
            << error;
        const lw::CampaignLevelContent* content = library.find("case");
        ASSERT_NE(content, nullptr);
        EXPECT_FALSE(content->valid());
        EXPECT_NE(content->level.loadError.find(needle), std::string::npos)
            << content->level.loadError;
    };

    Json duplicate = sampleScenario();
    auto& assignedCells = duplicate["factions"][0]["cells"];
    assignedCells.push_back(assignedCells[0].get<int>());
    expectError(duplicate, "重复的地块下标");

    auto seaDefinition = sampleMap;
    std::string error;
    constexpr int seaIndex = 0;
    seaDefinition.terrain[seaIndex] = lw::MapTerrain::Sea;
    ASSERT_TRUE(seaDefinition.saveToFile((maps / "sea_changed.landmap").string(), &error))
        << error;
    Json sea = sampleScenario();
    sea["map"] = "sea_changed.landmap";
    sea["factions"][0]["cells"].push_back(seaIndex);
    sea["mapFingerprint"] = lw::computeMapFingerprint(seaDefinition, config, &error);
    ASSERT_FALSE(sea["mapFingerprint"].get<std::string>().empty()) << error;
    expectError(sea, "海格");

    lw::MapDefinition partialMap;
    partialMap.cols = 31;
    partialMap.rows = 31;
    partialMap.terrain.assign(31 * 31, lw::MapTerrain::Land);
    const int partialAnchor = 15 * 31 + 15;
    const int secondAnchor = 5 * 31 + 5;
    partialMap.cities.push_back({9.0, partialAnchor, 0});
    partialMap.cities.push_back({9.0, secondAnchor, 0});
    ASSERT_TRUE(partialMap.saveToFile((maps / "partial.landmap").string(), &error)) << error;
    lw::Map partialParsed;
    partialParsed.configureCanonical(partialMap.tiling, partialMap.cols, partialMap.rows);
    partialParsed.setCityConfig(config.city);
    ASSERT_TRUE(partialParsed.loadFromDefinition(partialMap, &error)) << error;
    ASSERT_EQ(partialParsed.cityCount(), 2);
    const std::vector<int> firstCityCells = partialParsed.cityCells(partialParsed.city(0));
    const std::vector<int> secondCityCells = partialParsed.cityCells(partialParsed.city(1));
    ASSERT_GT(firstCityCells.size(), 1u);
    ASSERT_FALSE(secondCityCells.empty());
    Json partialScenario{
        {"format", "landwar.scenario"},
        {"version", 1},
        {"map", "partial.landmap"},
        {"mapFingerprint", lw::computeMapFingerprint(partialMap, config, &error)},
        {"factions",
         Json::array(
             {Json{{"id", 1}, {"cells", Json::array({firstCityCells.front()})},
                   {"capital", partialAnchor}},
              Json{{"id", 2}, {"cells", secondCityCells}, {"capital", secondAnchor}}})},
        {"alliances", Json::array()},
        {"units", Json::array()},
    };
    writeJson(levels / levelName,
              baseLevelJson("case", scenarioName,
                            Json{{"type", "unify"}, {"description", "test"}}));
    writeJson(scenarios / scenarioName, partialScenario);
    lw::CampaignLibrary library;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(), maps.string(),
                             &error))
        << error;
    const lw::CampaignLevelContent* content = library.find("case");
    ASSERT_NE(content, nullptr);
    EXPECT_FALSE(content->valid());
    EXPECT_NE(content->level.loadError.find("未完整指派"), std::string::npos)
        << content->level.loadError;
}

TEST_F(CampaignFileTest, ContentErrorsAreIsolatedPerLevel) {
    const lw::Config config = campaignConfig();
    writeJson(scenarios / "valid.jsonc", sampleScenario());
    writeJson(levels / "valid.jsonc",
              baseLevelJson("valid", "valid.jsonc",
                            Json{{"type", "unify"}, {"description", "valid"}}));
    writeJson(levels / "broken.jsonc",
              baseLevelJson("broken", "missing.jsonc",
                            Json{{"type", "unify"}, {"description", "broken"}}));

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error))
        << error;
    EXPECT_TRUE(library.graphError().empty()) << library.graphError();
    const lw::CampaignLevelContent* valid = library.find("valid");
    const lw::CampaignLevelContent* broken = library.find("broken");
    ASSERT_NE(valid, nullptr);
    ASSERT_NE(broken, nullptr);
    EXPECT_TRUE(valid->valid()) << valid->level.loadError;
    EXPECT_FALSE(broken->valid());
    EXPECT_NE(broken->level.loadError.find("missing.jsonc"), std::string::npos);
}

TEST_F(CampaignFileTest, MissingCoverKeepsSafeRelativePathForContentErrorUI) {
    const lw::Config config = campaignConfig();
    writeJson(scenarios / "cover.jsonc", sampleScenario());
    Json level = baseLevelJson("cover", "cover.jsonc",
                               Json{{"type", "unify"}, {"description", "cover"}});
    level["cover"] = "covers/missing-cover.png";
    writeJson(levels / "cover.jsonc", level);

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error))
        << error;
    const lw::CampaignLevelContent* content = library.find("cover");
    ASSERT_NE(content, nullptr);
    EXPECT_TRUE(content->valid()) << content->level.loadError;
    EXPECT_EQ(content->level.cover, "covers/missing-cover.png");
}

TEST_F(CampaignFileTest, ResourcePathsRejectWindowsDriveRelativeReferences) {
    const lw::Config config = campaignConfig();
    writeJson(scenarios / "valid.jsonc", sampleScenario());
    Json scenarioDriveRelative = baseLevelJson(
        "scenario_drive", "C:valid.jsonc",
        Json{{"type", "unify"}, {"description", "drive"}});
    writeJson(levels / "scenario_drive.jsonc", scenarioDriveRelative);

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error));
    const lw::CampaignLevelContent* scenarioContent = library.find("scenario_drive");
    ASSERT_NE(scenarioContent, nullptr);
    EXPECT_FALSE(scenarioContent->valid());
    EXPECT_NE(scenarioContent->level.loadError.find("路径必须是相对路径"),
              std::string::npos);

    Json coverDriveRelative = baseLevelJson(
        "cover_drive", "valid.jsonc",
        Json{{"type", "unify"}, {"description", "drive"}});
    coverDriveRelative["cover"] = "C:cover.png";
    writeJson(levels / "cover_drive.jsonc", coverDriveRelative);
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error));
    const lw::CampaignLevelContent* coverContent = library.find("cover_drive");
    ASSERT_NE(coverContent, nullptr);
    EXPECT_FALSE(coverContent->valid());
    EXPECT_NE(coverContent->level.loadError.find("路径必须是相对路径"),
              std::string::npos);
}

TEST_F(CampaignFileTest, HugeIntegersAreRejectedBeforeSignedNarrowing) {
    const lw::Config config = campaignConfig();
    const std::uint64_t huge = std::numeric_limits<std::uint64_t>::max();

    const auto expectLevelError = [&](const Json& level, const std::string& needle) {
        writeJson(levels / "huge.jsonc", level);
        lw::CampaignLibrary library;
        std::string error;
        ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                                 maps.string(), &error));
        ASSERT_FALSE(library.levels().empty());
        EXPECT_FALSE(library.levels().front().valid());
        EXPECT_NE(library.levels().front().level.loadError.find(needle), std::string::npos)
            << library.levels().front().level.loadError;
    };

    Json version = baseLevelJson("huge", "valid.jsonc",
                                 Json{{"type", "unify"}, {"description", "version"}});
    version["version"] = huge;
    expectLevelError(version, "version");

    Json anchor = baseLevelJson("huge", "valid.jsonc",
                                Json{{"type", "captureCity"},
                                     {"description", "anchor"},
                                     {"cityAnchor", huge}});
    expectLevelError(anchor, "cityAnchor");

    writeJson(scenarios / "valid.jsonc", sampleScenario());
    const auto expectScenarioError = [&](const Json& scenario, const std::string& needle) {
        writeJson(scenarios / "huge_scenario.jsonc", scenario);
        writeJson(levels / "huge.jsonc",
                  baseLevelJson("huge", "huge_scenario.jsonc",
                                Json{{"type", "unify"}, {"description", "scenario"}}));
        lw::CampaignLibrary library;
        std::string error;
        ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                                 maps.string(), &error));
        const lw::CampaignLevelContent* content = library.find("huge");
        ASSERT_NE(content, nullptr);
        EXPECT_FALSE(content->valid());
        EXPECT_NE(content->level.loadError.find(needle), std::string::npos)
            << content->level.loadError;
    };

    Json scenarioVersion = sampleScenario();
    scenarioVersion["version"] = huge;
    expectScenarioError(scenarioVersion, "version");

    Json factionId = sampleScenario();
    factionId["factions"][0]["id"] = huge;
    expectScenarioError(factionId, "signed 32-bit 范围");

    Json capital = sampleScenario();
    capital["factions"][0]["capital"] = huge;
    expectScenarioError(capital, "signed 32-bit 范围");

    Json techLevel = sampleScenario();
    techLevel["factions"][0]["techLevels"] = Json{{"throttle_normal", huge}};
    expectScenarioError(techLevel, "signed 32-bit 范围");

    Json cell = sampleScenario();
    cell["factions"][0]["cells"] = Json::array({huge});
    expectScenarioError(cell, "signed 32-bit 范围");

    Json alliance = sampleScenario();
    alliance["alliances"] = Json::array({Json::array({huge})});
    expectScenarioError(alliance, "signed 32-bit 范围");

    Json unitCell = sampleScenario();
    unitCell["units"] = Json::array({Json{{"faction", 1}, {"type", "normal"}, {"cell", huge}}});
    expectScenarioError(unitCell, "signed 32-bit 范围");
}

TEST_F(CampaignFileTest, EditorScenarioApiReturnsMismatchWithoutTemporaryJSON) {
    const lw::Config config = campaignConfig();
    auto definition = sampleMap;
    std::string error;
    const std::string currentFingerprint =
        lw::computeMapFingerprint(definition, config, &error);
    ASSERT_FALSE(currentFingerprint.empty()) << error;
    ASSERT_TRUE(definition.saveToFile((maps / "current.landmap").string(), &error)) << error;

    Json scenario = sampleScenario();
    scenario["map"] = "current.landmap";
    scenario["mapFingerprint"] = "0000000000000000";
    const fs::path scenarioPath = scenarios / "editable.jsonc";
    writeJson(scenarioPath, scenario);

    lw::ScenarioDefinition parsed;
    lw::ScenarioEditValidation validation;
    ASSERT_TRUE(lw::loadScenarioForEditing(scenarioPath.string(), config, parsed, &validation,
                                           &error, maps.string()))
        << error;
    EXPECT_TRUE(validation.fingerprintMismatch);
    EXPECT_EQ(validation.storedMapFingerprint, "0000000000000000");
    EXPECT_EQ(validation.currentMapFingerprint, currentFingerprint);
    ASSERT_FALSE(validation.warnings.empty());
    EXPECT_NE(validation.warnings.front().find("明确重绑"), std::string::npos);
    EXPECT_EQ(parsed.mapFingerprint, "0000000000000000");

    lw::ScenarioDefinition strict;
    EXPECT_FALSE(lw::loadScenario(scenarioPath.string(), config, strict, &error, maps.string()));
    EXPECT_NE(error.find("mapFingerprint"), std::string::npos);

    EXPECT_FALSE(lw::validateScenarioForEditing(config, parsed, true, &validation, &error));
    EXPECT_TRUE(validation.fingerprintMismatch);
    parsed.mapFingerprint = currentFingerprint;
    EXPECT_TRUE(lw::validateScenarioForEditing(config, parsed, true, &validation, &error))
        << error;
    EXPECT_FALSE(validation.fingerprintMismatch);
    EXPECT_TRUE(validation.warnings.empty());
}

TEST_F(CampaignFileTest, EditorScenarioApiReturnsDiagnosticsForInvalidatedCells) {
    const lw::Config config = campaignConfig();
    auto definition = sampleMap;
    std::string error;
    const std::string oldFingerprint =
        lw::computeMapFingerprint(definition, config, &error);
    ASSERT_FALSE(oldFingerprint.empty()) << error;

    constexpr int staleCell = 0;
    definition.terrain[staleCell] = lw::MapTerrain::Sea;
    ASSERT_TRUE(definition.saveToFile((maps / "changed.landmap").string(), &error)) << error;

    Json scenario = sampleScenario();
    scenario["map"] = "changed.landmap";
    scenario["mapFingerprint"] = oldFingerprint;
    scenario["factions"][0]["cells"].push_back(staleCell);
    const fs::path scenarioPath = scenarios / "stale_cells.jsonc";
    writeJson(scenarioPath, scenario);

    lw::ScenarioDefinition parsed;
    lw::ScenarioEditValidation validation;
    ASSERT_TRUE(lw::loadScenarioForEditing(scenarioPath.string(), config, parsed, &validation,
                                           &error, maps.string()))
        << error;
    EXPECT_TRUE(validation.fingerprintMismatch);
    const bool reportedSeaCell = std::any_of(
        validation.warnings.begin(), validation.warnings.end(),
        [](const std::string& warning) {
            return warning.find("海格") != std::string::npos;
        });
    EXPECT_TRUE(reportedSeaCell);

    lw::ScenarioDefinition strict;
    EXPECT_FALSE(lw::loadScenario(scenarioPath.string(), config, strict, &error, maps.string()));
    EXPECT_NE(error.find("mapFingerprint"), std::string::npos);
}

TEST_F(CampaignFileTest, GraphReportsDuplicateUnknownAndDuplicatePrerequisites) {
    const lw::Config config = campaignConfig();
    writeJson(levels / "a.jsonc",
              baseLevelJson("A", "missing.jsonc",
                            Json{{"type", "unify"}, {"description", "a"}},
                            {"missing", "missing"}));
    writeJson(levels / "b.jsonc",
              baseLevelJson("A", "missing.jsonc",
                            Json{{"type", "unify"}, {"description", "b"}},
                            {"A"}));

    lw::CampaignLibrary library;
    std::string error;
    ASSERT_TRUE(library.load(config, levels.string(), scenarios.string(),
                             maps.string(), &error));
    EXPECT_NE(library.graphError().find("重复的关卡 ID 'A'"), std::string::npos);
    EXPECT_NE(library.graphError().find("未知前置关卡 'missing'"), std::string::npos);
    EXPECT_NE(library.graphError().find("重复的前置关卡 'missing'"), std::string::npos);
    EXPECT_NE(library.graphError().find("自循环 'A'"), std::string::npos);
}

TEST(Campaign, MapFingerprintIgnoresSourceWhitespaceButDetectsContent) {
    lw::MapDefinition definition;
    std::string error;
    ASSERT_TRUE(lw::MapDefinition::loadFromFile("data/maps/edited.landmap", definition, &error))
        << error;
    const lw::Config config = campaignConfig();
    const std::string before = lw::computeMapFingerprint(definition, config, &error);
    ASSERT_FALSE(before.empty()) << error;
    lw::MapDefinition reformatted;
    ASSERT_TRUE(lw::MapDefinition::fromJson(definition.toJson(), reformatted, &error)) << error;
    EXPECT_EQ(before, lw::computeMapFingerprint(reformatted, config, &error));
    reformatted.terrain[0] = lw::MapTerrain::Swamp;
    EXPECT_NE(before, lw::computeMapFingerprint(reformatted, config, &error));
}

}  // namespace
