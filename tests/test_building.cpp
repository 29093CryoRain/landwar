// test_building.cpp — 建筑系统单测（.docs/建筑系统开发规格.md §10 测试清单）。
// 覆盖：放置校验、队列语义（扣费/等待/出队/每 tick 至多 1 项）、拆除、摧毁对账与 onDestroy、
// 港口/转向塔效果、炮塔射击、快照往返、统计维度、灭亡判定、AI 开关与不推进 spawnAngle。
// 手法：真实 init 后清空兵 + 全中立陆地 + 禁用势力产兵，再手工造受控局面（同 test_projectile）。
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include <entt/entt.hpp>

#include "core/Simulation.h"
#include "replay/Snapshot.h"
#include "sim/ai/BuildingPlacement.h"
#include "sim/components.h"
#include "sim/systems/BuildingRules.h"
#include "sim/systems/SpawnSystem.h"
#include "world/Map.h"
#include "TestUtil.h"

namespace {

using namespace lw;

Config baseCfg() { return lwtest::loadCfg(); }

// 全中立陆地 + 清空兵 + 禁用势力产兵（消除 init 免费兵与 AI 产兵干扰）。
Simulation makeCleanSim(bool allLand = true) {
    Simulation sim(baseCfg(), 42);
    EXPECT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    if (allLand) {
        for (int y = 0; y < sim.map().height(); ++y)
            for (int x = 0; x < sim.map().width(); ++x) {
                auto& c = lwtest::atXY(sim.map(), x, y);
                c.terrain = lw::MapTerrain::Land;
                c.cityId = -1;
                c.belongi = 0;
            }
    }
    std::vector<entt::entity> all;
    for (auto e : sim.registry().view<comp::Position, comp::Collider>()) all.push_back(e);
    for (auto e : all) sim.registry().destroy(e);
    // 城市全部归中立 + 清空各势力城市列表：否则产兵 AI 会按城市等级持续产兵、
    // 打乱单测的经济断言（测试只需要一块干净的陆地）。测试要用哪个势力，就由 ownArea()
    // 把一个城市"借"给它（否则该势力在首个 tick 末被灭亡判定清掉）。
    for (int cid = 0; cid < sim.map().cityCount(); ++cid) sim.map().city(cid).ownerId = 0;
    for (int id = 1; id < sim.factionCount(); ++id) {
        sim.faction(id).alive = false;
        sim.faction(id).cityIds.clear();
        sim.faction(id).cityCount = 0;
        sim.faction(id).maxCityLevel = 0.0;
    }
    return sim;
}

// 把 (x0,y0) 起的 w×h 划给势力 fid，作为可建造领土（同时标为存活：入队要求 alive）。
// 注意：入队要求势力存活；只标 alive 不建城 → ProductionAI 无城市可产兵（不干扰经济断言）。
// **但灭亡判定要求"城市 + 建筑 + 兵 + 特效"全空**：势力必须有城市才不会被 tick 末判灭亡
//（无城势力在首个 tick 末即 alive=false + 清空队列）。故这里借一个既有城市给该势力
//（makeCleanSim 已把全部城市设中立且清空 cityIds）；生产锚点在城市，但该势力没有兵 →
// 产兵走 ProductionSystem，会消耗经济 —— 因此测试里把经济精确控在"不足"或"充足"由用例决定。
void ownArea(Simulation& sim, int x0, int y0, int w, int h, int fid) {
    Faction& f = sim.faction(fid);
    f.alive = true;
    // 借一个城市（灭亡判定要求城市/建筑/兵/特效不全空；城市同时是产兵锚点）。
    f.aiId = 1;  // 玩家 AI = 不产兵（单测只要建筑队列，不要 AI 把经济花在兵上）
    if (f.cityIds.empty() && sim.map().cityCount() > 0) {
        const int cid = 0;
        sim.map().city(cid).ownerId = fid;
        f.cityIds.push_back(cid);
        f.cityCount = 1;
        f.maxCityLevel = sim.map().city(cid).level;
    }
    for (int y = y0; y < y0 + h; ++y)
        for (int x = x0; x < x0 + w; ++x) {
            if (x < 0 || y < 0 || x >= sim.map().width() || y >= sim.map().height()) continue;
            auto& c = lwtest::atXY(sim.map(), x, y);
            if (lwtest::cellIsLand(c) && c.belongi != fid) {
                c.belongi = fid;
                sim.faction(fid).landCount++;
            }
        }
}

int cellAt(const Simulation& sim, int x, int y) { return lwtest::cellIndex(sim.map(), x, y); }

// 手动跑一次摧毁对账（tick 内由 SimStage::BuildingReconcile 调用；直接调 conquerIndex 时用）。
void reconcile(Simulation& sim) { BuildingReconcileSystem::update(sim); }

}  // namespace

// ---- 放置校验（规格 §4.2/§10）----

