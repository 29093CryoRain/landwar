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
#include "sim/ProjectileTraversal.h"
#include "sim/systems/CombatSystem.h"
#include "sim/systems/MovementSystem.h"
#include "sim/systems/Systems.h"

namespace lw {

namespace {

// 最大兵碰撞半径（子弹击杀搜索半径 = 子弹半径 + 最大兵半径）。
// 击杀判定：子弹当前位置处，首个距 < 子弹半径 + 敌半径 的敌方活兵 → 双方标死，返回 true。
// 只击杀兵（跳过其他子弹）；命中后子弹由 DeathSystem 销毁（死亡特效 none）。
bool hitEnemyAt(MoveContext& ctx, entt::entity bullet, const comp::Position& pos,
                const comp::Collider& col, const comp::FactionId& fid) {
    const double search = col.radius + CombatSystem::maxArmyRadius(ctx.config);
    for (auto a : ctx.spatialHash.queryCircle(ctx.registry, pos.x, pos.y, search)) {
        if (a == bullet) continue;
        if (ctx.registry.all_of<comp::Dead>(a)) continue;
        if (ctx.registry.all_of<comp::Projectile>(a)) continue;  // 子弹不互撞
        if (!areEnemies(ctx.factions, fid.value, ctx.registry.get<comp::FactionId>(a).value))
            continue;  // 同势力 / 盟友不击杀
        const auto& aPos = ctx.registry.get<comp::Position>(a);
        const auto& aCol = ctx.registry.get<comp::Collider>(a);
        if (math::distance(aPos.x, aPos.y, pos.x, pos.y) < col.radius + aCol.radius) {
            // P11：敌兵被子弹击杀 → credit 发射者 (faction, type)；子弹自身消亡无击杀 credit。
            // 建筑 §9：sourceCategory 区分发射者是兵还是建筑（炮塔子弹 credit 回建筑类别）。
            const int bulletType = static_cast<int>(ctx.registry.get<comp::UnitType>(bullet).type);
            const int category = ctx.registry.get<comp::Projectile>(bullet).sourceCategory;
            markDead(ctx, a, aPos.x, aPos.y, pos.x, pos.y, fid.value, bulletType, category);
            markDead(ctx, bullet, pos.x, pos.y, aPos.x, aPos.y);
            return true;
        }
    }
    return false;
}

// 推进一颗子弹。逐格遍历/地形寿命消耗的唯一实现见 sim/ProjectileTraversal.h。
// 命中/寿命耗尽/地形阻挡/出界 → 加入 toDestroy。
void solveProjectile(MoveContext& ctx, entt::entity e, std::vector<entt::entity>& toDestroy) {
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
    const auto onEnter = [&](int /*cell*/) {
        return !hitEnemyAt(ctx, e, pos, col, fid);
    };
    const auto onFinish = [&](double /*x*/, double /*y*/) {
        return !hitEnemyAt(ctx, e, pos, col, fid);
    };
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
        solveProjectile(ctx, e, toDestroy);
    }
    for (auto e : toDestroy) {
        if (ctx.registry.valid(e)) ctx.registry.destroy(e);
    }
}

}  // namespace lw
