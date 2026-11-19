#include "sim/systems/SpawnSystem.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>

#include "core/MathUtil.h"
#include "core/Simulation.h"
#include "world/TerrainRules.h"

namespace lw {

namespace {

entt::entity spawnArmyImpl(Simulation& sim, double x, double y, int factionId, ArmyType type,
                           std::optional<double> presetFacing, bool productionSequence) {
    auto& reg = sim.registry();
    const auto& cfg = sim.config();
    // maxArmyGuard 仅防跑飞保险（原版固定池满返回哨兵；新版无硬上限）。
    const auto view = reg.view<comp::Position, comp::Collider>();
    if (static_cast<int>(std::distance(view.begin(), view.end())) >= cfg.sim.maxArmyGuard) {
        return entt::null;
    }

    entt::entity e = sim.createEntity();  // 单调 id（快照读档后 id 分配确定）

    Faction& faction = sim.faction(factionId);
    double angle = presetFacing.value_or(faction.spawnAngle);
    if (productionSequence) {
        // 产兵方向：每个势力首次产兵随机一次，之后沿逆时针方向固定步长递增。
        // spawnAngle 始终保存下一次产兵角；同一入口也覆盖势力8免费兵。
        if (!faction.spawnAngleSet) {
            angle = math::getRandomAngle(sim.rng());
            faction.spawnAngleSet = true;
        }
        faction.spawnAngle = std::fmod(angle + cfg.army.spawnAngleStep, 2.0 * kPi);
        if (faction.spawnAngle < 0.0) faction.spawnAngle += 2.0 * kPi;
    }

    // 速度链（§2.2）：base × 势力速度增益（P7 改读 mods，含原 speedMultAll/pioneerSpeedMult）
    // × 类型乘数。基线 mods.speedMult=1.0 → ×1.0 恒等，行为不变。
    // 无地形速度（地形系统 §3.2）：出生时按实际出生格初始化，含兵种/势力/科技。
    double baseSpeed = cfg.army.baseSpeed;
    baseSpeed *= sim.faction(factionId).mods.speedMult[static_cast<size_t>(type)];
    baseSpeed *= cfg.units[static_cast<int>(type)].speedMult;

    const double size = cfg.army.baseSize * cfg.units[static_cast<int>(type)].sizeMult;

    // 出生地形因子：按出生格（山城/沼泽城等）统一走 terrainSpeedFactor，不另写倍率。
    const int spawnIdx = sim.map().geom().worldToCell(x, y);
    const MapTerrain spawnTerrain =
        spawnIdx >= 0 ? sim.map().atIndex(spawnIdx).terrain : MapTerrain::Land;
    const double speed =
        baseSpeed * terrainSpeedFactor(cfg, static_cast<int>(type), spawnTerrain, baseSpeed);

    reg.emplace<comp::Position>(e, x, y);
    reg.emplace<comp::Velocity>(e, angle);
    reg.emplace<comp::Speed>(e, speed);
    reg.emplace<comp::BaseSpeed>(e, baseSpeed);
    reg.emplace<comp::FactionId>(e, factionId);
    reg.emplace<comp::UnitType>(e, type);
    reg.emplace<comp::Collider>(e, size);
    reg.emplace<comp::LandHistory>(e, static_cast<int>(sim.tickCount()));
    reg.emplace<comp::MoveCarry>(e);  // 过河停顿结转（二期反馈）：新兵无结转
    reg.emplace<comp::AllyGate>(e);   // 盟友边界闸门（开发文档 §12）：新兵统计量为 0
    // P9 行为抽象：从兵种定义 + 武器 profile 填入 Behavior（死亡特效 + 周期动作）。
    const auto& udef = cfg.units[static_cast<size_t>(static_cast<int>(type))];
    const auto& weapon = cfg.unitWeapon(static_cast<int>(type));
    reg.emplace<comp::Behavior>(e, comp::Behavior{udef.deathEffect, weapon.periodic,
                                                  weapon.periodTicks, 0});
    // P11：产兵统计（含势力8 免费兵——spawnArmy 是唯一产兵路径）。
    if (productionSequence) sim.stats().recordProduced(factionId, static_cast<int>(type));
    return e;
}

}  // namespace

entt::entity SpawnSystem::spawnArmy(Simulation& sim, double x, double y, int factionId,
                                    ArmyType type) {
    return spawnArmyImpl(sim, x, y, factionId, type, std::nullopt, true);
}

entt::entity SpawnSystem::spawnPresetArmy(Simulation& sim, double x, double y, int factionId,
                                          ArmyType type,
                                          std::optional<double> facingRad) {
    return spawnArmyImpl(sim, x, y, factionId, type, facingRad, false);
}

entt::entity SpawnSystem::spawnProjectile(Simulation& sim, double x, double y, int factionId,
                                          ArmyType sourceType, double angle, double speed,
                                          int sourceCategory) {
    const auto& weapon = sim.config().unitWeapon(static_cast<int>(sourceType));
    return spawnWeaponProjectile(sim, x, y, factionId, weapon, angle, speed, sourceType,
                                 sourceCategory);
}

entt::entity SpawnSystem::spawnWeaponProjectile(Simulation& sim, double x, double y, int factionId,
                                                const Config::Weapon& weapon, double angle,
                                                double speed, ArmyType visualType,
                                                int sourceCategory) {
    auto& reg = sim.registry();
    entt::entity e = sim.createEntity();  // 单调 id

    reg.emplace<comp::Position>(e, x, y);
    reg.emplace<comp::CombatEntity>(e);
    reg.emplace<comp::Velocity>(e, angle);
    reg.emplace<comp::Speed>(e, speed);
    reg.emplace<comp::FactionId>(e, factionId);
    reg.emplace<comp::UnitType>(e, visualType);
    reg.emplace<comp::Collider>(e, weapon.bulletSize);
    reg.emplace<comp::Projectile>(
        e, comp::Projectile{static_cast<double>(weapon.bulletLifespanTicks), sourceCategory});
    return e;
}

entt::entity SpawnSystem::spawnCombatEffect(Simulation& sim, double x, double y, int factionId,
                                            CombatEffectType type, double p0,
                                            const comp::Creator& creator) {
    auto& reg = sim.registry();
    const auto& map = sim.map();
    entt::entity e = sim.createEntity();  // 单调 id
    // 原版 add_effect：x,y 夹取到地图世界范围（全密铺统一）。
    const double ex = map.worldWidth();
    const double ey = map.worldHeight();
    reg.emplace<comp::Position>(e, std::clamp(x, 0.0, ex), std::clamp(y, 0.0, ey));
    reg.emplace<comp::CombatEntity>(e);
    reg.emplace<comp::CombatEffect>(e);
    reg.emplace<comp::FactionId>(e, factionId);
    reg.emplace<comp::CombatEffectTypeId>(e, type);
    reg.emplace<comp::CombatEffectTimer>(e, static_cast<int>(sim.tickCount()));
    reg.emplace<comp::CombatEffectParams>(e, p0, 0.0, 0.0);
    reg.emplace<comp::Creator>(e, creator);
    return e;
}

}  // namespace lw
