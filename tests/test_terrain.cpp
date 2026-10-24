// test_terrain.cpp — 地形系统（统一地形/沼泽/地形因子/子弹寿命/激光阻挡/城市权重/生成/编辑器）。
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "core/Config.h"
#include "core/Simulation.h"
#include "editor/MapEditorModel.h"
#include "sim/ProjectileTraversal.h"
#include "sim/components.h"
#include "sim/systems/MovementSystem.h"
#include "sim/systems/SpawnSystem.h"
#include "world/Map.h"
#include "world/MapGenerator.h"
#include "world/TerrainRules.h"
#include "TestUtil.h"

namespace {

using namespace lw;

TEST(Terrain, NamesCodesAndLandClassification) {
    EXPECT_STREQ(terrainName(MapTerrain::Sea), "sea");
    EXPECT_STREQ(terrainName(MapTerrain::Land), "land");
    EXPECT_STREQ(terrainName(MapTerrain::Mountain), "mountain");
    EXPECT_STREQ(terrainName(MapTerrain::Swamp), "swamp");
    for (const MapTerrain t :
         {MapTerrain::Sea, MapTerrain::Land, MapTerrain::Mountain, MapTerrain::Swamp}) {
        MapTerrain parsed;
        ASSERT_TRUE(terrainFromCode(terrainCode(t), parsed));
        EXPECT_EQ(parsed, t);
        ASSERT_TRUE(terrainFromName(terrainName(t), parsed));
        EXPECT_EQ(parsed, t);
    }
    EXPECT_FALSE(isLandTerrain(MapTerrain::Sea));
    EXPECT_TRUE(isLandTerrain(MapTerrain::Swamp));
}

TEST(Terrain, SpeedFactorsFollowTerrainAndThreshold) {
    Config cfg = lwtest::loadCfg();
    const int normal = static_cast<int>(ArmyType::normal);
    const int pioneer = static_cast<int>(ArmyType::pioneer);
    EXPECT_DOUBLE_EQ(terrainSpeedFactor(cfg, normal, MapTerrain::Land, cfg.army.baseSpeed), 1.0);
    EXPECT_DOUBLE_EQ(terrainSpeedFactor(cfg, normal, MapTerrain::Mountain, cfg.army.baseSpeed),
                     cfg.terrain.mountain.speedMult);
    EXPECT_DOUBLE_EQ(terrainSpeedFactor(cfg, pioneer, MapTerrain::Mountain, cfg.army.baseSpeed),
                     1.0);
    EXPECT_DOUBLE_EQ(terrainSpeedFactor(cfg, normal, MapTerrain::Sea, cfg.army.baseSpeed),
                     cfg.sea.seaSpeedMult);
    // 沼泽分档：比较的是无地形速度 v 与 v0×阈值，不是已减速的 actualSpeed。
    EXPECT_DOUBLE_EQ(terrainSpeedFactor(cfg, normal, MapTerrain::Swamp, cfg.army.baseSpeed),
                     cfg.terrain.swamp.speedMultFast);
    EXPECT_DOUBLE_EQ(
        terrainSpeedFactor(cfg, normal, MapTerrain::Swamp, cfg.army.baseSpeed * 0.999),
        cfg.terrain.swamp.speedMultSlow);
    // 相邻沼泽不累乘：同一因子只由当前格决定。
    EXPECT_DOUBLE_EQ(terrainSpeedFactor(cfg, normal, MapTerrain::Swamp, cfg.army.baseSpeed * 2.0),
                     cfg.terrain.swamp.speedMultFast);
}

TEST(Terrain, LandmapV3RoundTripsSwampAndCityMarks) {
    MapDefinition definition;
    definition.cols = 4;
    definition.rows = 3;
    definition.terrain.assign(12, MapTerrain::Land);
    definition.terrain[0] = MapTerrain::Sea;
    definition.terrain[5] = MapTerrain::Swamp;
    definition.terrain[7] = MapTerrain::Mountain;
    definition.cities = {{1.0, 5, 0}};
    definition.cityMarks = {2, 7};
    ASSERT_TRUE(definition.validate());
    const std::string path = lwtest::testArtifactPath("terrain_v3.landmap");
    ASSERT_TRUE(definition.saveToFile(path));
    MapDefinition restored;
    std::string error;
    ASSERT_TRUE(MapDefinition::loadFromFile(path, restored, &error)) << error;
    EXPECT_EQ(restored.terrain, definition.terrain);
    EXPECT_EQ(restored.cityMarks, definition.cityMarks);
    EXPECT_EQ(restored.cities.size(), 1u);
    EXPECT_NE(definition.toJson().find("\"version\": 3"), std::string::npos);
    std::remove(path.c_str());
}

TEST(Terrain, LandmapV2IsRejected) {
    const std::string json = R"({
      "format": "landwar.map", "version": 2, "tiling": "square",
      "cols": 2, "rows": 2,
      "terrain": ["LL", "LL"], "cities": []
    })";
    MapDefinition definition;
    std::string error;
    EXPECT_FALSE(MapDefinition::fromJson(json, definition, &error));
    EXPECT_FALSE(error.empty());
}

