// test_options.cpp — 菜单选项（Options）、势力出场开关、产兵 AI 分派、--no-menu 单测（开发计划 P1）。
#include <gtest/gtest.h>

#include <cstdio>
#include <vector>

#include <entt/entt.hpp>

#include "core/Options.h"
#include "core/Simulation.h"
#include "replay/Cli.h"
#include "sim/components.h"
#include "sim/systems/ProductionSystem.h"
#include "TestUtil.h"

namespace {

using namespace lw;  // lw::comp::Position 等直接用 comp::

Config loadCfg() { return lwtest::loadCfg(); }

void clearArmies(lw::Simulation& sim) {
    auto& reg = sim.registry();
    std::vector<entt::entity> all;
    for (auto e : reg.view<comp::Position, comp::Collider>()) all.push_back(e);
    for (auto e : all) reg.destroy(e);
}

// ---- Options 序列化 / 校验 ----

TEST(Options, DefaultsAllEnabledDefaultAI) {
    lw::Options o;
    for (int i = 0; i < lw::kPlayerFactionCount; ++i) {
        EXPECT_TRUE(o.factions[static_cast<size_t>(i)].enabled) << "faction slot " << i;
        EXPECT_EQ(o.factions[static_cast<size_t>(i)].aiId, 0) << "faction slot " << i;
    }
    EXPECT_TRUE(o.map.file.empty());
    EXPECT_EQ(o.map.kind, lw::MapSelection::Kind::Random);
}

TEST(Options, ToJsonRoundTrip) {
    lw::Options a;
    a.factions[0].enabled = false;
    a.factions[3].aiId = 1;
    a.map.file = "data/map3.landmap";
    a.map.randomSeed = 1234u;
    a.map.kind = lw::MapSelection::Kind::Random;
    a.map.width = 88;
    a.map.height = 66;
    a.map.seaRatio = 0.55;
    a.map.mountainDensity = 0.12;
    a.map.cityDensity = 0.03;
    a.map.riverDensity = 0.0;  // 显式无河（河流系统 §9.1）
    a.map.forceCoast = true;

    const lw::Options b = lw::Options::loadFromJson(a.toJson());
    EXPECT_FALSE(b.factions[0].enabled);
    EXPECT_EQ(b.factions[3].aiId, 1);
    EXPECT_EQ(b.map.file, "data/map3.landmap");
    EXPECT_EQ(b.map.randomSeed, 1234u);
    EXPECT_EQ(b.map.kind, lw::MapSelection::Kind::Random);
    EXPECT_EQ(b.map.width, 88);
    EXPECT_EQ(b.map.height, 66);
    EXPECT_DOUBLE_EQ(b.map.seaRatio, 0.55);
    EXPECT_DOUBLE_EQ(b.map.mountainDensity, 0.12);
    EXPECT_DOUBLE_EQ(b.map.cityDensity, 0.03);
    EXPECT_DOUBLE_EQ(b.map.riverDensity, 0.0);
    EXPECT_TRUE(b.map.forceCoast);
    // 未改动的槽位保持默认。
    EXPECT_TRUE(b.factions[1].enabled);
    EXPECT_EQ(b.factions[1].aiId, 0);
}

TEST(Options, MapRandomParamsDefaultAndRoundTrip) {
    // 旧 options.json（无随机图参数键）→ 回退默认。
    lw::Options o = lw::Options::loadFromJson(R"({"map":{"kind":"file","file":"a.landmap"}})");
    EXPECT_EQ(o.map.width, 105);
    EXPECT_EQ(o.map.height, 95);
    EXPECT_DOUBLE_EQ(o.map.seaRatio, 0.40);
    EXPECT_DOUBLE_EQ(o.map.mountainDensity, 0.08);
    EXPECT_DOUBLE_EQ(o.map.cityDensity, 0.02);
    EXPECT_DOUBLE_EQ(o.map.riverDensity, 0.005);  // 河流系统 §9.1 菜单默认值（2026-09-25 下调）
    // 键严格对称 → 解析再序列化逐字节一致。
    const std::string j1 = o.toJson();
    const std::string j2 = lw::Options::loadFromJson(j1).toJson();
    EXPECT_EQ(j1, j2);
}

TEST(Options, MapSectionWithoutKindKeepsRandomDefault) {
    // L3：map 段存在但缺 kind 键时保持 MapSelection 默认 Random（不硬编码回退 "file"）。
    lw::Options o = lw::Options::loadFromJson(R"({"map":{"width":70}})");
    EXPECT_EQ(o.map.kind, lw::MapSelection::Kind::Random);
    EXPECT_EQ(o.map.width, 70);
}

TEST(Options, MissingFileFallsBackToDefaults) {
    const lw::Options o = lw::Options::loadFromFile("tests/data/nonexistent_options.json");
    for (int i = 0; i < lw::kPlayerFactionCount; ++i) {
        EXPECT_TRUE(o.factions[static_cast<size_t>(i)].enabled);
        EXPECT_EQ(o.factions[static_cast<size_t>(i)].aiId, 0);
    }
    EXPECT_TRUE(o.map.file.empty());
    EXPECT_EQ(o.map.kind, lw::MapSelection::Kind::Random);
}

TEST(Options, SaveThenLoadRoundTrip) {
    lw::Options a;
    a.factions[2].enabled = false;
    a.factions[5].aiId = 1;
    a.map.file = "data/map2.landmap";
    const std::string path = "tests/data/options_test.json";
    a.saveToFile(path);
    const lw::Options b = lw::Options::loadFromFile(path);
    EXPECT_FALSE(b.factions[2].enabled);
    EXPECT_EQ(b.factions[5].aiId, 1);
    EXPECT_EQ(b.map.file, "data/map2.landmap");
    std::remove(path.c_str());
}

TEST(Options, ValidatePlayerLimit) {
    lw::Options a;
    EXPECT_TRUE(a.validate());            // 无玩家 → 有效
    a.factions[0].aiId = 1;
    EXPECT_TRUE(a.validate());            // 一个玩家 → 有效
    a.factions[1].aiId = 1;
    std::string err;
    EXPECT_FALSE(a.validate(&err));       // 两个玩家 → 无效
    EXPECT_FALSE(err.empty());
}

TEST(Options, DynamicFactionSlotsRoundTrip) {
    lw::Options a;
    a.factions.resize(9);
    a.factions[8].factionId = 9;
    a.factions[8].enabled = true;
    a.factions[8].aiId = 1;
    const lw::Options b = lw::Options::loadFromJson(a.toJson());
    ASSERT_EQ(b.factions.size(), 9u);
    EXPECT_TRUE(b.factions[8].enabled);
    EXPECT_EQ(b.factions[8].aiId, 1);
}

// ---- Simulation::init(options)：势力出场开关 ----

TEST(OptionsSim, DisabledFactionHasNoCapitalAndStaysNeutral) {
    lw::Options opts;
    opts.factions[1].enabled = false;  // 势力2（下标1）禁用

    lw::Simulation a(loadCfg(), 42);
    ASSERT_TRUE(a.init(opts));
    lw::Simulation b(loadCfg(), 42);
    ASSERT_TRUE(b.init());  // 全启用对照

    // 禁用势力：alive=false、无城市、无领地。
    EXPECT_FALSE(a.faction(2).alive);
    EXPECT_EQ(a.faction(2).cityCount, 0);
    EXPECT_EQ(a.faction(2).landCount, 0);
    EXPECT_TRUE(b.faction(2).alive);
    EXPECT_EQ(b.faction(2).cityCount, 1);

    // 2026-10-04：首都放置统一后，只为**实际出场**的势力放置首都（旧实现固定放 8 个、
    // 禁用的那个留成中立城）。所以这里断言：禁用势力没有首都，且出场的 7 个首都全部被别人占有。
    EXPECT_EQ(a.selectedFactionIds().size(), 7u);
    EXPECT_EQ(a.map().capitalCount(), 7);
    for (int i = 0; i < a.map().capitalCount(); ++i) {
        const int idx = a.map().cellIndexAt(a.map().capitalX(i), a.map().capitalY(i),
                                             a.map().capitalB(i));
        ASSERT_GE(idx, 0);
        EXPECT_NE(a.map().atIndex(idx).belongi, 0) << "首都 " << i << " 应属于某个出场势力";
    }
    // 陆地总数由地图决定，与势力列表无关。
    int landA = 0, landB = 0;
    for (int i = 0; i < a.map().cellCount(); ++i)
        if (lwtest::cellIsLand(a.map().atIndex(i))) ++landA;
    for (int i = 0; i < b.map().cellCount(); ++i)
        if (lwtest::cellIsLand(b.map().atIndex(i))) ++landB;
    EXPECT_EQ(landA, landB);
    EXPECT_GE(a.map().totalCities(), a.map().capitalCount());
    EXPECT_GE(b.map().totalCities(), b.map().capitalCount());
}

TEST(OptionsSim, ConfiguredAdditionalFactionCanJoin) {
    const lw::Config cfg = loadCfg();
    ASSERT_GE(cfg.factions.size(), 10u);
    lw::Options opts;
    opts.factions.resize(cfg.factions.size() - 1);
    opts.factions.back().enabled = true;
    lw::Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(opts));
    ASSERT_EQ(sim.factionCount(), static_cast<int>(cfg.factions.size()));
    EXPECT_TRUE(sim.faction(9).alive);
    EXPECT_DOUBLE_EQ(sim.faction(9).bombRadiusBonus, 0.5);
}

