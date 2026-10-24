// CombatEffectSystem.cpp — CombatEffect 求解（翻新计划 §2.6，原版 Effect.cpp 的 1:1 移植）。
// 三种特效：
//   bomb  — r = sqrt(elapsedTicks*expansionRate+1)*bomb_range，按周期征服圆内格 + 击杀圆内敌兵，
//           超过 lifetimeTicks 消亡。
//   mine  — 按配置等待后按探测周期探测敌方兵引爆（生成爆炸特效）；按配置超时引爆。
//   laser — 沿 angle 逐格延伸，遇界或「进入非己方陆地」停止；击杀线段 ±0.1 内敌兵；
//           length < lst+2 时尖端格征服，否则每 tick +2 增长。
// 击杀一律经 markDead 记死亡事件（tick 末由 DeathSystem 统一销毁 + 生成死亡效果），
// 避免遍历中销毁实体。击杀者位置 = 特效创建者快照（原版 &army[creator_id]）。
#include "sim/systems/CombatEffectSystem.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/MathUtil.h"
#include "core/Simulation.h"
#include "sim/ConquestRules.h"
#include "world/TerrainRules.h"
#include "sim/systems/MovementSystem.h"
#include "sim/systems/CombatSystem.h"
#include "sim/systems/SpawnSystem.h"
#include "sim/systems/Systems.h"