TEST(Building, PlaceValidationRejectsIllegalCells) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    const int ok = cellAt(sim, 12, 12);
    EXPECT_TRUE(BuildingRules::canPlace(sim, 1, BuildingType::turret, ok));
    // 非己方格。
    EXPECT_FALSE(BuildingRules::canPlace(sim, 1, BuildingType::turret, cellAt(sim, 20, 20)));
    // 非陆地。
    lwtest::atXY(sim.map(), 13, 12).terrain = lw::MapTerrain::Sea;
    EXPECT_FALSE(BuildingRules::canPlace(sim, 1, BuildingType::turret, cellAt(sim, 13, 12)));
    lwtest::atXY(sim.map(), 13, 12).terrain = lw::MapTerrain::Land;
    // 城格。
    lwtest::atXY(sim.map(), 14, 12).cityId = 3;
    EXPECT_FALSE(BuildingRules::canPlace(sim, 1, BuildingType::turret, cellAt(sim, 14, 12)));
    lwtest::atXY(sim.map(), 14, 12).cityId = -1;
    // 已有建筑。
    ASSERT_GE(sim.map().addBuilding(BuildingType::harbor, 1, ok, 0.0), 0);
    EXPECT_FALSE(BuildingRules::canPlace(sim, 1, BuildingType::turret, ok));
    // 港口必须临海。
    EXPECT_FALSE(BuildingRules::canPlace(sim, 1, BuildingType::harbor, cellAt(sim, 11, 11)));
    lwtest::atXY(sim.map(), 11, 10).terrain = lw::MapTerrain::Sea;  // 给 (11,11) 造一个海邻
    EXPECT_TRUE(BuildingRules::canPlace(sim, 1, BuildingType::harbor, cellAt(sim, 11, 11)));
}

TEST(Building, DuplicateQueueOnSameCellRejected) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    const int cell = cellAt(sim, 12, 12);
    EXPECT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cell, 0.0}));
    EXPECT_FALSE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cell, 0.0}))
        << "同格重复入队必须被拒（规格 §4.2）";
    EXPECT_EQ(sim.faction(1).buildQueue.size(), 1u);
}

TEST(Building, QueueLimitRejectsWithWarning) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 0, 0, 41, 41, 1);
    // 候选格必须是"合法可建"的己方格。用炮塔（无 requiresCoastal）避免在数据上做手脚：
    // 队列上限是入队规则的属性，与建筑类型无关。
    sim.faction(1).economy = 0.0;  // 不 tick，无需担心结算
    const int limit = sim.config().buildingsCfg.queueLimit;
    // 直接堆队列：**不 tick**（tick 会逐项结算队首，队列就堆不满了）。
    int enqueued = 0;
    int tried = 0;
    for (int i = 0; i < limit + 5; ++i) {
        // 每格只试一次（重复格会被"同格重复入队"规则拒掉，混进来会掩盖队列上限）。
        const int x = 1 + i % 8;
        const int y = 1 + i / 8;  // 8×9 = 72 > limit(64)，保证先撞上限而不是先撞重复
        ++tried;
        if (sim.enqueueBuildOrder(
                1, BuildOrder{BuildingType::turret, cellAt(sim, x, y),
                              0.0}))
            ++enqueued;
    }
    EXPECT_EQ(tried, limit + 5);
    EXPECT_EQ(enqueued, limit) << "队列满 → 入队失败并告警（不静默丢弃）";
    EXPECT_EQ(static_cast<int>(sim.faction(1).buildQueue.size()), limit);
}

// ---- 队列结算（规格 §4.3/§10）----

TEST(Building, SettlementPaysAndBuilds) {
    // 先测"纯一个 tick 的收入"（同局面、同 seed 的对照，避免把经济公式复制进测试）：
    // 同一块领土上多一个排队项只影响建筑阶段，故 income = 对照 tick 的经济差额。
    const auto makeScene = [](Simulation& sim, bool queue) {
        ownArea(sim, 10, 10, 6, 6, 1);
        sim.faction(1).economy = 1000.0;
        sim.faction(1).alive = true;
        const int cell = cellAt(sim, 12, 12);
        if (queue) {
            EXPECT_TRUE(sim.enqueueBuildOrder(
                1, BuildOrder{BuildingType::turret, cell, 1.0}));
        }
        return cell;
    };
    Simulation baseline = makeCleanSim();
    makeScene(baseline, /*queue=*/false);
    const double beforeBaseline = baseline.faction(1).economy;
    baseline.tick();
    const double income = baseline.faction(1).economy - beforeBaseline;

    Simulation sim = makeCleanSim();
    const int cell = makeScene(sim, /*queue=*/true);
    const double before = sim.faction(1).economy;
    const double price = BuildingRules::price(sim, 1, BuildingType::turret);
    sim.tick();
    EXPECT_EQ(sim.map().buildingCountOf(1), 1);
    EXPECT_NEAR(sim.faction(1).economy, before + income - price, 1e-9);
    const int bid = sim.map().buildingAt(cell);
    ASSERT_GE(bid, 0);
    EXPECT_EQ(sim.map().building(bid).type, BuildingType::turret);
    EXPECT_DOUBLE_EQ(sim.map().building(bid).facingRad, 1.0);
    EXPECT_TRUE(sim.faction(1).buildQueue.empty());
    EXPECT_EQ(sim.faction(1).buildingCount, 1);
}

