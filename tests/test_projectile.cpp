// test_projectile.cpp — P9 射弹系统单测。
// 覆盖：手枪周期正向发射（0 RNG）、霰弹随机 3 发（速度范围）、子弹超时、撞敌双亡、
// 不占领途经领地、穿海陆不减速、陆→山消失、山地留存变短、Behavior 从配置填充、快照往返。
// 测试手法（同 test_effect）：真实 init 后清空兵 + 全中立陆地 + 禁用势力产兵，
// 手动放受控兵种（冻结速度、固定朝向）→ 无 AI 干扰的确定性场景。
#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include <entt/entt.hpp>

#include "core/Simulation.h"
#include "replay/Snapshot.h"
#include "sim/ProjectileSampling.h"
#include "sim/components.h"
#include "sim/systems/CombatSystem.h"
#include "sim/systems/ProjectileSystem.h"
#include "sim/systems/SpawnSystem.h"
#include "TestUtil.h"

namespace {

using namespace lw;

Config baseCfg() { return lwtest::loadCfg(); }

// 全中立陆地 + 清空兵 + 禁用势力产兵（消除 init 免费兵与 AI 产兵干扰）。
Simulation makeCleanSim() {
    Simulation sim(baseCfg(), 42);
    sim.init();
    for (int y = 0; y < sim.map().height(); ++y)
        for (int x = 0; x < sim.map().width(); ++x) {
            auto& c = lwtest::atXY(sim.map(), x, y);
            c.terrain = lw::MapTerrain::Land;
            c.cityId = -1;
            c.belongi = 0;
        }
    std::vector<entt::entity> all;
    for (auto e : sim.registry().view<comp::Position, comp::Collider>()) all.push_back(e);
    for (auto e : all) sim.registry().destroy(e);
    for (int id = 1; id <= 8; ++id) sim.faction(id).alive = false;
    return sim;
}

int countBullets(const Simulation& sim) {
    int n = 0;
    for ([[maybe_unused]] auto e : sim.registry().view<comp::Projectile>()) ++n;
    return n;
}

TEST(Projectile, UsesCombatEntityTaxonomy) {
    Simulation sim = makeCleanSim();
    const auto projectile = SpawnSystem::spawnProjectile(sim, 10.5, 10.5, 1, ArmyType::pistol, 0.0,
                                                         0.0);
    ASSERT_TRUE(projectile != entt::null);
    EXPECT_TRUE(sim.registry().all_of<comp::CombatEntity>(projectile));
    EXPECT_TRUE(sim.registry().all_of<comp::Projectile>(projectile));
    EXPECT_FALSE(sim.registry().all_of<comp::CombatEffect>(projectile));
}

// 放一兵并冻结（速度 0，固定朝向 angle）→ 不移动但周期动作照常触发。
entt::entity placeFrozen(Simulation& sim, double x, double y, int fid, ArmyType type,
                         double angle) {
    auto e = SpawnSystem::spawnArmy(sim, x, y, fid, type);
    sim.registry().get<comp::Velocity>(e).angle = angle;
    sim.registry().get<comp::BaseSpeed>(e).value = 0.0;
    sim.registry().get<comp::Speed>(e).value = 0.0;
    return e;
}

TEST(ProjectileSample, FullRangeAndMountainRules) {
    Simulation sim = makeCleanSim();
    const ProjectileSampleInput input{20.5, 20.5, 0.0, 0.25, 180.0, 1, 0.3};
    using Stop = ProjectileTraversalResult::Stop;
    std::vector<int> visited;
    const auto visit = [&](int cell) { visited.push_back(cell); };

    const auto full = sampleProjectile(sim.map(), sim.config(), input, 180, visit);
    EXPECT_EQ(full.state.stop, Stop::LifeExhausted);
    EXPECT_DOUBLE_EQ(full.state.x, 65.5);
    ASSERT_EQ(visited.size(), 46u);
    EXPECT_EQ(visited.back(), lwtest::cellIndex(sim.map(), 65, 20));

    visited.clear();
    lwtest::atXY(sim.map(), 25, 20).terrain = MapTerrain::Mountain;
    const auto blocked = sampleProjectile(sim.map(), sim.config(), input, 180, visit);
    EXPECT_EQ(blocked.state.stop, Stop::Blocked);
    EXPECT_DOUBLE_EQ(blocked.state.x, 25.0);
    ASSERT_EQ(visited.size(), 5u);
    EXPECT_EQ(visited.back(), lwtest::cellIndex(sim.map(), 24, 20));

    for (int x = 20; x <= 65; ++x) lwtest::atXY(sim.map(), x, 20).terrain = MapTerrain::Mountain;
    auto& cfg = sim.configForTest();
    cfg.terrain.mountain.projectileLifespanCostMult = 2.0;
    const auto inMountain = sampleProjectile(sim.map(), cfg, input, 180, [](int) {});
    EXPECT_EQ(inMountain.state.stop, Stop::LifeExhausted);
    EXPECT_EQ(inMountain.ticks, 90u);
    EXPECT_DOUBLE_EQ(inMountain.state.x, 43.0);
}

TEST(ProjectileSample, CollisionIsOptionalAndMatchesLiveProjectile) {
    Simulation sim = makeCleanSim();
    sim.faction(1).allianceId = sim.faction(2).allianceId = 0;
    const auto ally = placeFrozen(sim, 22.5, 20.5, 2, ArmyType::normal, 0.0);
    const auto enemy = placeFrozen(sim, 24.5, 20.5, 3, ArmyType::normal, 0.0);
    const auto& weapon = sim.config().unitWeapon(static_cast<int>(ArmyType::pistol));
    const ProjectileSampleInput input{20.5, 20.5, 0.0, 0.25, 24.0, 1, weapon.bulletSize};
    SpatialHash index;
    index.build(sim.registry(), sim.map().geom());
    const ProjectileTargets targets{sim.registry(), index, sim.factions(),
                                    CombatSystem::maxArmyRadius(sim.config())};
    const auto rng = sim.rng().state();
    const auto ignoreCells = [](int) {};

    const auto withoutTargets = sampleProjectile(sim.map(), sim.config(), input, 24, ignoreCells);
    EXPECT_EQ(withoutTargets.state.stop, ProjectileTraversalResult::Stop::LifeExhausted);
    EXPECT_TRUE(withoutTargets.state.hit == entt::null);
    EXPECT_DOUBLE_EQ(withoutTargets.state.x, 26.5);

    const auto withTargets = sampleProjectile(sim.map(), sim.config(), input, 24, ignoreCells,
                                              &targets);
    EXPECT_EQ(withTargets.state.stop, ProjectileTraversalResult::Stop::Cancelled);
    EXPECT_EQ(withTargets.state.hit, enemy);
    EXPECT_FALSE(sim.registry().all_of<comp::Dead>(enemy));
    EXPECT_FALSE(sim.registry().all_of<comp::Dead>(ally));
    EXPECT_EQ(countBullets(sim), 0);
    EXPECT_TRUE(sim.rng().state() == rng);
    EXPECT_EQ(sim.tickCount(), 0u);

    const auto projectile = SpawnSystem::spawnProjectile(sim, input.x, input.y, input.factionId,
                                                         ArmyType::pistol, input.angle, input.speed);
    sim.registry().get<comp::Projectile>(projectile).lifespanTicks = input.lifespanTicks;
    for (std::uint64_t i = 1; i < withTargets.ticks; ++i) {
        ProjectileSystem::update(sim);
        ASSERT_FALSE(sim.registry().all_of<comp::Dead>(enemy));
    }
    ProjectileSystem::update(sim);
    EXPECT_TRUE(sim.registry().all_of<comp::Dead>(enemy));
    EXPECT_FALSE(sim.registry().all_of<comp::Dead>(ally));
    ASSERT_TRUE(sim.registry().valid(projectile));
    EXPECT_DOUBLE_EQ(sim.registry().get<comp::Position>(projectile).x, withTargets.state.x);
    EXPECT_DOUBLE_EQ(sim.registry().get<comp::Projectile>(projectile).lifespanTicks,
                     withTargets.state.remainingLifespan);
}

// ---- 手枪 ----

TEST(Projectile, PistolFiresForwardPeriodically) {
    const Config cfg = baseCfg();
    // 周期/速度不写死：从武器 profile 取（data/ 调参不该让测试失败，见提交"测试：不再钉死 data 数值"）。
    const int period = cfg.unitWeapon(static_cast<int>(ArmyType::pistol)).periodTicks;
    const double bulletSpeed = cfg.unitWeapon(static_cast<int>(ArmyType::pistol)).bulletSpeed;
    ASSERT_GT(period, 0);
    Simulation sim = makeCleanSim();
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);  // 朝向 0（正东）
    // 前 period-1 tick 无子弹；第 period tick 触发（counter 自增到 period 才发射）。
    for (int t = 0; t < period - 1; ++t) {
        sim.tick();
        EXPECT_EQ(countBullets(sim), 0) << "tick " << t;
    }
    sim.tick();
    ASSERT_EQ(countBullets(sim), 1);
    for (auto e : sim.registry().view<comp::Projectile>()) {
        EXPECT_DOUBLE_EQ(sim.registry().get<comp::Velocity>(e).angle, 0.0);  // 正前方
        EXPECT_DOUBLE_EQ(sim.registry().get<comp::Speed>(e).value, bulletSpeed);
    }
}