TEST(OptionsSim, SelectedFactionOrderSupportsNonContiguousIds) {
    const lw::Config cfg = loadCfg();
    lw::Options opts;
    opts.factions = {{9, true, 0}, {1, true, 0}};
    lw::Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(opts));
    ASSERT_EQ(sim.selectedFactionIds(), (std::vector<int>{9, 1}));
    EXPECT_EQ(sim.map().capitalCount(), 2);
    EXPECT_EQ(sim.factionIdForTurnIndex(0) == 9 || sim.factionIdForTurnIndex(0) == 1, true);
}

TEST(OptionsSim, SameOptionsSameSeedDeterministic) {
    lw::Options opts;
    opts.factions[4].enabled = false;
    lw::Simulation a(loadCfg(), 7), b(loadCfg(), 7);
    ASSERT_TRUE(a.init(opts));
    ASSERT_TRUE(b.init(opts));
    EXPECT_EQ(a.map().capitalCount(), b.map().capitalCount());
    for (int i = 0; i < a.map().capitalCount(); ++i) {
        EXPECT_EQ(a.map().capitalX(i), b.map().capitalX(i)) << "capital " << i;
        EXPECT_EQ(a.map().capitalY(i), b.map().capitalY(i)) << "capital " << i;
    }
    EXPECT_EQ(a.map().totalCities(), b.map().totalCities());
}

