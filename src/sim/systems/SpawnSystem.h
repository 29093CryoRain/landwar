// SpawnSystem.h — 兵/特效实体创建（翻新计划 §2.2 / §3.3）。
#pragma once

#include <optional>

#include <entt/entt.hpp>

#include "core/Config.h"
#include "core/GameDefs.h"
#include "sim/components.h"

namespace lw {

class Simulation;

class SpawnSystem {
public:
    // 完整复刻 §2.2 出生参数（速度/大小链 + 方向轴向吸附）。返回新兵实体；超 maxArmyGuard 返回 entt::null。
    static entt::entity spawnArmy(Simulation& sim, double x, double y, int factionId, ArmyType type);
    // 关卡预置兵：不推进常规产兵角度序列，也不计入本局产兵统计。
    // facingRad 为空时使用势力开局方向；显式朝向只写入本兵，不改变后续自动产兵。
    static entt::entity spawnPresetArmy(Simulation& sim, double x, double y, int factionId,
                                        ArmyType type, std::optional<double> facingRad);

    // 创建 CombatEffect 实体（位置 clamp 到地图内）。Phase 4 由 CombatEffectSystem 求解。
    static entt::entity spawnCombatEffect(Simulation& sim, double x, double y, int factionId,
                                          CombatEffectType type, double p0,
                                          const comp::Creator& creator);

    // 创建射弹实体（P9）：速度/半径来自发射兵种的武器 profile，方向/速度由调用方给定
    // （UnitActionSystem）。复用 Position/Velocity/Speed/FactionId/UnitType/Collider，
    // 另带 comp::CombatEntity 与 comp::Projectile 标志/数据组件。inMountain 按出生格算。
    // sourceCategory（建筑 §9）：kCreditFromUnit（sourceType = 兵种）/
    // kCreditFromBuilding（sourceType = 建筑类型，炮塔用；UnitType 组件仍写兵种枚举的占位值，
    // 因为 ProjectileSystem 只用它做空间查询/排序，credits 走 Projectile::sourceCategory）。
    static entt::entity spawnProjectile(Simulation& sim, double x, double y, int factionId,
                                        ArmyType sourceType, double angle, double speed,
                                        int sourceCategory = kCreditFromUnit);
    // 通用射弹（建筑炮塔用）：尺寸/寿命/速度全部来自武器 profile，不依赖兵种表。
    // unitTypeForVisual 仅用于 UnitType 组件（渲染/排序占位），credits 走 sourceCategory。
    static entt::entity spawnWeaponProjectile(Simulation& sim, double x, double y, int factionId,
                                              const Config::Weapon& weapon, double angle,
                                              double speed, ArmyType visualType,
                                              int sourceCategory);
};

}  // namespace lw