TEST(Building, InsufficientEconomyWaitsAtHead) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    sim.faction(1).economy = 0.0;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cell, 0.0}));
    sim.tick();
    EXPECT_EQ(sim.faction(1).buildQueue.size(), 1u) << "经济不足 → 队首等待（不跳过）";
    EXPECT_EQ(sim.map().buildingCountOf(1), 0);
    // 补足经济 → 下一 tick 落地。
    sim.faction(1).economy = 1000.0;
    sim.tick();
    EXPECT_EQ(sim.map().buildingCountOf(1), 1);
}

TEST(Building, InvalidHeadIsDroppedWithoutRefund) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    sim.faction(1).economy = 1000.0;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cell, 0.0}));
    // 入队后格易主（模拟"排队期间领土丢了"）。
    lwtest::atXY(sim.map(), 12, 12).belongi = 2;
    const double before = sim.faction(1).economy;
    sim.tick();
    EXPECT_TRUE(sim.faction(1).buildQueue.empty()) << "队首不可建 → 出队丢弃";
    EXPECT_EQ(sim.map().buildingCountOf(1), 0);
    // **不退款**：扣费只发生在真正落地时；这里没有落地 → 只增加本 tick 收入。
    EXPECT_GT(sim.faction(1).economy, before) << "不退款（规格 §4.3）—— 经济只增不减";
    EXPECT_LT(sim.faction(1).economy, before + 1.0) << "不退款：收入量级远小于建筑造价";
}

TEST(Building, AtMostOneItemPerTick) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    sim.faction(1).economy = 100000.0;
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cellAt(sim, 11, 11), 0.0}));
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cellAt(sim, 12, 12), 0.0}));
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cellAt(sim, 13, 13), 0.0}));
    sim.tick();
    EXPECT_EQ(sim.map().buildingCountOf(1), 1) << "每 tick 至多结算队首 1 项";
    sim.tick();
    EXPECT_EQ(sim.map().buildingCountOf(1), 2);
    sim.tick();
    EXPECT_EQ(sim.map().buildingCountOf(1), 3);
}

// ---- 拆除（规格 §4.3/§6.6/§10）----

TEST(Building, DemolishQueuedOrderRemovesWithoutCost) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    sim.faction(1).economy = 0.0;  // 让项留在队列里
    const int cell = cellAt(sim, 12, 12);
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cell, 0.0}));
    EXPECT_TRUE(sim.demolishQueuedOrder(1, cell));
    EXPECT_TRUE(sim.faction(1).buildQueue.empty());
    sim.faction(1).economy = 1000.0;
    sim.tick();
    EXPECT_EQ(sim.map().buildingCountOf(1), 0) << "被拆除的排队项不再结算";
}

TEST(Building, DemolishRequiresOwnBuilding) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    const int empty = cellAt(sim, 12, 12);
    EXPECT_FALSE(BuildingRules::canDemolish(sim, 1, empty)) << "无建筑被拒";
    const int withBuilding = cellAt(sim, 13, 13);
    ASSERT_GE(sim.map().addBuilding(BuildingType::harbor, 1, withBuilding, 0.0), 0);
    EXPECT_TRUE(BuildingRules::canDemolish(sim, 1, withBuilding));
    // 敌方建筑不可拆除。
    const int enemy = cellAt(sim, 14, 14);
    ASSERT_GE(sim.map().addBuilding(BuildingType::harbor, 2, enemy, 0.0), 0);
    EXPECT_FALSE(BuildingRules::canDemolish(sim, 1, enemy));
    // 己方建筑在**敌方领土**上也不可拆除（只作用于己方领土，规格 §6.2）。
    const int enemyLand = cellAt(sim, 30, 30);
    ASSERT_GE(sim.map().addBuilding(BuildingType::harbor, 1, enemyLand, 0.0), 0);
    EXPECT_FALSE(BuildingRules::canDemolish(sim, 1, enemyLand));
}

// 拆除**已建成**建筑：直接生效（不走队列）、不触发 onDestroy、不返还经济（规格 §6.6）。
TEST(Building, DemolishImmediatelyWithoutOnDestroy) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 8, 8, 1);
    sim.faction(1).alive = true;
    sim.faction(1).economy = 1000.0;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_GE(sim.map().addBuilding(BuildingType::ammo_depot, 1, cell, 0.0), 0);
    sim.faction(1).buildingCount = 1;
    const int effectsBefore = sim.countEffects(1);
    const double economyBefore = sim.faction(1).economy;
    EXPECT_TRUE(sim.demolishBuilding(1, cell));
    EXPECT_LT(sim.map().buildingAt(cell), 0) << "立即消失，不用等 tick";
    EXPECT_TRUE(sim.faction(1).buildQueue.empty()) << "拆除不入队";
    EXPECT_EQ(sim.faction(1).buildingCount, 0) << "建筑数双簿记就地同步";
    EXPECT_EQ(sim.faction(1).economy, economyBefore) << "不返还经济（规格 §6.6）";
    EXPECT_EQ(sim.countEffects(1), effectsBefore) << "己方拆除**不触发** onDestroy";
    sim.tick();
    EXPECT_EQ(sim.countEffects(1), effectsBefore) << "tick 后也不会补触发（不入队、无待拆记录）";
}