TEST(Terrain, RuntimeIgnoresUnresolvedCityMarks) {
    MapDefinition definition;
    definition.cols = 4;
    definition.rows = 4;
    definition.terrain.assign(16, MapTerrain::Land);
    definition.cityMarks = {0, 5, 10};
    lw::Map map;
    map.configureCanonical(TilingType::Square, 4, 4);
    std::string error;
    ASSERT_TRUE(map.loadFromDefinition(definition, &error)) << error;
    EXPECT_EQ(map.cityCount(), 0);
}

TEST(Terrain, RejectsCityMarkOnSea) {
    MapDefinition definition;
    definition.cols = 2;
    definition.rows = 2;
    definition.terrain = {MapTerrain::Land, MapTerrain::Sea, MapTerrain::Land,
                          MapTerrain::Land};
    definition.cityMarks = {1};
    std::string error;
    EXPECT_FALSE(definition.validate(&error));
    EXPECT_NE(error.find("sea"), std::string::npos);
}

// ---- 沼泽移动（同一时间预算模型）----
struct SwampWorld {
    Config cfg;
    Map map;
    lwtest::MockRng rng;
    std::vector<Faction> factions;
    std::vector<PendingSpawn> pending;
    std::vector<DeathEvent> deaths;
    entt::registry reg;
    SpatialHash hash;
    double goSeaProb = 1.0;
    int ttime = 0;

    SwampWorld() : cfg(lwtest::loadCfg()) {
        cfg.map.width = 6;
        cfg.map.height = 6;
        map.configure(cfg.map);
        factions.resize(static_cast<size_t>(kFactionTotal));
        for (int id = 0; id < kFactionTotal; ++id)
            factions[static_cast<size_t>(id)].initFromDef(cfg.factions[static_cast<size_t>(id)], cfg);
        for (int idx = 0; idx < map.cellCount(); ++idx) map.atIndex(idx).belongi = 1;
    }
};

MoveContext makeCtx(SwampWorld& w) {
    return MoveContext{w.map, w.factions, w.rng, w.pending, w.deaths, w.reg, w.hash,
                       w.goSeaProb, w.ttime, w.cfg};
}

entt::entity addArmy(SwampWorld& w, double x, double y, double baseSpeed) {
    auto e = w.reg.create();
    w.reg.emplace<comp::Position>(e, x, y);
    w.reg.emplace<comp::Velocity>(e, 0.0);
    w.reg.emplace<comp::Speed>(e, baseSpeed);
    w.reg.emplace<comp::BaseSpeed>(e, baseSpeed);
    w.reg.emplace<comp::FactionId>(e, 1);
    w.reg.emplace<comp::UnitType>(e, ArmyType::normal);
    w.reg.emplace<comp::Collider>(e, 1.1);
    w.reg.emplace<comp::LandHistory>(e, 0);
    w.reg.emplace<comp::MoveCarry>(e);
    w.reg.emplace<comp::AllyGate>(e);
    return e;
}

