// test_baseline.cpp — 带河/沼泽的地图摘要与模拟语义基线。
// 唯一场景与摘要实现见 BaselineUtil.h；取数入口为 BaselineReport.*。
#include <gtest/gtest.h>

#include "BaselineUtil.h"
#include "replay/Snapshot.h"

namespace {

void expectBaseline(lw::TilingType tiling, std::uint64_t expectedMap, std::uint64_t expectedState) {
    SCOPED_TRACE(lw::tilingName(tiling));
    const auto first = lwtest::runRandomBaseline(tiling);
    const auto second = lwtest::runRandomBaseline(tiling);
    EXPECT_EQ(first.mapHash, expectedMap);
    EXPECT_EQ(first.stateHash, expectedState);
    EXPECT_EQ(first.mapHash, second.mapHash);
    EXPECT_EQ(first.stateHash, second.stateHash);
}

// 2026-10-24：统一替换旧无沼泽基线。固定 hash 同时保护生成地图与 2500 tick 模拟状态。
TEST(Determinism, BaselineSquare_2500Ticks_WithSwampsAndRivers) {
    expectBaseline(lw::TilingType::Square, 0xf85cdfdc04cc4228ull, 0x872e77aaf316f316ull);
}

TEST(Determinism, BaselineHex_2500Ticks_WithSwampsAndRivers) {
    expectBaseline(lw::TilingType::Hex, 0x002e3f4e0243b6deull, 0x6d581dd816f415dfull);
}

TEST(Determinism, BaselineTri_2500Ticks_WithSwampsAndRivers) {
    expectBaseline(lw::TilingType::Tri, 0x60717538649a5cc3ull, 0x16ca67c321c8cd29ull);
}

// 全密铺确定性小参数快测：地图小、城密度低、tick 少。只为锁“同 seed 必同 hash”。
TEST(Determinism, SmallTiledAllTilingsSameSeedSameHash) {
    const std::vector<lw::TilingType> tilings = {
        lw::TilingType::Hex,       lw::TilingType::Tri,
        lw::TilingType::Arch33336, lw::TilingType::Arch33434,
        lw::TilingType::Arch3464,  lw::TilingType::Arch3636,
        lw::TilingType::Arch31212, lw::TilingType::Arch4612,
        lw::TilingType::Arch488,   lw::TilingType::Laves3636,
        lw::TilingType::Laves31212, lw::TilingType::Laves4612,
        lw::TilingType::Laves488,  lw::TilingType::Laves33434,
        lw::TilingType::Laves33336, lw::TilingType::Laves3464};
    for (lw::TilingType t : tilings) {
        lw::Config cfg = lwtest::loadCfg();
        cfg.map.tiling = lw::tilingName(t);
        // 城密度 0.02：2026-10-04 起首都只能落在已有城市上，密度太低会凑不齐 8 个首都。
        lw::MapGenParams gp{32, 32, 0.40, 0.05, 0.02, /*riverDensity=*/0.0, 0.0, false, t};
        lw::MapDefinition definition;
        ASSERT_TRUE(lw::MapGenerator::generate(777, gp, definition, cfg.city, cfg.river.gen, cfg.map));
        ASSERT_GE(definition.cities.size(), 8u) << lw::tilingName(t) << " 城太少，放不下 8 个首都";
        cfg.map.width = definition.cols;
        cfg.map.height = definition.rows;
        cfg.map.tiling = lw::tilingName(definition.tiling);
        lw::Simulation a(cfg, 777, 777);
        a.setMapDefinition(definition);
        ASSERT_TRUE(a.init());
        lw::Simulation b(cfg, 777, 777);
        b.setMapDefinition(std::move(definition));
        ASSERT_TRUE(b.init());
        for (int i = 0; i < 1000; ++i) { a.tick(); b.tick(); }
        EXPECT_EQ(lw::fnv1a64(lw::Snapshot::serialize(a)),
                  lw::fnv1a64(lw::Snapshot::serialize(b)))
            << "tiling " << lw::tilingName(t) << " 同 seed 哈希不一致";
    }
}

// 较高河密度的独立确定性护栏；同样启用沼泽。
TEST(Determinism, BaselineWithRivers_2500Ticks_SameSeedSameHash) {
    EXPECT_EQ(lwtest::runRandomBaseline(lw::TilingType::Square, 2500, 0.02).stateHash,
              lwtest::runRandomBaseline(lw::TilingType::Square, 2500, 0.02).stateHash);
}

TEST(Determinism, BaselineWithRiversHex_1000Ticks_SameSeedSameHash) {
    EXPECT_EQ(lwtest::runRandomBaseline(lw::TilingType::Hex, 1000, 0.02).stateHash,
              lwtest::runRandomBaseline(lw::TilingType::Hex, 1000, 0.02).stateHash);
}

// 先生成同一张带沼泽地图，再只删除河边，保证地形/城市完全相同，单独检验过河行为。
TEST(Determinism, RiversChangeSimulationOutcome) {
    const auto cfg = lwtest::loadCfg();
    const auto params = lwtest::baselineParams(cfg, lw::TilingType::Square, 0.02);
    lw::MapDefinition definition;
    ASSERT_TRUE(lw::MapGenerator::generate(42, params, definition, cfg.city, cfg.river.gen, cfg.map));
    ASSERT_FALSE(definition.rivers.empty());
    const auto withRivers = lwtest::runBaselineSimulation(cfg, definition, 1000);
    definition.rivers.clear();
    EXPECT_NE(withRivers, lwtest::runBaselineSimulation(cfg, std::move(definition), 1000));
}

}  // namespace