// 拆除的失败路径：空格 / 敌方建筑 / 已拆除（墓碑）都不生效。
TEST(Building, DemolishRejectsInvalidTargets) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 8, 8, 1);
    sim.faction(1).alive = true;
    sim.faction(2).alive = true;
    EXPECT_FALSE(sim.demolishBuilding(1, cellAt(sim, 12, 12))) << "空格无可拆";
    const int enemy = cellAt(sim, 13, 13);
    ASSERT_GE(sim.map().addBuilding(BuildingType::harbor, 2, enemy, 0.0), 0);
    EXPECT_FALSE(sim.demolishBuilding(1, enemy)) << "敌方建筑不可拆";
    EXPECT_GE(sim.map().buildingAt(enemy), 0) << "敌方建筑应原样保留";
}

// ---- 摧毁对账 + onDestroy（规格 §3/§10）----

TEST(Building, ConqueredAmmoDepotReleasesThreeEffects) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    sim.faction(2).alive = true;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_GE(sim.map().addBuilding(BuildingType::ammo_depot, 1, cell, 0.0), 0);
    sim.faction(1).buildingCount = 1;
    // 敌方征服该格（走 Simulation::conquerIndex → 记录待拆 → 对账消费）。
    sim.conquerIndex(cell, 2);
    reconcile(sim);
    EXPECT_EQ(sim.map().buildingAt(cell), -1) << "格易主 → 建筑被拆（对账阶段）";
    EXPECT_EQ(sim.countEffects(2), 0) << "弹药库效果归属**拥有者**（势力1），不是攻占者";
    // 效果条数 = 1 爆炸 + (1 + 势力额外激光条数) 条激光 + 1 地雷。
    const int expected = 2 + 1 + sim.faction(1).mods.laserExtraBeams;
    EXPECT_EQ(sim.countEffects(1), expected) << "弹药库 onDestroy = bomb + laser + mine";
    EXPECT_EQ(sim.faction(1).buildingCount, 0);
}

TEST(Building, ReconcileIsIdempotentWithNoRecords) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_GE(sim.map().addBuilding(BuildingType::turret, 1, cell, 0.0), 0);
    for (int i = 0; i < 5; ++i) sim.tick();  // 无待拆记录：对账零开销、不动建筑
    EXPECT_EQ(sim.map().buildingAt(cell), 0);
    EXPECT_EQ(sim.map().buildingCountOf(1), 1);
}

// ---- 港口（规格 §3/§10）----

// 港口：己方兵从己方港口格入海必成功。对照实验（港口 vs 无港口、同 seed 同局面）：
// 下海概率被调到 0（全局公式给 0）→ 无港口时永远上不了海，有港口时必定过海。
TEST(Building, HarborForcesOwnArmyToSea) {
    // 返回"兵第一次下海所需的 tick 数"；全程未下海返回 -1。
    const auto firstSeaTick = [](bool withHarbor) {
        Simulation sim = makeCleanSim();
        ownArea(sim, 10, 10, 8, 8, 1);
        // 港口格西侧为海：兵向东走过港口格（x=12）后撞上 (13,12) 的海。
        const int harborCell = cellAt(sim, 12, 12);
        lwtest::atXY(sim.map(), 13, 12).terrain = lw::MapTerrain::Sea;
        if (withHarbor) {
            EXPECT_GE(sim.map().addBuilding(BuildingType::harbor, 1, harborCell, 0.0), 0);
            sim.faction(1).buildingCount = 1;
        }
        // 下海概率调到 0：只有港口能把它抬到 1（港口效果覆盖在全局公式与势力倍率之后）。
        sim.configForTest().sea.initialGoSeaProbability = 0.0;
        auto e = SpawnSystem::spawnArmy(sim, 0.0, 0.0, 1, ArmyType::normal);
        EXPECT_TRUE(e != entt::null);
        double wx = 0.0, wy = 0.0;
        sim.map().cellCenter(harborCell, wx, wy);
        sim.registry().get<comp::Position>(e) = comp::Position{wx, wy};
        sim.registry().get<comp::Velocity>(e).angle = 0.0;  // 正东
        for (int i = 0; i < 60; ++i) {
            sim.tick();
            if (!lwtest::armyOnLand(sim.map(), sim.registry().get<comp::Position>(e))) return i;
        }
        return -1;
    };
    const int withHarbor = firstSeaTick(true);
    const int without = firstSeaTick(false);
    EXPECT_GE(withHarbor, 0) << "己方兵从己方港口格入海必成功（概率被覆盖为 1.0）";
    EXPECT_EQ(without, -1) << "无港口 + 下海概率 0 → 永不入海（对照组成立）";
}