void moveOnce(SwampWorld& w, entt::entity e) {
    auto ctx = makeCtx(w);
    MovementSystem::moveArmy(ctx, e);
}

TEST(TerrainMove, SwampUsesFastOrSlowFactorAndNeverAccumulates) {
    SwampWorld w;
    w.map.atIndex(lwtest::cellIndex(w.map, 1, 1)).terrain = MapTerrain::Land;
    w.map.atIndex(lwtest::cellIndex(w.map, 2, 1)).terrain = MapTerrain::Swamp;
    w.map.atIndex(lwtest::cellIndex(w.map, 3, 1)).terrain = MapTerrain::Swamp;
    auto e = addArmy(w, 1.9, 1.9, w.cfg.army.baseSpeed);
    moveOnce(w, e);
    EXPECT_NEAR(w.reg.get<comp::Speed>(e).value,
                w.cfg.army.baseSpeed * w.cfg.terrain.swamp.speedMultFast, 1e-12);
    // 同速继续进下一格沼泽：不累乘（仍是快档因子）。
    moveOnce(w, e);
    EXPECT_NEAR(w.reg.get<comp::Speed>(e).value,
                w.cfg.army.baseSpeed * w.cfg.terrain.swamp.speedMultFast, 1e-12);
}

TEST(TerrainMove, SlowArmyUsesSlowFactorAndTechChangeReevaluatesImmediately) {
    SwampWorld w;
    w.map.atIndex(lwtest::cellIndex(w.map, 1, 1)).terrain = MapTerrain::Swamp;
    const double slowBase = w.cfg.army.baseSpeed * 0.5;
    auto e = addArmy(w, 1.5, 1.5, slowBase);
    moveOnce(w, e);  // 起点即沼泽：按无地形速度重算
    EXPECT_NEAR(w.reg.get<comp::Speed>(e).value,
                slowBase * w.cfg.terrain.swamp.speedMultSlow, 1e-12);
    // 科技把无地形速度抬过阈值 → 立即改用快档（不等跨格）。
    w.reg.get<comp::BaseSpeed>(e).value = w.cfg.army.baseSpeed * 1.1;
    moveOnce(w, e);
    EXPECT_NEAR(w.reg.get<comp::Speed>(e).value,
                w.cfg.army.baseSpeed * 1.1 * w.cfg.terrain.swamp.speedMultFast, 1e-12);
}

TEST(TerrainMove, LeavingSwampRestoresLandFactor) {
    SwampWorld w;
    w.map.atIndex(lwtest::cellIndex(w.map, 1, 1)).terrain = MapTerrain::Swamp;
    w.map.atIndex(lwtest::cellIndex(w.map, 2, 1)).terrain = MapTerrain::Land;
    auto e = addArmy(w, 1.9, 1.9, w.cfg.army.baseSpeed * 2.0);
    moveOnce(w, e);
    EXPECT_NEAR(w.reg.get<comp::Speed>(e).value, w.cfg.army.baseSpeed * 2.0, 1e-12);
}

// ---- 子弹地形寿命 / 阻挡（共享遍历）----
TEST(TerrainProjectile, MountainSegmentCostsDoubleLifespan) {
    Config cfg = lwtest::loadCfg();
    Map map;
    map.configureCanonical(TilingType::Square, 4, 2);
    for (int idx = 0; idx < map.cellCount(); ++idx) map.atIndex(idx).terrain = MapTerrain::Land;
    // 从山内出发（非山→山会被阻挡，无法测试山地寿命消耗）。
    map.atIndex(lwtest::cellIndex(map, 0, 0)).terrain = MapTerrain::Mountain;
    map.atIndex(lwtest::cellIndex(map, 1, 0)).terrain = MapTerrain::Mountain;
    double x = 0.5, y = 0.5;
    const auto onEnter = [](int) { return true; };
    const auto onFinish = [](double, double) { return true; };
    // 速度 0.5 U/tick，寿命 7 tick：山地 1.5 U（3 tick × 2）+ 陆地 0.5（1 tick）
    // → 恰好耗尽在 x=2.5；若山地按普通倍率，会飞得更远。
    double lifespan = 7.0;
    ProjectileTraversalResult result;
    for (int tick = 0; tick < 10; ++tick) {
        result = traverseProjectile(map, cfg, x, y, 0.0, 0.5, lifespan, onEnter, onFinish);
        lifespan = result.remainingLifespan;
        if (result.stop != ProjectileTraversalResult::Stop::Completed) break;
    }
    EXPECT_EQ(result.stop, ProjectileTraversalResult::Stop::LifeExhausted);
    EXPECT_NEAR(x, 2.5, 1e-9);
}