TEST(Projectile, PistolResetsCounterAndFiresEveryPeriod) {
    const Config cfg = baseCfg();
    const auto& w = cfg.unitWeapon(static_cast<int>(ArmyType::pistol));
    ASSERT_GT(w.periodTicks, 0);
    // 前提：首弹寿命 < 周期（否则第 2 发时首弹仍在飞，断言不成立）。
    ASSERT_LT(w.bulletLifespanTicks, w.periodTicks);
    Simulation sim = makeCleanSim();
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    for (int t = 0; t < w.periodTicks; ++t) sim.tick();  // 第 periodTicks tick 首射
    EXPECT_EQ(countBullets(sim), 1);
    for (int t = 0; t < w.periodTicks; ++t) sim.tick();  // 到第 2 个周期：首弹已超时，第 2 弹刚射
    EXPECT_EQ(countBullets(sim), 1) << "第 2 发已发射，首弹已消亡 → 恰 1 颗在飞";
}

// ---- 霰弹 ----

TEST(Projectile, ShotgunFiresThreeRandomSpeed) {
    const Config cfg = baseCfg();
    const auto& w = cfg.unitWeapon(static_cast<int>(ArmyType::shotgun));
    ASSERT_GT(w.periodTicks, 0);
    Simulation sim = makeCleanSim();
    placeFrozen(sim, 20.5, 20.5, 2, ArmyType::shotgun, 0.0);
    for (int t = 0; t < w.periodTicks; ++t) sim.tick();  // 第 periodTicks tick 齐射
    ASSERT_EQ(countBullets(sim), w.bulletCount);
    for (auto e : sim.registry().view<comp::Projectile>()) {
        const double spd = sim.registry().get<comp::Speed>(e).value;
        EXPECT_GE(spd, w.bulletSpeed - w.bulletSpeedJitter - 1e-9);
        EXPECT_LE(spd, w.bulletSpeed + w.bulletSpeedJitter + 1e-9);
    }
}