TEST(OptionsSim, RemovingFactionChangesSelectedCapitalCount) {
    // 选入列表只保留实际参战势力，因此移除一个势力也减少一个首都槽位。
    lw::Options opts;
    opts.factions[2].enabled = false;
    lw::Simulation a(loadCfg(), 99), full(loadCfg(), 99);
    ASSERT_TRUE(a.init(opts));
    ASSERT_TRUE(full.init());
    EXPECT_EQ(a.selectedFactionIds().size(), 7u);
    EXPECT_EQ(full.selectedFactionIds().size(), 8u);
    EXPECT_EQ(a.map().capitalCount(), 7);
    EXPECT_EQ(full.map().capitalCount(), 8);
}

TEST(Options, AllianceRoundTripAndValidate) {
    lw::Options a;
    a.alliances = {{1, 3}, {2, 5, 7}, {}};  // 含空组（菜单未填完）
    const lw::Options b = lw::Options::loadFromJson(a.toJson());
    EXPECT_EQ(b.alliances, a.alliances);
    EXPECT_EQ(b.toJson(), a.toJson());  // 键严格对称
    EXPECT_TRUE(b.validate());

    // 重复入盟 → 无效。
    lw::Options dup;
    dup.alliances = {{1, 2}, {2, 3}};
    std::string err;
    EXPECT_FALSE(dup.validate(&err));
    EXPECT_FALSE(err.empty());

    // 未选势力入盟 → 无效。
    lw::Options unknown;
    unknown.factions.resize(2);  // 仅势力 1、2
    unknown.alliances = {{1, 8}};
    EXPECT_FALSE(unknown.validate(&err));

    // 势力 0（中立）入盟 → 无效。
    lw::Options neutral;
    neutral.alliances = {{0, 1}};
    EXPECT_FALSE(neutral.validate(&err));
}