TEST(TerrainProjectile, FractionalLifespanExhaustionReturnsZero) {
    const Config cfg = lwtest::loadCfg();
    Map map;
    map.configureCanonical(TilingType::Square, 8, 2);
    for (const auto terrain : {MapTerrain::Sea, MapTerrain::Land,
                               MapTerrain::Mountain, MapTerrain::Swamp}) {
        for (int idx = 0; idx < map.cellCount(); ++idx) map.atIndex(idx).terrain = terrain;
        for (const double initialLife : {1e-13, 0.1, 1.1}) {
            for (const double speed : {0.0, 0.25, 1.0 / 6.0}) {
                SCOPED_TRACE(static_cast<int>(terrain));
                SCOPED_TRACE(initialLife);
                SCOPED_TRACE(speed);
                double x = 0.5, y = 0.5, lifespan = initialLife;
                ProjectileTraversalResult result;
                for (int tick = 0; tick < 3; ++tick) {
                    result = traverseProjectile(map, cfg, x, y, 0.0, speed, lifespan,
                                                 [](int) { return true; },
                                                 [](double, double) { return true; });
                    lifespan = result.remainingLifespan;
                    if (result.stop != ProjectileTraversalResult::Stop::Completed) break;
                }
                EXPECT_EQ(result.stop, ProjectileTraversalResult::Stop::LifeExhausted);
                EXPECT_DOUBLE_EQ(lifespan, 0.0);
                const double cost = projectileLifespanCostMult(cfg, terrain);
                EXPECT_NEAR(x, 0.5 + initialLife / cost * speed, 1e-9);
            }
        }
    }
}

TEST(TerrainProjectile, NonMountainToMountainBlockedAtBoundary) {
    Config cfg = lwtest::loadCfg();
    Map map;
    map.configureCanonical(TilingType::Square, 4, 2);
    for (int idx = 0; idx < map.cellCount(); ++idx) map.atIndex(idx).terrain = MapTerrain::Land;
    map.atIndex(lwtest::cellIndex(map, 1, 0)).terrain = MapTerrain::Mountain;
    double x = 0.5, y = 0.5;
    const auto onEnter = [](int) { return true; };
    const auto onFinish = [](double, double) { return true; };
    const auto result = traverseProjectile(map, cfg, x, y, 0.0, 2.0, 100.0, onEnter, onFinish);
    EXPECT_EQ(result.stop, ProjectileTraversalResult::Stop::Blocked);
    EXPECT_NEAR(x, 1.0, 1e-9);
}

TEST(TerrainProjectile, MountainToMountainPasses) {
    Config cfg = lwtest::loadCfg();
    Map map;
    map.configureCanonical(TilingType::Square, 4, 2);
    for (int idx = 0; idx < map.cellCount(); ++idx) map.atIndex(idx).terrain = MapTerrain::Mountain;
    double x = 1.5, y = 0.5;
    const auto onEnter = [](int) { return true; };
    const auto onFinish = [](double, double) { return true; };
    const auto result = traverseProjectile(map, cfg, x, y, 0.0, 2.0, 100.0, onEnter, onFinish);
    EXPECT_EQ(result.stop, ProjectileTraversalResult::Stop::Completed);
    EXPECT_GT(x, 2.0);
}

