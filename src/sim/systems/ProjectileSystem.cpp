// ProjectileSystem.cpp — 射弹求解（开发计划 P9 任务 3 / 地形系统 §4）。
// 子弹沿角以 Speed.value 逐格推进（crossEdge 不消耗 RNG → 移动确定性）。
//   速度不受地形影响；不占领途经领地；
//   撞击敌兵 → 敌我双亡（子弹由 DeathSystem 统一销毁，死亡特效 none）；
//   地形阻挡：非山 → 山在边界销毁（山→山通过，离山后再进山再次阻挡），不命中山后敌兵；
//   寿命：按**分段停留时间 × 地形寿命消耗倍率**扣减（普通/沼/海 1、山默认 2），
//         允许小数；每 tick 按"剩余时间、下一条边、寿命耗尽"最先发生者推进，到期停在准确位置。
#include "sim/systems/ProjectileSystem.h"

#include <algorithm>
#include <vector>


#include "core/MathUtil.h"
#include "core/Simulation.h"
#include "sim/ConquestRules.h"
#include "sim/ProjectileSampling.h"
#include "sim/systems/CombatSystem.h"
#include "sim/systems/MovementSystem.h"
#include "sim/systems/Systems.h"

namespace lw {

entt::entity ProjectileTargets::findHit(double x, double y, int factionId, double radius) const {
    for (auto target : spatialHash.queryCircle(registry, x, y, radius + maxArmyRadius)) {
        if (registry.any_of<comp::Dead, comp::Projectile>(target)) continue;
        if (!areEnemies(factions, factionId, registry.get<comp::FactionId>(target).value)) continue;
        const auto& pos = registry.get<comp::Position>(target);
        const auto& collider = registry.get<comp::Collider>(target);
        if (math::distance(pos.x, pos.y, x, y) < radius + collider.radius) return target;
    }
    return entt::null;
}

namespace {

// 推进一颗子弹。逐格遍历/地形寿命消耗的唯一实现见 sim/ProjectileTraversal.h。
// 命中/寿命耗尽/地形阻挡/出界 → 加入 toDestroy。
void solveProjectile(MoveContext& ctx, const ProjectileTargets& targets, entt::entity e,
                     std::vector<entt::entity>& toDestroy) {
    auto& reg = ctx.registry;
    auto& proj = reg.get<comp::Projectile>(e);
    auto& pos = reg.get<comp::Position>(e);
    auto& vel = reg.get<comp::Velocity>(e);
    auto& speed = reg.get<comp::Speed>(e);
    auto& fid = reg.get<comp::FactionId>(e);
    auto& col = reg.get<comp::Collider>(e);
    if (!(proj.lifespanTicks > 0.0)) {
        toDestroy.push_back(e);
        return;
    }
    const auto onFinish = [&](double x, double y) {
        const auto target = targets.findHit(x, y, fid.value, col.radius);
        if (target == entt::null) return true;
        const auto& targetPos = reg.get<comp::Position>(target);
        const int bulletType = static_cast<int>(reg.get<comp::UnitType>(e).type);
        markDead(ctx, target, targetPos.x, targetPos.y, x, y, fid.value, bulletType,
                 proj.sourceCategory);
        markDead(ctx, e, x, y, targetPos.x, targetPos.y);
        return false;
    };
    const auto onEnter = [&](int) { return onFinish(pos.x, pos.y); };
    const ProjectileTraversalResult result =
        traverseProjectile(ctx.map, ctx.config, pos.x, pos.y, vel.angle, speed.value,
                           proj.lifespanTicks, onEnter, onFinish);
    proj.lifespanTicks = result.remainingLifespan;
    switch (result.stop) {
        case ProjectileTraversalResult::Stop::Completed:
        case ProjectileTraversalResult::Stop::Cancelled:
            return;  // 继续存在 / 已命中（子弹已标死）
        case ProjectileTraversalResult::Stop::LifeExhausted:
        case ProjectileTraversalResult::Stop::Blocked:
        case ProjectileTraversalResult::Stop::OutOfBounds:
            toDestroy.push_back(e);
            return;
    }
}

}  // namespace

void ProjectileSystem::update(Simulation& sim) {
    MoveContext ctx = MovementSystem::makeContext(sim);
    // 重建空间哈希：UnitActionSystem 刚发射的子弹与已移动的兵都要参与本 tick 查询。
    ctx.spatialHash.build(ctx.registry, ctx.map.geom());  // P12：按密铺格分桶
    const ProjectileTargets targets{ctx.registry, ctx.spatialHash, ctx.factions,
                                    CombatSystem::maxArmyRadius(ctx.config)};
    auto view = ctx.registry.view<comp::Projectile, comp::Position, comp::Velocity, comp::Speed,
                                  comp::FactionId, comp::Collider>();
    // P9 确定性：按实体 id 降序迭代（与存储序无关 → 读档后 RNG/命中顺序与直跑一致）。
    std::vector<entt::entity> projectiles(view.begin(), view.end());
    std::sort(projectiles.begin(), projectiles.end(), [](entt::entity a, entt::entity b) {
        return entt::to_integral(a) > entt::to_integral(b);
    });
    std::vector<entt::entity> toDestroy;
    for (auto e : projectiles) {
        if (!ctx.registry.valid(e)) continue;
        solveProjectile(ctx, targets, e, toDestroy);
    }
    for (auto e : toDestroy) {
        if (ctx.registry.valid(e)) ctx.registry.destroy(e);
    }
}

}  // namespace lw