TEST(OptionsSim, AllianceAssignsAllianceIdBeforeCapitals) {
    lw::Options opts;
    opts.alliances = {{1, 3}, {2, 5}, {}};
    lw::Simulation a(loadCfg(), 42), b(loadCfg(), 42);
    ASSERT_TRUE(a.init(opts));
    ASSERT_TRUE(b.init(opts));
    EXPECT_EQ(a.faction(1).allianceId, 0);
    EXPECT_EQ(a.faction(3).allianceId, 0);
    EXPECT_EQ(a.faction(2).allianceId, 1);
    EXPECT_EQ(a.faction(5).allianceId, 1);
    EXPECT_EQ(a.faction(4).allianceId, -1);  // 未入盟
    EXPECT_EQ(a.faction(0).allianceId, -1);  // 中立永不入盟
    // 联盟不引入额外 RNG：同选项同种子 → 首都位置一致。
    for (int i = 0; i < a.map().capitalCount(); ++i) {
        EXPECT_EQ(a.map().capitalX(i), b.map().capitalX(i));
        EXPECT_EQ(a.map().capitalY(i), b.map().capitalY(i));
    }
}

// ---- 产兵 AI 分派 ----

TEST(ProductionDispatch, PlayerAiStubProducesNothingDefaultAiProduces) {
    lw::Simulation sim(loadCfg(), 42);
    ASSERT_TRUE(sim.init());
    clearArmies(sim);
    auto& f = sim.faction(1);
    const int c1 = sim.map().addCity(1, lwtest::cellIndex(sim.map(), 10, 10));
    f.cityIds = {c1};
    f.cityCount = 1;
    f.economy = 6.0;
    f.producedCost.fill(0.0);
    f.armyCost.fill(1.0);

    f.aiId = 1;  // 玩家占位（P2 实现前不产兵）
    lw::ProductionSystem::produce(sim, 1);
    EXPECT_EQ(f.numArmyProduced, 0);
    EXPECT_DOUBLE_EQ(f.economy, 6.0);  // 未消耗

    f.aiId = 0;  // 默认 AI（公平调度堆）
    lw::ProductionSystem::produce(sim, 1);
    EXPECT_EQ(f.numArmyProduced, 6);
    EXPECT_DOUBLE_EQ(f.economy, 0.0);
}

// ---- CLI --no-menu ----

TEST(Cli, NoMenuFlagParses) {
    {
        char* argv[] = {const_cast<char*>("landwar"), const_cast<char*>("--no-menu")};
        const lw::CliOptions o = lw::parseCli(2, argv);
        EXPECT_TRUE(o.noMenu);
        EXPECT_FALSE(o.headless);  // --no-menu 不强制无头
    }
    {
        char* argv[] = {const_cast<char*>("landwar")};
        const lw::CliOptions o = lw::parseCli(1, argv);
        EXPECT_FALSE(o.noMenu);
    }
}

}  // namespace