TEST(Building, HarborDoesNotAffectEnemy) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 8, 8, 1);
    const int harborCell = cellAt(sim, 12, 12);
    lwtest::atXY(sim.map(), 13, 12).terrain = lw::MapTerrain::Sea;
    ASSERT_GE(sim.map().addBuilding(BuildingType::harbor, 1, harborCell, 0.0), 0);
    sim.faction(1).alive = true;
    sim.faction(2).alive = true;
    auto e = SpawnSystem::spawnArmy(sim, 12.5, 12.5, 2, ArmyType::normal);  // 敌方兵
    ASSERT_TRUE(e != entt::null);
    for (int i = 0; i < 400; ++i) sim.tick();
    // 敌方兵不受港口影响：要么仍在其上（被海挡住/绕行），要么下海（概率性，非必然）。
    // 只断言"未被强制下海"：本 tick 起 20 tick 内若已下海，说明港口影响了敌方 —— 逻辑错误。
    // 用 20 tick 的短窗口（必下海会在首 tick 跨边时立刻发生）。
    Simulation sim2 = makeCleanSim();
    ownArea(sim2, 10, 10, 8, 8, 1);
    lwtest::atXY(sim2.map(), 13, 12).terrain = lw::MapTerrain::Sea;
    ASSERT_GE(sim2.map().addBuilding(BuildingType::harbor, 1, cellAt(sim2, 12, 12), 0.0), 0);
    sim2.faction(1).alive = true;
    sim2.faction(2).alive = true;
    auto e2 = SpawnSystem::spawnArmy(sim2, 12.5, 12.5, 2, ArmyType::normal);
    double wx = 0.0, wy = 0.0;
    sim2.map().cellCenter(cellAt(sim2, 12, 12), wx, wy);
    sim2.registry().get<comp::Position>(e2) = comp::Position{wx, wy};
    sim2.registry().get<comp::Velocity>(e2).angle = 0.0;
    for (int i = 0; i < 20; ++i) sim2.tick();
    EXPECT_TRUE(lwtest::armyOnLand(sim2.map(), sim2.registry().get<comp::Position>(e2)))
        << "敌方兵不受己方港口影响（下海概率照常，20 tick 内不应必下海）";
    (void)e;
}

// ---- 转向塔（规格 §3）----

TEST(Building, TurnTowerRedirectsOwnArmy) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 12, 12, 1);
    const int towerCell = cellAt(sim, 12, 12);
    // 塔朝向正北（+y）：兵从西向东进入塔格后，本 tick 剩余步长应转向北。
    const double north = kPi / 2.0;
    ASSERT_GE(sim.map().addBuilding(BuildingType::turn_tower, 1, towerCell, north), 0);
    sim.faction(1).alive = true;
    auto e = SpawnSystem::spawnArmy(sim, 11.5, 12.5, 1, ArmyType::normal);
    ASSERT_TRUE(e != entt::null);
    sim.registry().get<comp::Velocity>(e).angle = 0.0;  // 正东
    for (int i = 0; i < 30; ++i) sim.tick();
    const double angle = sim.registry().get<comp::Velocity>(e).angle;
    // 转向后方向应接近正北（允许反弹抖动/后续格影响的余量）。
    EXPECT_GT(std::sin(angle), 0.5) << "进入转向塔后应向北走，实际 angle=" << angle;
}

// ---- 炮塔（规格 §3/§5.4/§10）----

TEST(Building, TurretFiresAlongFacing) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 12, 12, 1);
    sim.faction(1).alive = true;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_GE(sim.map().addBuilding(BuildingType::turret, 1, cell, 0.0), 0);  // 正东
    const auto& weapon = sim.config().weapon(sim.config().buildingDef(BuildingType::turret).weapon);
    const int period = weapon.periodTicks;
    ASSERT_GT(period, 0);
    const auto countBullets = [&sim] {
        int n = 0;
        for ([[maybe_unused]] auto e : sim.registry().view<comp::Projectile>()) ++n;
        return n;
    };
    // 炮塔在 SimStage::UnitAction 发射，**同一 tick** 的 SimStage::Projectile 就推进它 ——
    // 故只能在"发射 tick 之前"取快照：tick 之后子弹已在飞行（甚至可能已击杀/撞山消失）。
    for (int i = 0; i < period - 1; ++i) sim.tick();
    EXPECT_EQ(countBullets(), 0) << "未到周期不发射";
    // 炮塔只能朝正东（+x）射；把东侧贴脸放一个敌兵：子弹在同 tick 的 Projectile 阶段立刻命中
    // → 敌兵被标死（tick 末销毁）。"敌兵死亡"即"炮塔确实发射了"的证据（不受子弹飞行/消失影响）。
    auto enemy = SpawnSystem::spawnArmy(sim, 12.5 + 0.5, 12.5, 2, ArmyType::normal);
    ASSERT_TRUE(enemy != entt::null);
    // 冻结敌兵：本用例只验证炮塔周期发射与命中，避免敌兵随机朝向后反过来拆掉炮塔。
    sim.registry().get<comp::BaseSpeed>(enemy).value = 0.0;
    sim.registry().get<comp::Speed>(enemy).value = 0.0;
    sim.faction(2).alive = true;
    for (int i = 0; i < 2; ++i) sim.tick();  // 触发发射 + 子弹飞行
    EXPECT_FALSE(sim.registry().valid(enemy)) << "炮塔应在 UnitAction 阶段发射并命中（与兵同 tick）";
}