TEST(TerrainLaser, MountainBlocksAndDoesNotConquer) {
    Config cfg = lwtest::loadCfg();
    cfg.effect.laser.extendPerTick = 100;  // 首 tick 达到全长，专门测阻挡
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init());
    for (int idx = 0; idx < sim.map().cellCount(); ++idx) {
        auto& cell = sim.map().atIndex(idx);
        cell.terrain = MapTerrain::Land;
        cell.belongi = 1;
        cell.cityId = -1;
    }
    for (auto e : sim.registry().view<comp::Position, comp::Collider>())
        sim.registry().destroy(e);
    const int mountain = lwtest::cellIndex(sim.map(), 12, 10);
    sim.map().atIndex(mountain).terrain = MapTerrain::Mountain;
    sim.map().atIndex(mountain).belongi = 0;
    SpawnSystem::spawnCombatEffect(sim, 10.5, 10.5, 1, CombatEffectType::laser, 0.0,
                                   comp::Creator{10.5, 10.5, 1,
                                                 static_cast<int>(ArmyType::laser)});
    auto enemy = SpawnSystem::spawnArmy(sim, 20.5, 10.5, 2, ArmyType::normal);
    ASSERT_TRUE(enemy != entt::null);
    sim.tick();
    EXPECT_TRUE(sim.registry().valid(enemy)) << "被山挡住的激光不得命中更远的敌兵";
    EXPECT_EQ(sim.map().atIndex(mountain).belongi, 0) << "被挡山格不得被征服";
}

// ---- 城市地形权重（修复：权重必须参与概率抽样）----
TEST(TerrainCity, TerrainWeightChangesAnchorDistributionButNotTargetCount) {
    Config cfg = lwtest::loadCfg();
    const int cols = 30, rows = 20;
    Map map;
    map.configureCanonical(TilingType::Square, cols, rows);
    map.setCityConfig(cfg.city);
    for (int idx = 0; idx < map.cellCount(); ++idx) {
        int r = 0, c = 0, b = 0;
        map.geom().indexToRowCol(idx, r, c, b);
        map.atIndex(idx).terrain = (c % 2 == 0) ? MapTerrain::Mountain : MapTerrain::Land;
    }
    Config::Map mapCfg = cfg.map;
    mapCfg.cityTerrainWeight.land = 1.0;
    mapCfg.cityTerrainWeight.mountain = 0.0;
    mapCfg.cityTerrainWeight.swamp = 1.0;
    Rng rng(1234);
    map.populateRandomCities(rng, 0.10, mapCfg);
    ASSERT_GT(map.cityCount(), 0);
    int mountainAnchors = 0;
    for (const City& city : map.cities())
        if (map.atIndex(city.baseIndex).terrain == MapTerrain::Mountain) ++mountainAnchors;
    EXPECT_EQ(mountainAnchors, 0) << "权重 0 的锚点不得被选中";

    Map weighted;
    weighted.configureCanonical(TilingType::Square, cols, rows);
    weighted.setCityConfig(cfg.city);
    for (int idx = 0; idx < weighted.cellCount(); ++idx) {
        int r = 0, c = 0, b = 0;
        weighted.geom().indexToRowCol(idx, r, c, b);
        weighted.atIndex(idx).terrain = (c % 2 == 0) ? MapTerrain::Mountain : MapTerrain::Land;
    }
    mapCfg.cityTerrainWeight.mountain = 1.0;
    Rng rng2(1234);
    weighted.populateRandomCities(rng2, 0.10, mapCfg);
    int weightedMountain = 0;
    for (const City& city : weighted.cities())
        if (weighted.atIndex(city.baseIndex).terrain == MapTerrain::Mountain) ++weightedMountain;
    EXPECT_GT(weightedMountain, 0) << "权重 1.0 的山地锚点应实际出现";
}