// P9（2026-08-07）：霰弹向正前方 40° 扇形散射 + 轻规避堆叠。
TEST(Projectile, ShotgunFiresForwardConeNoClump) {
    const Config cfg = baseCfg();
    Simulation sim = makeCleanSim();
    placeFrozen(sim, 20.5, 20.5, 2, ArmyType::shotgun, 0.0);  // 朝向 0（正东）
    for (int t = 0; t < 360; ++t) sim.tick();  // 第 360 tick 齐射
    ASSERT_EQ(countBullets(sim), 3);
    // 半角 = π·(2/9)/2 = π/9（20°）；抖动 = 0.3·半角（≤半角 → 最外两颗必分居两侧）。
    const double half = kPi * cfg.unitWeapon(7).bulletSpreadPIFrac / 2.0;
    const double bound = half + cfg.unitWeapon(7).bulletSpreadJitterFrac * half + 1e-9;
    bool hasNeg = false, hasPos = false;
    for (auto e : sim.registry().view<comp::Projectile>()) {
        double d = std::fmod(sim.registry().get<comp::Velocity>(e).angle, 2.0 * kPi);
        if (d > kPi) d -= 2.0 * kPi;
        if (d < -kPi) d += 2.0 * kPi;
        EXPECT_LE(std::abs(d), bound) << "子弹应朝前 ±(半角+抖动) 内，不偏离正前方";
        if (d < 0) hasNeg = true;
        if (d > 0) hasPos = true;
    }
    EXPECT_TRUE(hasNeg && hasPos) << "3 颗均布扇形：不可能全偏向一侧";
}