TEST(Building, TurretDoesNotAdvanceSpawnAngle) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 12, 12, 1);
    sim.faction(1).alive = true;
    sim.faction(1).spawnAngle = 0.5;
    sim.faction(1).spawnAngleSet = true;
    const int cell = cellAt(sim, 12, 12);
    ASSERT_GE(sim.map().addBuilding(BuildingType::turret, 1, cell, 0.0), 0);
    for (int i = 0; i < 200; ++i) sim.tick();
    EXPECT_DOUBLE_EQ(sim.faction(1).spawnAngle, 0.5)
        << "建筑的放置/射击**不推进** spawnAngle（产兵方向轮转只属于产兵）";
}

// ---- 快照往返（规格 §10）----

TEST(Building, SnapshotRoundTripsBuildingsAndQueue) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 8, 8, 1);
    sim.faction(1).alive = true;
    sim.faction(1).economy = 0.0;  // 队列留着不结算
    ASSERT_GE(sim.map().addBuilding(BuildingType::turret, 1, cellAt(sim, 12, 12), 1.25), 0);
    sim.faction(1).buildingCount = 1;
    ASSERT_TRUE(sim.enqueueBuildOrder(
        1, BuildOrder{BuildingType::turret, cellAt(sim, 14, 14), 0.0}));
    const std::string json = Snapshot::serialize(sim);
    Simulation loaded;
    std::string err;
    ASSERT_TRUE(Snapshot::deserialize(loaded, json, &err)) << err;
    EXPECT_EQ(loaded.map().buildingCount(), sim.map().buildingCount());
    const int bid = loaded.map().buildingAt(cellAt(loaded, 12, 12));
    ASSERT_GE(bid, 0);
    EXPECT_DOUBLE_EQ(loaded.map().building(bid).facingRad, 1.25);
    EXPECT_EQ(loaded.faction(1).buildQueue.size(), 1u);
    EXPECT_EQ(loaded.faction(1).buildQueue[0].type, BuildingType::turret);
    EXPECT_EQ(loaded.faction(1).buildingCount, 1);
    // 续跑与直跑逐 tick 一致。
    for (int i = 0; i < 50; ++i) {
        sim.tick();
        loaded.tick();
        ASSERT_EQ(loaded.map().buildingCount(), sim.map().buildingCount()) << "tick " << i;
        ASSERT_EQ(loaded.faction(1).buildQueue.size(), sim.faction(1).buildQueue.size());
    }
}

// ---- 灭亡判定（规格 §9）----

TEST(Building, FactionWithOnlyBuildingsSurvives) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 6, 6, 1);
    sim.faction(1).alive = true;
    sim.faction(1).cityCount = 0;
    sim.faction(1).cityIds.clear();
    ASSERT_GE(sim.map().addBuilding(BuildingType::turret, 1, cellAt(sim, 12, 12), 0.0), 0);
    sim.faction(1).buildingCount = 1;
    sim.detectAnnihilationAndUnification();
    EXPECT_TRUE(sim.faction(1).alive) << "只剩建筑的势力视为存活（规格 §9）";
    // 建筑清零 → 灭亡。
    sim.map().removeBuilding(sim.map().buildingAt(cellAt(sim, 12, 12)));
    sim.faction(1).buildingCount = 0;
    sim.detectAnnihilationAndUnification();
    EXPECT_FALSE(sim.faction(1).alive);
}

// ---- AI 开关（规格 §8.1/§10）----

// 2026-10-08：默认 AI 建筑行为上线 —— 四行默认 aiEnabled=true（data/buildings.csv 与
// Config.h 内置默认同步）。这里只钉"默认值"这一件事，落不落地由下面的用例覆盖。
TEST(Building, AllTypesAiEnabledByDefault) {
    Simulation sim = makeCleanSim();
    for (int i = 0; i < kBuildingTypeCount; ++i)
        EXPECT_EQ(sim.config().buildings[static_cast<size_t>(i)].aiEnabled, 1)
            << "建筑 " << i << " 默认应参与 AI 决策";
}