// ---- 随机图沼泽阶段 ----
TEST(TerrainGen, SwampDensityZeroSkipsAndNonZeroProducesSwamp) {
    Config cfg = lwtest::loadCfg();
    MapGenParams none{48, 48, 0.3, 0.1, 0.02, 0.0, 0.0, false, TilingType::Square};
    MapDefinition noneDef;
    ASSERT_TRUE(MapGenerator::generate(7, none, noneDef, cfg.city, cfg.river.gen, cfg.map));
    for (const MapTerrain t : noneDef.terrain) EXPECT_NE(t, MapTerrain::Swamp);

    MapGenParams withSwamp = none;
    withSwamp.swampDensity = 0.25;
    MapDefinition a, b;
    ASSERT_TRUE(MapGenerator::generate(7, withSwamp, a, cfg.city, cfg.river.gen, cfg.map));
    ASSERT_TRUE(MapGenerator::generate(7, withSwamp, b, cfg.city, cfg.river.gen, cfg.map));
    EXPECT_EQ(a.toJson(), b.toJson()) << "同 seed/config/params 必须一致";
    int swamps = 0;
    for (int idx = 0; idx < static_cast<int>(a.terrain.size()); ++idx) {
        if (a.terrain[static_cast<size_t>(idx)] != MapTerrain::Swamp) continue;
        ++swamps;
        ASSERT_NE(a.terrain[static_cast<size_t>(idx)], MapTerrain::Sea);
        ASSERT_NE(a.terrain[static_cast<size_t>(idx)], MapTerrain::Mountain);
    }
    EXPECT_GT(swamps, 0);
    EXPECT_TRUE(a.cityMarks.empty());
}

TEST(TerrainGen, DensityExpandsWetlandWithoutChangingSeaMountainsOrRivers) {
    const Config cfg = lwtest::loadCfg();
    int totalSwamps = 0;
    for (int t = 0; t < kTilingTypeCount; ++t) {
        const auto tiling = static_cast<TilingType>(t);
        MapGenParams params{48, 48, 0.4, 0.08, 0.0, 0.005, 0.0, true, tiling};
        MapDefinition none, low, high;
        ASSERT_TRUE(MapGenerator::generate(42, params, none, cfg.city, cfg.river.gen, cfg.map));
        params.swampDensity = 0.08;
        ASSERT_TRUE(MapGenerator::generate(42, params, low, cfg.city, cfg.river.gen, cfg.map));
        params.swampDensity = 0.3;
        ASSERT_TRUE(MapGenerator::generate(42, params, high, cfg.city, cfg.river.gen, cfg.map));
        EXPECT_EQ(none.rivers, low.rivers);
        EXPECT_EQ(none.rivers, high.rivers);
        for (std::size_t i = 0; i < none.terrain.size(); ++i) {
            if (none.terrain[i] == MapTerrain::Sea || none.terrain[i] == MapTerrain::Mountain) {
                EXPECT_EQ(none.terrain[i], low.terrain[i]);
                EXPECT_EQ(none.terrain[i], high.terrain[i]);
            }
            if (low.terrain[i] == MapTerrain::Swamp) {
                ++totalSwamps;
                EXPECT_EQ(high.terrain[i], MapTerrain::Swamp);
            }
        }
    }
    EXPECT_GT(totalSwamps, 0);
}