// ---- 子弹生命周期 ----

TEST(Projectile, BulletTimesOut) {
    // 直接放一颗静止子弹（速度 0，不移动不出界）→ 纯测寿命计时。
    // 寿命取自武器 profile（不钉死 data）：每 tick 先扣 1，扣到 <=0 即销毁。
    const int lifespan =
        baseCfg().unitWeapon(static_cast<int>(ArmyType::pistol)).bulletLifespanTicks;
    ASSERT_GT(lifespan, 1);
    Simulation sim = makeCleanSim();
    SpawnSystem::spawnProjectile(sim, 50.5, 50.5, 1, ArmyType::pistol, 0.0, 0.0);
    EXPECT_EQ(countBullets(sim), 1);
    for (int t = 0; t < lifespan - 1; ++t) sim.tick();
    EXPECT_GE(countBullets(sim), 1);
    sim.tick();  // 归零 → 消失
    EXPECT_EQ(countBullets(sim), 0);
}

TEST(Projectile, TinyRemainingLifespanDoesNotLeaveStationarySeaBullet) {
    Simulation sim = makeCleanSim();
    lwtest::atXY(sim.map(), 50, 50).terrain = MapTerrain::Sea;
    const auto bullet = SpawnSystem::spawnProjectile(sim, 50.5, 50.5, 1, ArmyType::pistol,
                                                      0.37, 0.25);
    sim.registry().get<comp::Projectile>(bullet).lifespanTicks = 1e-13;
    ProjectileSystem::update(sim);
    EXPECT_FALSE(sim.registry().valid(bullet));
}

TEST(Projectile, MovingSeaBulletsExpireAfterFullLifespan) {
    Simulation sim = makeCleanSim();
    for (int idx = 0; idx < sim.map().cellCount(); ++idx)
        sim.map().atIndex(idx).terrain = MapTerrain::Sea;
    // 斜向飞行、跨格和非二进制精确弹速会产生小数寿命舍入误差。
    for (const double angle : {0.0, 0.37, 1.1, 2.3})
        for (const auto type : {ArmyType::pistol, ArmyType::shotgun}) {
            const auto& weapon = sim.config().unitWeapon(static_cast<int>(type));
            SpawnSystem::spawnProjectile(sim, 50.5, 50.5, 1, type, angle, weapon.bulletSpeed);
        }
    const int maxLifespan = sim.config().unitWeapon(static_cast<int>(ArmyType::pistol))
                               .bulletLifespanTicks;
    for (int tick = 0; tick <= maxLifespan; ++tick) ProjectileSystem::update(sim);
    for (const auto e : sim.registry().view<comp::Projectile>()) {
        ADD_FAILURE() << "残留子弹 angle=" << sim.registry().get<comp::Velocity>(e).angle
                      << " lifespan=" << sim.registry().get<comp::Projectile>(e).lifespanTicks;
    }
    EXPECT_EQ(countBullets(sim), 0);
}