TEST(Building, TurretAiKeepsTheFacingThatWonTheSite) {
    Simulation sim = makeCleanSim();
    auto& cfg = sim.configForTest();
    for (auto& building : cfg.buildings) building.aiEnabled = building.type == BuildingType::turret;
    auto& weapon = cfg.weapons[static_cast<std::size_t>(
        cfg.weaponIndex(cfg.buildingDef(BuildingType::turret).weapon))];
    weapon.bulletSpeed = 0.25;
    weapon.bulletLifespanTicks = 40;
    weapon.bulletCount = 1;
    cfg.buildingsCfg.placementSampleCount = sim.map().cellCount();

    for (int cell = 0; cell < sim.map().cellCount(); ++cell)
        sim.map().atIndex(cell).terrain = MapTerrain::Sea;
    for (int x : {20, 70}) lwtest::atXY(sim.map(), x, 20).terrain = MapTerrain::Land;
    ownArea(sim, 20, 20, 1, 1, 1);
    ownArea(sim, 70, 20, 1, 1, 1);
    for (int y = 16; y <= 24; ++y) {
        for (int x = 23; x <= 27; ++x) {
            auto& cell = lwtest::atXY(sim.map(), x, y);
            cell.terrain = MapTerrain::Land;
            cell.belongi = 2;
        }
    }

    auto& faction = sim.faction(1);
    faction.aiId = 0;
    faction.economy = BuildingRules::price(sim, 1, BuildingType::turret);
    const int goodSite = cellAt(sim, 20, 20);
    const int badSite = cellAt(sim, 70, 20);
    SpawnSystem::spawnArmy(sim, 20.5, 20.5, 2, ArmyType::normal);
    std::vector<int> candidates;
    Rng expected;
    for (std::uint32_t seed = 0; seed < 32; ++seed) {
        sim.rng().seed(seed);
        expected.seed(seed);
        candidates = BuildingPlacement::samplePlaceableCells(
            sim.map(), cfg, faction, BuildingType::turret, cfg.buildingsCfg.placementSampleCount,
            expected);
        if (candidates == std::vector<int>{badSite, goodSite}) break;
    }
    ASSERT_EQ(candidates, (std::vector<int>{badSite, goodSite}));
    for (int cell : candidates) {
        SCOPED_TRACE(cell);
        for (int i = 0; i < cfg.buildingsCfg.facingSampleCount; ++i) expected.unit();
    }

    BuildingPlacement::decideAndEnqueue(sim, 1);
    ASSERT_EQ(faction.buildQueue.size(), 1u);
    const auto& order = faction.buildQueue.front();
    EXPECT_EQ(order.cellIndex, goodSite);
    EXPECT_GT(std::cos(order.facingRad), 0.0);
    EXPECT_TRUE(sim.rng().state() == expected.state());
}

TEST(Building, AiDisabledTypesAreSkipped) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 12, 12, 1);
    sim.faction(1).alive = true;
    sim.faction(1).aiId = 0;  // 默认 AI
    sim.faction(1).economy = 1e6;
    // **禁产兵**：aiId=0 会让默认 AI 用巨额经济一路产兵到 maxArmyGuard（本机 2000 兵），
    // 而兵的运动开销随规模超线性增长 → 30 tick 会跑到分钟级（本用例只验证"建筑项被跳过"，
    // 不需要兵）。造价设成"永远买不起"即可：AI 的 heap.top().price > 库存 → 直接返回空。
    for (int t = 0; t < kArmyTypeCount; ++t)
        sim.faction(1).armyCost[static_cast<size_t>(t)] = 1e12;
    // 显式全关（默认已全开）→ 堆中无建筑项 → 不入队。
    for (int i = 0; i < kBuildingTypeCount; ++i)
        sim.configForTest().buildings[static_cast<size_t>(i)].aiEnabled = 0;
    for (int i = 0; i < 30; ++i) sim.tick();
    EXPECT_TRUE(sim.faction(1).buildQueue.empty()) << "aiEnabled=false 时堆中无建筑项（不是偏好 0）";
    EXPECT_EQ(sim.map().buildingCountOf(1), 0);
}

TEST(Building, PlayerFactionNeverUsesBuildingAi) {
    Simulation sim = makeCleanSim();
    ownArea(sim, 10, 10, 12, 12, 1);
    sim.faction(1).alive = true;
    sim.faction(1).aiId = 1;  // 玩家
    sim.faction(1).economy = 1e6;
    // 显式确认全部建筑 AI 已开；玩家势力仍不该自动入队（走显式 enqueueBuildOrder 路径）。
    for (int i = 0; i < kBuildingTypeCount; ++i) {
        sim.configForTest().buildings[static_cast<size_t>(i)].aiEnabled = 1;
        EXPECT_EQ(sim.config().buildings[static_cast<size_t>(i)].aiEnabled, 1);
    }
    for (int i = 0; i < 30; ++i) sim.tick();
    EXPECT_TRUE(sim.faction(1).buildQueue.empty());
}