namespace lw {

namespace {

// 特效求解上下文：Simulation（生成爆炸特效）+ MoveContext（地图/势力/RNG/死亡事件/空间哈希）。
struct CombatEffectContext {
    Simulation& sim;
    MoveContext move;          // makeContext 构建（ttime = 本 tick 的 tickCount）
    double maxArmySize = 0;    // 空间查询搜索半径 / 包围盒扩展用
};

// ---- 爆炸（type0，原版 Effect::solve0）----
void solveBomb(CombatEffectContext& ctx, entt::entity e, std::vector<entt::entity>& toDestroy) {
    auto& reg = ctx.move.registry;
    const auto& pos = reg.get<comp::Position>(e);
    const auto& fid = reg.get<comp::FactionId>(e);
    const auto& creator = reg.get<comp::Creator>(e);
    const auto& params = reg.get<comp::CombatEffectParams>(e);
    const int elapsedTicks = ctx.move.ttime - reg.get<comp::CombatEffectTimer>(e).createdTick;
    const auto& cfg = ctx.move.config;

    const double radius =
        std::sqrt(static_cast<double>(elapsedTicks) * cfg.effect.bomb.expansionRate + 1.0)
        * params.p0;  // p0 = bomb_range
    if (elapsedTicks % cfg.effect.bomb.conquerEveryTicks == 0) {
        // 征服：以 (x,y) 为圆心、半径 radius 内所有格（判定用格心距 < radius）。
        // 全密铺统一：rowRange/colRange 保守扫描 + 格心距（迭代顺序固定 → RNG 确定）。
        const TilingGeom& g = ctx.move.map.geom();
        int r0, r1, c0, c1;
        g.rowRange(pos.x - radius, pos.y - radius, pos.x + radius, pos.y + radius, r0, r1);
        for (int r = r0; r <= r1; ++r) {
            g.colRange(pos.x - radius, pos.x + radius, r, c0, c1);
            for (int c = c0; c <= c1; ++c) {
                const int B = g.baseCount();
                for (int b = 0; b < B; ++b) {
                    const int idx = g.cellIndexAt(r, c, b);
                    if (idx < 0) continue;
                    double ccx, ccy;
                    g.cellCenter(idx, ccx, ccy);
                    if (math::distance(ccx, ccy, pos.x, pos.y) < radius)
                        conquerAtIndex(ctx.move, idx, fid.value, creator.unitType,
                                       /*originIndex=*/-1,
                                       /*sourceCategory=*/creator.sourceCategory,
                                       /*attackerPosValid=*/true, creator.x, creator.y);
                }
            }
        }
        // 击杀：圆内敌方活兵（击杀者 = 创建者快照）。P9：子弹不受特效伤害（仅自身规则支配）。
        for (auto a : ctx.move.spatialHash.queryCircle(reg, pos.x, pos.y, radius)) {
            if (reg.all_of<comp::Dead>(a)) continue;
            if (reg.all_of<comp::Projectile>(a)) continue;
            if (!areEnemies(ctx.move.factions, fid.value, reg.get<comp::FactionId>(a).value))
                continue;  // 同势力 / 盟友不杀伤
            const auto& armyPos = reg.get<comp::Position>(a);
            markDead(ctx.move, a, armyPos.x, armyPos.y, creator.x, creator.y, creator.factionId,
                     creator.unitType, creator.sourceCategory);  // P11：击杀 credit=创建者
        }
    }
    if (elapsedTicks > cfg.effect.bomb.lifetimeTicks) toDestroy.push_back(e);  // 消亡
}

// ---- 地雷（type1，原版 Effect::solve1）----
void solveMine(CombatEffectContext& ctx, entt::entity e, std::vector<entt::entity>& toDestroy) {
    auto& reg = ctx.move.registry;
    const auto& pos = reg.get<comp::Position>(e);
    const auto& fid = reg.get<comp::FactionId>(e);
    const auto& creator = reg.get<comp::Creator>(e);
    const int elapsedTicks = ctx.move.ttime - reg.get<comp::CombatEffectTimer>(e).createdTick;
    const auto& mineCfg = ctx.move.config.effect.mine;

    bool explode = false;
    // 地雷触发距离与地雷自身显示/静态半径独立；爆炸半径应用通用与地雷专属增幅。
    const auto& fmodsMine = ctx.move.factions[static_cast<size_t>(fid.value)].mods;
    if (elapsedTicks >= mineCfg.armTicks && elapsedTicks % mineCfg.checkEveryTicks == 0) {
        // 探测：敌方兵距雷 < triggerRadius + 兵碰撞半径 → 引爆（生成爆炸特效）。
        // Phase 9 修原版怪癖：首个命中即 break → 每雷只产生一个爆炸（原版无 break，
        // 多个敌兵在范围内会产生多个爆炸特效）。
        const double searchRadius = mineCfg.triggerRadius + ctx.maxArmySize;
        for (auto a : ctx.move.spatialHash.queryCircle(reg, pos.x, pos.y, searchRadius)) {
            if (reg.all_of<comp::Dead>(a)) continue;
            if (reg.all_of<comp::Projectile>(a)) continue;  // P9：子弹不触发地雷
            if (!areEnemies(ctx.move.factions, fid.value, reg.get<comp::FactionId>(a).value))
                continue;  // 同势力 / 盟友不触发
            const auto& armyPos = reg.get<comp::Position>(a);
            const double armyRadius = reg.get<comp::Collider>(a).radius;
            if (math::distance(armyPos.x, armyPos.y, pos.x, pos.y)
                < mineCfg.triggerRadius + armyRadius) {
                const double bombRadius =
                    mineCfg.triggerBombRadius
                    * fmodsMine.explosionRadiusAdd
                    * fmodsMine.mineExplosionRadiusAdd;
                SpawnSystem::spawnCombatEffect(ctx.sim, pos.x, pos.y, fid.value, CombatEffectType::bomb,
                                         bombRadius, creator);
                explode = true;
                break;  // 每雷只爆一次
            }
        }
    }
    else if (elapsedTicks >= static_cast<int>(mineCfg.timeoutTicks * fmodsMine.mineTimeoutMult)) {
        // 超时自爆：爆炸半径统一使用 triggerBombRadius 及紫色势力加成。
        const double bombRadius =
            mineCfg.triggerBombRadius
            * fmodsMine.explosionRadiusAdd
            * fmodsMine.mineExplosionRadiusAdd;
        SpawnSystem::spawnCombatEffect(ctx.sim, pos.x, pos.y, fid.value, CombatEffectType::bomb, bombRadius,
                                 creator);
        explode = true;
    }
    if (explode) toDestroy.push_back(e);
}

// ---- 激光（type2，原版 Effect::solve2）----
void solveLaser(CombatEffectContext& ctx, entt::entity e, std::vector<entt::entity>& toDestroy) {
    auto& reg = ctx.move.registry;
    const auto& pos = reg.get<comp::Position>(e);
    const auto& fid = reg.get<comp::FactionId>(e);
    const auto& creator = reg.get<comp::Creator>(e);
    auto& params = reg.get<comp::CombatEffectParams>(e);
    const int elapsedTicks = ctx.move.ttime - reg.get<comp::CombatEffectTimer>(e).createdTick;
    const auto& laserCfg = ctx.move.config.effect.laser;

    // P7：激光寿命/长度/宽度 × 势力增益（基线各乘数 1.0 → 恒等，行为不变）。
    const auto& fmods = ctx.move.factions[static_cast<size_t>(fid.value)].mods;
    const double durMult = fmods.laserDurationMult;
    const double lenMult = fmods.laserLengthMult;
    if (elapsedTicks > static_cast<int>(laserCfg.durationTicks * durMult)) {  // 求解前先判寿命
        toDestroy.push_back(e);
        return;
    }

    double& angle = params.p0;        // 原版 lsdouble1（光束方向角，快照序列化保留）
    double& finalLength = params.p1;  // 原版 lsdouble2
    double& lstLength = params.p2;    // 原版 lsdouble3
    if (elapsedTicks == 0) lstLength = 0;

    const double totalLength = laserCfg.length * lenMult;
    double remLength = totalLength;
    double originX = pos.x;
    double originY = pos.y;
    int goalCellIdx = -1;
    bool blockedByMountain = false;
    // 全密铺统一：crossEdge 逐格延伸（顶点 nudge；RNG 0 次）。
    // 地形系统 §4.3：非山→山在边界截断（不征服被挡格）；山→山通过；盟友领土穿过；
    // 进入可征服敌方陆地时停止（仅在尖端实际到达该边界时征服）。
    const TilingGeom& g = ctx.move.map.geom();
    goalCellIdx = g.worldToCell(originX, originY);
    if (goalCellIdx < 0) {
        originX = std::clamp(originX, kEps, g.worldWidth() - kEps);
        originY = std::clamp(originY, kEps, g.worldHeight() - kEps);
        goalCellIdx = g.worldToCell(originX, originY);
    }
    while (remLength > 0 && goalCellIdx >= 0) {
        const int crossed = g.crossEdge(goalCellIdx, originX, originY, angle, remLength);
        if (crossed == -2) break;  // 走完：尖端格 = 当前格
        if (crossed == -1) {       // 顶点：nudge 穿越
            originX += kEps * std::cos(angle);
            originY += kEps * std::sin(angle);
            goalCellIdx = g.worldToCell(originX, originY);
            if (goalCellIdx < 0) {  // 出界停止
                originX = std::clamp(originX, kEps, g.worldWidth() - kEps);
                originY = std::clamp(originY, kEps, g.worldHeight() - kEps);
                goalCellIdx = g.worldToCell(originX, originY);
            }
            continue;
        }
        int nr, nc;
        g.neighborRaw(goalCellIdx, crossed, nr, nc);
        if (nr < 0 || nr >= g.rows || nc < 0 || nc >= g.cols) break;  // 出界停止
        const int nb = g.neighbor(goalCellIdx, crossed);
        if (nb < 0) break;
        const MapTerrain fromTerrain = ctx.move.map.atIndex(goalCellIdx).terrain;
        const MapCell& gc = ctx.move.map.atIndex(nb);
        // 山地阻挡优先于敌方领土征服：被挡山格不征服，尖端截断在边界。
        if (terrainBlocksProjectilePath(fromTerrain, gc.terrain)) {
            blockedByMountain = true;
            break;
        }
        goalCellIdx = nb;
        // 进入非己方陆地停止：盟友领土视同己方 → 激光穿过（见开发文档 §5.2）。
        if (isLandCell(gc) && areEnemies(ctx.move.factions, fid.value, gc.belongi)) break;
    }
    // 本次实际可达长度，再应用本 tick 延伸上限；伤害/占领/渲染都只用这一个长度。
    const double actualReach = totalLength - remLength;

    const double extendLimit = lstLength + laserCfg.extendPerTick;
    const double length = std::min(actualReach, extendLimit);
    // 击杀：到线段（起点 -> angle,length）垂距 <= 兵size+0.1 的敌方活兵。
    // 用包围盒候选（线段 AABB 按 maxArmySize+0.1 扩展）再精确过滤，等价原版全量扫描。
    const double killWidth = laserCfg.killExtraRadius * fmods.laserWidthMult;  // 激光变宽（P7）
    const double endX = pos.x + std::cos(angle) * length;
    const double endY = pos.y + std::sin(angle) * length;
    const double margin = ctx.maxArmySize + killWidth;
    const double boxX0 = std::min(pos.x, endX) - margin, boxX1 = std::max(pos.x, endX) + margin;
    const double boxY0 = std::min(pos.y, endY) - margin, boxY1 = std::max(pos.y, endY) + margin;
    for (auto a : ctx.move.spatialHash.queryAABB(reg, boxX0, boxY0, boxX1, boxY1)) {
        if (reg.all_of<comp::Dead>(a)) continue;
        if (reg.all_of<comp::Projectile>(a)) continue;  // P9：激光不杀子弹
        if (!areEnemies(ctx.move.factions, fid.value, reg.get<comp::FactionId>(a).value))
            continue;  // 同势力 / 盟友不杀伤
        const auto& armyPos = reg.get<comp::Position>(a);
        const double dist =
            math::pointDistanceFromSegment(armyPos.x, armyPos.y, pos.x, pos.y, angle, length);
        if (dist <= reg.get<comp::Collider>(a).radius + killWidth) {
            markDead(ctx.move, a, armyPos.x, armyPos.y, creator.x, creator.y, creator.factionId,
                     creator.unitType, creator.sourceCategory);  // P11：击杀 credit=创建者
        }
    }

    // 长度渐进：实际可达长度未到本 tick 上限（遇敌领土/边界/山）→ 尖端格征服（被山挡时
    // 不征服）；否则本 tick 至多增长 extendPerTick（增长时不征服）。
    if (actualReach < extendLimit) {
        if (!blockedByMountain && goalCellIdx >= 0)
            // P11：credit=创建者；建筑 §3：攻占者位置 = 创建者位置。
            conquerAtIndex(ctx.move, goalCellIdx, fid.value, creator.unitType,
                           /*originIndex=*/-1,
                           /*sourceCategory=*/creator.sourceCategory,
                           /*attackerPosValid=*/true, creator.x, creator.y);
        finalLength = length;
    } else {
        finalLength = extendLimit;
    }
    lstLength = finalLength;
}

}  // namespace

void CombatEffectSystem::update(Simulation& sim) {
    auto& reg = sim.registry();
    // 快照特效列表：求解中新增的特效（地雷引爆的爆炸）下一 tick 再参与，保证确定性。
    // P9 确定性：按实体 id 降序迭代（与存储序无关 → 读档后 RNG/征服顺序与直跑一致）。
    auto view = reg.view<comp::CombatEffectTypeId, comp::CombatEffectTimer,
                          comp::CombatEffectParams>();
    std::vector<entt::entity> effects(view.begin(), view.end());
    std::sort(effects.begin(), effects.end(), [](entt::entity a, entt::entity b) {
        return entt::to_integral(a) > entt::to_integral(b);
    });
    if (effects.empty()) return;

    // 特效查询需要军队移动后的位置：重建空间哈希。
    sim.spatialHash().build(reg, sim.map().geom());  // P12：按密铺格分桶

    CombatEffectContext ctx{sim, MovementSystem::makeContext(sim),
                            CombatSystem::maxArmyRadius(sim.config())};
    std::vector<entt::entity> toDestroy;
    for (auto e : effects) {
        if (!reg.valid(e)) continue;
        switch (reg.get<comp::CombatEffectTypeId>(e).type) {
            case CombatEffectType::bomb: solveBomb(ctx, e, toDestroy); break;
            case CombatEffectType::mine: solveMine(ctx, e, toDestroy); break;
            case CombatEffectType::laser: solveLaser(ctx, e, toDestroy); break;
        }
    }
    for (auto e : toDestroy) {
        if (reg.valid(e)) reg.destroy(e);
    }
}

}  // namespace lw