TEST(Projectile, BulletKillsEnemyBothDie) {
    Simulation sim = makeCleanSim();
    auto pistol = placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    auto enemy = SpawnSystem::spawnArmy(sim, 23.5, 20.5, 2, ArmyType::normal);
    sim.registry().get<comp::BaseSpeed>(enemy).value = 0.0;  // 敌兵冻结
    sim.registry().get<comp::Speed>(enemy).value = 0.0;
    const int period = baseCfg().unitWeapon(static_cast<int>(ArmyType::pistol)).periodTicks;
    for (int t = 0; t < period; ++t) sim.tick();  // 第 period tick 发射
    EXPECT_EQ(countBullets(sim), 1);
    bool enemyDead = false;
    for (int t = 0; t < 20 && !enemyDead; ++t) {
        sim.tick();
        enemyDead = !sim.registry().valid(enemy);
    }
    EXPECT_TRUE(enemyDead) << "子弹应在数 tick 内击杀敌兵";
    EXPECT_EQ(countBullets(sim), 0) << "子弹与敌兵同亡";
    EXPECT_TRUE(sim.registry().valid(pistol)) << "射手（手枪兵）与子弹是不同实体，不应死亡";
}

TEST(Projectile, BulletDoesNotConquerTerritory) {
    Simulation sim = makeCleanSim();  // 全中立陆地
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    for (int t = 0; t < 260; ++t) sim.tick();  // 发射后子弹东移 ≥1 U（0.25 U/tick）
    EXPECT_EQ(lwtest::atXY(sim.map(), 21, 20).belongi, 0) << "子弹不占领途经领地";
    EXPECT_GT(countBullets(sim), 0) << "子弹仍在飞";
}

TEST(Projectile, BulletCrossesSeaWithoutSlow) {
    Simulation sim = makeCleanSim();
    // 正东路径铺海格（belongi 保持 0；海格征服为 no-op）。
    for (int x = 21; x <= 30; ++x) lwtest::atXY(sim.map(), x, 20).terrain = lw::MapTerrain::Sea;
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    for (int t = 0; t < 300; ++t) sim.tick();  // 0.25 U/tick：跨到 >30 U 约需 40 tick，余量充足
    EXPECT_EQ(countBullets(sim), 1) << "子弹穿海不沉、不减速（仍存活）";
    double bx = 0;
    for (auto e : sim.registry().view<comp::Projectile, comp::Position>())
        bx = sim.registry().get<comp::Position>(e).x;
    EXPECT_GT(bx, 30.0) << "越过海格仍在向东飞";
}

TEST(Projectile, BulletDisappearsEnteringMountain) {
    Simulation sim = makeCleanSim();
    lwtest::atXY(sim.map(), 21, 20).terrain = lw::MapTerrain::Mountain;  // 子弹正东第一格为山
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    for (int t = 0; t < 241; ++t) sim.tick();  // 发射后立即撞山
    EXPECT_EQ(countBullets(sim), 0) << "陆→山子弹消失";
}

TEST(Projectile, BulletInMountainLifespanShorter) {
    // 全山地图：子弹始终在山地 → 每 tick 额外扣 1 寿命 → 180/2 ≈ 90 tick 内消失。
    Simulation sim = makeCleanSim();
    for (int y = 0; y < sim.map().height(); ++y)
        for (int x = 0; x < sim.map().width(); ++x) lwtest::atXY(sim.map(), x, y).terrain = lw::MapTerrain::Mountain;
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    for (int t = 0; t < 240; ++t) sim.tick();  // 发射
    EXPECT_EQ(countBullets(sim), 1);
    for (int t = 0; t < 5; ++t) sim.tick();
    EXPECT_GE(countBullets(sim), 1) << "发射后短期内仍存活";
    for (int t = 0; t < 86; ++t) sim.tick();  // 共 91 tick 后（>90）
    EXPECT_EQ(countBullets(sim), 0) << "山地留存惩罚生效（寿命显著缩短）";
}

// ---- 行为抽象回归 ----