TEST(TerrainGen, SwampQuotaUsesAllLandAndSkipsMountainsForAllTilings) {
    const Config cfg = lwtest::loadCfg();
    for (int t = 0; t < kTilingTypeCount; ++t) {
        const auto tiling = static_cast<TilingType>(t);
        SCOPED_TRACE(tilingName(tiling));
        MapGenParams params{32, 32, 0.6, 0.8, 0.0, 0.0, 0.0, false, tiling};
        MapDefinition base;
        ASSERT_TRUE(MapGenerator::generate(91, params, base, cfg.city, cfg.river.gen, cfg.map));
        const auto candidates = std::count(base.terrain.begin(), base.terrain.end(), MapTerrain::Land);
        const auto landCount = base.terrain.size()
            - std::count(base.terrain.begin(), base.terrain.end(), MapTerrain::Sea);
        for (const double density : {-0.1, 0.0, 0.0001, 0.08, 0.6, 1.0, 2.0}) {
            params.swampDensity = density;
            MapDefinition map;
            ASSERT_TRUE(MapGenerator::generate(91, params, map, cfg.city, cfg.river.gen, cfg.map));
            const auto actual = std::count(map.terrain.begin(), map.terrain.end(), MapTerrain::Swamp);
            const auto quota = std::llround(std::clamp(density, 0.0, 1.0) * landCount);
            EXPECT_EQ(actual, std::min(quota, static_cast<long long>(candidates))) << "density=" << density;
            for (std::size_t i = 0; i < base.terrain.size(); ++i) {
                if (base.terrain[i] != MapTerrain::Land) {
                    EXPECT_EQ(map.terrain[i], base.terrain[i]);
                }
            }
        }
    }
}

// 以所有山格边线段作独立暴力参照，验证 AABB 距离偏好确实把同数量的沼泽移向远山处。
double meanSwampDistanceToMountains(const MapDefinition& map) {
    const TilingGeom geom{map.tiling, map.cols, map.rows};
    std::vector<std::array<double, 4>> edges;
    for (int i = 0; i < geom.cellCount(); ++i) {
        if (map.terrain[static_cast<std::size_t>(i)] != MapTerrain::Mountain) continue;
        for (int k = 0; k < geom.neighborCount(i); ++k) {
            std::array<double, 4> edge{};
            if (geom.cellEdge(i, k, edge[0], edge[1], edge[2], edge[3])) edges.push_back(edge);
        }
    }
    double sum = 0.0;
    int count = 0;
    for (int i = 0; i < geom.cellCount(); ++i) {
        if (map.terrain[static_cast<std::size_t>(i)] != MapTerrain::Swamp) continue;
        double x = 0.0, y = 0.0;
        geom.cellCenter(i, x, y);
        double closest = std::numeric_limits<double>::infinity();
        for (const auto& e : edges) {
            const double dx = e[2] - e[0], dy = e[3] - e[1];
            const double length2 = dx * dx + dy * dy;
            const double t = length2 > 0.0
                ? std::clamp(((x - e[0]) * dx + (y - e[1]) * dy) / length2, 0.0, 1.0) : 0.0;
            closest = std::min(closest, std::hypot(x - e[0] - t * dx, y - e[1] - t * dy));
        }
        sum += closest;
        ++count;
    }
    return count > 0 ? sum / count : 0.0;
}

TEST(TerrainGen, MountainPreferenceMovesSwampsFartherAwayWithTheSameQuota) {
    Config cfg = lwtest::loadCfg();
    auto& gen = cfg.map.swampGen;
    gen.riverWeight = gen.seaWeight = gen.lowWeight = gen.flatWeight = 0.0;
    gen.environmentWeight = 4.0;
    gen.mountainRangeU = 12.0;
    for (const auto tiling : {TilingType::Square, TilingType::Hex, TilingType::Tri}) {
        SCOPED_TRACE(tilingName(tiling));
        const MapGenParams params{48, 48, 0.0, 0.15, 0.0, 0.0, 0.15, false, tiling};
        MapDefinition control, preferred;
        gen.mountainWeight = 0.0;
        ASSERT_TRUE(MapGenerator::generate(42, params, control, cfg.city, cfg.river.gen, cfg.map));
        gen.mountainWeight = 1.0;
        ASSERT_TRUE(MapGenerator::generate(42, params, preferred, cfg.city, cfg.river.gen, cfg.map));
        ASSERT_GT(std::count(control.terrain.begin(), control.terrain.end(), MapTerrain::Swamp), 0);
        EXPECT_EQ(std::count(control.terrain.begin(), control.terrain.end(), MapTerrain::Swamp),
                  std::count(preferred.terrain.begin(), preferred.terrain.end(), MapTerrain::Swamp));
        EXPECT_GT(meanSwampDistanceToMountains(preferred), meanSwampDistanceToMountains(control));
    }
    // 没有山时该项为常数，不应改变排名，也不能挡住沼泽生成。
    const MapGenParams noMountains{48, 48, 0.0, 0.0, 0.0, 0.0, 0.15, false, TilingType::Square};
    MapDefinition control, preferred;
    gen.mountainWeight = 0.0;
    ASSERT_TRUE(MapGenerator::generate(42, noMountains, control, cfg.city, cfg.river.gen, cfg.map));
    gen.mountainWeight = 1.0;
    ASSERT_TRUE(MapGenerator::generate(42, noMountains, preferred, cfg.city, cfg.river.gen, cfg.map));
    EXPECT_EQ(control.terrain, preferred.terrain);
}

