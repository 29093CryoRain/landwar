// TerrainRules.h — 地形规则的唯一入口（地形系统开发规格 §3/§4/§9）。
// 纯函数、无状态、不消耗 RNG：移速因子、子弹/激光的地形阻挡与子弹寿命消耗。
#pragma once

#include <algorithm>

#include "core/Config.h"
#include "world/MapDefinition.h"

namespace lw {

// 兵的地形速度因子（地形系统 §3.1）：
//   actualSpeed = baseSpeed × terrainSpeedFactor(...)
// baseSpeed 是"无地形速度"（含兵种/势力/科技/未来状态；不含地形），不是已经减速后的速度。
// 山地：现有倍率；mountainNoSlow 兵种为 1。海洋：sea.seaSpeedMult。沼泽：以
// v >= v0 × thresholdMult 分快/慢档（v = 该兵的无地形速度，v0 = army.baseSpeed）。
// 普通陆地：1。相邻沼泽不累乘——每次进入目标格按目标地形重算。
inline double terrainSpeedFactor(const Config& cfg, int unitType, MapTerrain terrain,
                                 double baseSpeed) {
    switch (terrain) {
        case MapTerrain::Sea:
            return cfg.sea.seaSpeedMult;
        case MapTerrain::Mountain:
            return slowsInMountain(cfg, unitType) ? cfg.terrain.mountain.speedMult : 1.0;
        case MapTerrain::Swamp: {
            const double threshold =
                cfg.army.baseSpeed * cfg.terrain.swamp.speedThresholdMult;
            return baseSpeed >= threshold ? cfg.terrain.swamp.speedMultFast
                                          : cfg.terrain.swamp.speedMultSlow;
        }
        case MapTerrain::Land:
        default:
            return 1.0;
    }
}

// 子弹/激光是否被"从 from 进入 to"阻挡（地形系统 §4.1）：非山 → 山阻挡；山 → 山允许。
// 包括海→山、沼泽→山以及离山后再次进山；与势力归属无关。
inline bool terrainBlocksProjectilePath(MapTerrain from, MapTerrain to) {
    return to == MapTerrain::Mountain && from != MapTerrain::Mountain;
}

// 子弹在某地形内每 tick 的寿命消耗倍率（地形系统 §4.2）：普通地形/沼泽/海洋 1，
// 山地读取 terrain.mountain.projectileLifespanCostMult。
inline double projectileLifespanCostMult(const Config& cfg, MapTerrain terrain) {
    return terrain == MapTerrain::Mountain ? cfg.terrain.mountain.projectileLifespanCostMult
                                           : 1.0;
}

}  // namespace lw