TEST(Projectile, BehaviorPopulatedFromConfig) {
    Simulation sim = makeCleanSim();
    auto laser = SpawnSystem::spawnArmy(sim, 5.5, 5.5, 1, ArmyType::laser);
    auto normal = SpawnSystem::spawnArmy(sim, 6.5, 5.5, 1, ArmyType::normal);
    auto pistol = SpawnSystem::spawnArmy(sim, 7.5, 5.5, 1, ArmyType::pistol);
    EXPECT_EQ(sim.registry().get<comp::Behavior>(laser).deathEffect, DeathEffect::laser);
    EXPECT_EQ(sim.registry().get<comp::Behavior>(normal).deathEffect, DeathEffect::none);
    EXPECT_EQ(sim.registry().get<comp::Behavior>(pistol).deathEffect, DeathEffect::none);
    EXPECT_EQ(sim.registry().get<comp::Behavior>(pistol).periodic, PeriodicAction::firePistol);
    // 数值取自武器 profile，不钉死 data（同"测试：不再钉死 data 数值"）。
    EXPECT_EQ(sim.registry().get<comp::Behavior>(pistol).periodTicks,
              baseCfg().unitWeapon(static_cast<int>(ArmyType::pistol)).periodTicks);
}

// ---- 快照往返：子弹实体 + 周期计数 ----

TEST(Projectile, SnapshotRoundTripsProjectileAndCounter) {
    Simulation sim = makeCleanSim();
    placeFrozen(sim, 20.5, 20.5, 1, ArmyType::pistol, 0.0);
    for (int t = 0; t < 245; ++t) sim.tick();  // 已发射 1 弹，counter=5
    EXPECT_EQ(countBullets(sim), 1);

    const std::string json = Snapshot::serialize(sim);
    Simulation loaded;
    std::string err;
    ASSERT_TRUE(Snapshot::deserialize(loaded, json, &err)) << err;
    EXPECT_EQ(countBullets(loaded), 1);
    EXPECT_EQ(loaded.tickCount(), sim.tickCount());

    // 续跑：加载态与直跑逐 tick 一致（P9 确定性迭代 + 快照序重建）。
    for (int i = 0; i < 200; ++i) {
        sim.tick();
        loaded.tick();
        EXPECT_EQ(countBullets(loaded), countBullets(sim)) << "tick " << (125 + i);
        EXPECT_EQ(loaded.rng().state(), sim.rng().state());
    }
}

// 武器 profile 重构（建筑系统规格 §5.4 第一步）的**输入等价**红线：
// "兵种读到的周期/弹道数值 == 该兵种 weapon 指向的 profile 数值"。这条不依赖 RNG ——
// 过去若 refactor 把某个兵种接到错的 profile（例如手枪接到霰弹），确定性基线仍会自洽通过，
// 只有这条能抓住。数值本身不钉死（data/ 可调参）。
TEST(Projectile, UnitBallisticsComeFromReferencedWeaponProfile) {
    const Config cfg = baseCfg();
    ASSERT_FALSE(cfg.weapons.empty());
    for (int t = 0; t < kArmyTypeCount; ++t) {
        const auto& u = cfg.units[static_cast<size_t>(t)];
        const auto& w = cfg.unitWeapon(t);
        ASSERT_FALSE(u.weapon.empty()) << "兵种 " << t << " 必须引用武器 profile";
        EXPECT_EQ(w.id, u.weapon) << "兵种 " << t << " 解析到了别的 profile";
        // 兵种不再自带弹道字段：Behavior 的三个静态值必须等于 profile 的三个值。
        Simulation sim = makeCleanSim();
        auto e = SpawnSystem::spawnArmy(sim, 20.5, 20.5, 1, static_cast<ArmyType>(t));
        const auto& bh = sim.registry().get<comp::Behavior>(e);
        EXPECT_EQ(bh.periodic, w.periodic);
        EXPECT_EQ(bh.periodTicks, w.periodTicks);
        EXPECT_EQ(bh.deathEffect, u.deathEffect);
    }
}

}  // namespace