TEST(TerrainGen, WetlandFormsPatchesAndCanExistWithoutWater) {
    const Config cfg = lwtest::loadCfg();
    int total = 0, isolated = 0;
    for (const auto tiling : {TilingType::Square, TilingType::Hex, TilingType::Tri}) {
        for (std::uint32_t seed = 0; seed < 4; ++seed) {
            const MapGenParams params{96, 96, 0.0, 0.08, 0.0, 0.0, 0.08, false, tiling};
            MapDefinition map;
            ASSERT_TRUE(MapGenerator::generate(seed, params, map, cfg.city, cfg.river.gen, cfg.map));
            const TilingGeom geom{tiling, map.cols, map.rows};
            for (int i = 0; i < geom.cellCount(); ++i) {
                ASSERT_NE(map.terrain[static_cast<std::size_t>(i)], MapTerrain::Sea);
                if (map.terrain[static_cast<std::size_t>(i)] != MapTerrain::Swamp) continue;
                ++total;
                bool adjacent = false;
                for (int k = 0; k < geom.neighborCount(i); ++k) {
                    const int nb = geom.neighbor(i, k);
                    if (nb >= 0 && map.terrain[static_cast<std::size_t>(nb)] == MapTerrain::Swamp)
                        adjacent = true;
                }
                if (!adjacent) ++isolated;
            }
        }
    }
    EXPECT_GT(total, 100);
    EXPECT_LT(isolated, total / 20) << "连续湿润场应以连片沼泽为主";
}

// ---- 编辑器双层 ----
TEST(TerrainEditor, SwampBrushKeepsCityLayerAndUndoRestoresBoth) {
    Config cfg = lwtest::loadCfg();
    editor::MapEditorModel model(TilingType::Square, 4, 4, cfg.city);
    ASSERT_EQ(model.floodFillTerrain(0, MapTerrain::Land), 16);
    ASSERT_TRUE(model.paintCell(0, MapTerrain::Swamp));
    ASSERT_TRUE(model.setCityMark(0));
    model.resolveCities();
    ASSERT_GE(model.resolvedCityIdAt(0), 0);
    EXPECT_EQ(model.terrainAt(0), MapTerrain::Swamp);
    EXPECT_TRUE(model.cityMarked(0));
    EXPECT_TRUE(model.undo());  // 撤销城市标记
    EXPECT_FALSE(model.cityMarked(0));
    EXPECT_TRUE(model.undo());  // 撤销沼泽笔
    EXPECT_EQ(model.terrainAt(0), MapTerrain::Land);
    EXPECT_TRUE(model.undo());  // 撤销陆地填充
    EXPECT_EQ(model.terrainAt(0), MapTerrain::Sea);

    // 填海与单点笔刷同样清城市标记与非法河边。
    model = editor::MapEditorModel(TilingType::Square, 4, 4, cfg.city);
    ASSERT_EQ(model.floodFillTerrain(0, MapTerrain::Land), 16);
    ASSERT_TRUE(model.setRiver(0, 3, true));
    ASSERT_TRUE(model.setCityMark(0));
    ASSERT_EQ(model.floodFillTerrain(0, MapTerrain::Sea), 16);
    EXPECT_TRUE(model.rivers().empty());
    EXPECT_FALSE(model.cityMarked(0));
}

}  // namespace