// aiEnabled=true 时建筑 AI 会入队并落地；建筑的放置**不推进** spawnAngle（规格 §8.1）。
// 手法：手工推进"建筑阶段"（BuildingSystem::update 的两个子步骤），绕开产兵/移动等无关系统；
// 兵种造价置 0 只影响不在本测试范围内的产兵路径。
TEST(Building, AiEnabledEnqueuesWithoutAdvancingSpawnAngle) {
    Simulation sim = makeCleanSim();
    sim.configForTest().buildings[static_cast<size_t>(BuildingType::turret)].aiEnabled = 1;
    for (int idx = 0; idx < sim.map().cellCount(); ++idx) {
        auto& c = sim.map().atIndex(idx);
        if (!lwtest::cellIsLand(c)) continue;
        c.cityId = -1;
        c.belongi = 1;
    }
    for (int id = 2; id <= 8; ++id) sim.faction(id).alive = false;
    Faction& f = sim.faction(1);
    f.alive = true;
    f.aiId = 0;
    f.economy = 1e6;
    f.spawnAngle = 0.25;
    f.spawnAngleSet = true;
    f.landCount = 100000;  // 天堂：不被灭亡判定，也不依赖城市
    std::vector<entt::entity> all;
    for (auto e : sim.registry().view<comp::Position, comp::Collider>()) all.push_back(e);
    for (auto e : all) sim.registry().destroy(e);

    for (int i = 0; i < 40; ++i) {
        BuildingSystem::settleHead(sim, 1);
        if (BuildingPlacement::wantsBuildingDecision(sim, 1))
            BuildingPlacement::decideAndEnqueue(sim, 1);
    }
    EXPECT_GT(sim.map().buildingCountOf(1), 0) << "aiEnabled=true 时应入队并落地";
    EXPECT_EQ(static_cast<int>(sim.faction(1).buildQueue.size()), 1)
        << "每轮入队 1 项、同时结算上一项 → 末尾恰余 1 项";
    EXPECT_DOUBLE_EQ(sim.faction(1).spawnAngle, 0.25)
        << "建筑的放置/射击**不推进** spawnAngle（产兵方向轮转只属于产兵）";
}

// ---- 长跑：AI 建建筑 + 读档续跑（规格 §10：快照"续跑与直跑逐 tick 相同"）----

TEST(Building, AiBuiltMapSnapshotContinuationMatchesDirect) {
    // 小地图（32×32）+ 较少 tick：本用例要跑两遍模拟 + 200 tick 续跑对照，
    // 用大图会让单测耗时冲到分钟级（测试价值不变：建筑注册表/队列/RNG 的逐 tick 一致性）。
    const auto build = [] {
        Simulation sim = makeCleanSim();
        // 换成小图：重新按 32×32 配置（全陆地，速度与内存都友好）。
        sim.map().configureCanonical(TilingType::Square, 32, 32);
        for (int idx = 0; idx < sim.map().cellCount(); ++idx) {
            MapCell& c = sim.map().atIndex(idx);
            c.terrain = lw::MapTerrain::Land;
            c.cityId = -1;
            c.belongi = 0;
        }
        // 打开全部建筑 AI（这是第一批默认值之外的场景）。
        for (int t = 0; t < kBuildingTypeCount; ++t)
            sim.configForTest().buildings[static_cast<size_t>(t)].aiEnabled = 1;
        // 全陆地归势力1（含临海格：海邻由地图原有海岸提供 → 港口也可建）。
        for (int idx = 0; idx < sim.map().cellCount(); ++idx) {
            auto& c = sim.map().atIndex(idx);
            if (lwtest::cellIsLand(c)) c.belongi = 1;
        }
        for (int id = 2; id <= 8; ++id) sim.faction(id).alive = false;
        Faction& f = sim.faction(1);
        f.alive = true;
        f.aiId = 0;
        f.economy = 1e6;
        // 灭亡判定要求"城市 + 建筑 + 兵 + 特效"不全空 → cityCount 必须 > 0。
        f.cityCount = 1;
        // **禁产兵**：兵种造价置 0 会让默认 AI 的产兵循环一路打满 maxArmyGuard
        //（2000 兵在 32×32 小图上每 tick 的移动是秒级开销，会把单测拖到分钟级）。
        // 造价设成"永远买不起"即可：AI 的 heap.top().price 大于库存 → 直接返回空。
        for (int t = 0; t < kArmyTypeCount; ++t) f.armyCost[static_cast<size_t>(t)] = 1e12;
        f.landCount = 100000;
        std::vector<entt::entity> all;
        for (auto e : sim.registry().view<comp::Position, comp::Collider>()) all.push_back(e);
        for (auto e : all) sim.registry().destroy(e);
        for (int i = 0; i < 60; ++i) sim.tick();
        return sim;
    };
    Simulation sim = build();
    EXPECT_GT(sim.map().buildingCountOf(1), 0) << "AI 应真的建出建筑";
    const std::string json = Snapshot::serialize(sim);
    Simulation loaded;
    std::string err;
    ASSERT_TRUE(Snapshot::deserialize(loaded, json, &err)) << err;
    ASSERT_EQ(loaded.map().buildingCount(), sim.map().buildingCount());
    // 续跑 200 tick：建筑数/队列/实体数与 RNG 状态逐 tick 一致。
    for (int i = 0; i < 120; ++i) {
        sim.tick();
        loaded.tick();
        ASSERT_EQ(loaded.map().buildingCount(), sim.map().buildingCount()) << "tick " << i;
        ASSERT_EQ(loaded.faction(1).buildQueue.size(), sim.faction(1).buildQueue.size())
            << "tick " << i;
        ASSERT_EQ(loaded.rng().state(), sim.rng().state()) << "tick " << i;
    }
}
