// ProjectileTraversal.h — 子弹逐格线段遍历的唯一实现（地形系统 §4.1/§4.2）。
// 供 ProjectileSystem 与建筑 AI 的弹道路径评分共用：同样的速度、剩余寿命、地形寿命消耗
// 与"非山→山阻挡"规则；速度不受地形影响。不消耗 RNG、不查实体、不做命中判定。
#pragma once

#include <algorithm>
#include <cmath>

#include "core/Config.h"
#include "core/GameDefs.h"
#include "world/Map.h"
#include "world/TerrainRules.h"

namespace lw {

struct ProjectileTraversalResult {
    enum class Stop {
        Completed,      // 本 tick 时间用完（子弹继续存在）
        LifeExhausted,  // 寿命耗尽（调用方应在当前位置销毁）
        Blocked,        // 非山→山：在边界销毁
        OutOfBounds,    // 出界销毁
        Cancelled,      // 回调要求停止（例如命中敌兵）
    };
    Stop stop = Stop::Completed;
    int lastCell = -1;
    double remainingLifespan = 0.0;
};

// 从 (x,y) 沿 angle 以 speed 推进一个 tick；lifespan 为剩余寿命（tick，可小数）。
// 位置 (x,y) 原地更新。onEnter(cell) 在起始格与每次成功进入新格时调用；onFinish(x,y)
// 在每段推进结束后调用（含边界与终点）。回调返回 false → Cancelled。
template <typename OnEnter, typename OnFinish>
ProjectileTraversalResult traverseProjectile(const Map& map, const Config& cfg, double& x,
                                             double& y, double angle, double speed,
                                             double lifespan, OnEnter&& onEnter,
                                             OnFinish&& onFinish) {
    ProjectileTraversalResult result;
    // 时间/寿命同以 tick 计；舍入残值必须按耗尽处理，不能返回 Completed 后永久跳过移动。
    constexpr double kTimeEps = 1e-12;
    result.remainingLifespan = lifespan;
    if (!(lifespan > kTimeEps)) {
        result.remainingLifespan = 0.0;
        result.stop = ProjectileTraversalResult::Stop::LifeExhausted;
        return result;
    }
    const TilingGeom& g = map.geom();
    const double ww = map.worldWidth();
    const double wh = map.worldHeight();
    int cellIdx = g.worldToCell(x, y);
    if (cellIdx < 0) {
        x = std::clamp(x, kEps, ww - kEps);
        y = std::clamp(y, kEps, wh - kEps);
        cellIdx = g.worldToCell(x, y);
    }
    if (cellIdx < 0) {
        result.stop = ProjectileTraversalResult::Stop::OutOfBounds;
        return result;
    }
    result.lastCell = cellIdx;
    if (!onEnter(cellIdx)) {
        result.stop = ProjectileTraversalResult::Stop::Cancelled;
        return result;
    }

    double remainingTime = 1.0;
    if (!(speed > 0.0)) {
        // 静止子弹（测试/极端配置）：不移动，但寿命仍按时间 × 地形倍率消耗。
        const double cost = projectileLifespanCostMult(cfg, map.atIndex(cellIdx).terrain);
        result.remainingLifespan -= remainingTime * cost;
        if (result.remainingLifespan <= kTimeEps) {
            result.remainingLifespan = 0.0;
            result.stop = ProjectileTraversalResult::Stop::LifeExhausted;
        }
        return result;
    }
    while (remainingTime > kTimeEps && result.remainingLifespan > kTimeEps) {
        const MapTerrain terrain = map.atIndex(cellIdx).terrain;
        const double cost = projectileLifespanCostMult(cfg, terrain);
        const double lifespanDistance = result.remainingLifespan / cost * speed;
        const double timeDistance = remainingTime * speed;
        const double requested = std::min(lifespanDistance, timeDistance);
        if (!(requested > 0.0)) break;
        double remDist = requested;
        const int crossed = g.crossEdge(cellIdx, x, y, angle, remDist);
        const double traveled = std::max(0.0, requested - remDist);
        const double timeUsed = traveled / speed;
        result.remainingLifespan -= timeUsed * cost;
        remainingTime -= timeUsed;
        if (result.remainingLifespan <= kTimeEps) {
            result.remainingLifespan = 0.0;
            x = std::clamp(x, 0.0, ww);
            y = std::clamp(y, 0.0, wh);
            if (!onFinish(x, y)) {
                result.stop = ProjectileTraversalResult::Stop::Cancelled;
            } else {
                result.stop = ProjectileTraversalResult::Stop::LifeExhausted;
            }
            return result;
        }
        if (crossed == -2) {
            x = std::clamp(x, 0.0, ww);
            y = std::clamp(y, 0.0, wh);
            if (!onFinish(x, y)) {
                result.stop = ProjectileTraversalResult::Stop::Cancelled;
                return result;
            }
            break;
        }
        if (crossed == -1) {
            // 顶点/贴边：nudge 穿越；出界 → 销毁。nudge 不消耗模拟时间/寿命。
            // 真实换格也必须经过同一地形阻挡检查（不能借顶点绕进山）。
            const MapTerrain from = map.atIndex(cellIdx).terrain;
            x += kEps * std::cos(angle);
            y += kEps * std::sin(angle);
            const int nextCell = g.worldToCell(x, y);
            if (nextCell < 0) {
                result.stop = ProjectileTraversalResult::Stop::OutOfBounds;
                return result;
            }
            if (nextCell != cellIdx) {
                const MapTerrain to = map.atIndex(nextCell).terrain;
                if (terrainBlocksProjectilePath(from, to)) {
                    result.stop = ProjectileTraversalResult::Stop::Blocked;
                    return result;
                }
                cellIdx = nextCell;
                result.lastCell = cellIdx;
                if (!onEnter(cellIdx)) {
                    result.stop = ProjectileTraversalResult::Stop::Cancelled;
                    return result;
                }
            }
            continue;
        }
        int nr, nc;
        g.neighborRaw(cellIdx, crossed, nr, nc);
        if (nr < 0 || nr >= g.rows || nc < 0 || nc >= g.cols) {
            result.stop = ProjectileTraversalResult::Stop::OutOfBounds;
            return result;
        }
        const int nb = g.neighbor(cellIdx, crossed);
        if (nb < 0) {
            result.stop = ProjectileTraversalResult::Stop::OutOfBounds;
            return result;
        }
        const MapTerrain to = map.atIndex(nb).terrain;
        if (terrainBlocksProjectilePath(terrain, to)) {
            result.stop = ProjectileTraversalResult::Stop::Blocked;
            return result;
        }
        cellIdx = nb;
        result.lastCell = cellIdx;
        if (!onEnter(cellIdx)) {
            result.stop = ProjectileTraversalResult::Stop::Cancelled;
            return result;
        }
    }
    x = std::clamp(x, 0.0, ww);
    y = std::clamp(y, 0.0, wh);
    return result;
}

}  // namespace lw
