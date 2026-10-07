// BuildingPlacement.cpp — 建筑 AI 放置策略（建筑系统规格 §8.3）。
// 全部走注入的 Rng：采样顺序固定 → 同种子可复现（规格 §8.2）。
// 策略体（samplePlaceableCells / countEnemyCells* / choose*Facing）只读 Map/Config/Faction，
// 可无头直接单测；decideAndEnqueue 负责把结果接进 Simulation::enqueueBuildOrder。
#include "sim/ai/BuildingPlacement.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/Config.h"
#include "core/GameDefs.h"
#include "core/Simulation.h"
#include "sim/ConquestRules.h"
#include "sim/systems/BuildingRules.h"

namespace lw {

namespace {

// 该格是否为"敌方格"（含中立；不含己方与盟友）——与建筑交互语义一致（规格 §6.2：友方也不行）。
// 海不算敌格（建筑只关心陆地）。
bool isEnemyCell(const Map& map, const std::vector<Faction>& factions, const Faction& self,
                 int cellIndex) {
    if (cellIndex < 0 || cellIndex >= map.cellCount()) return false;
    const MapCell& cell = map.atIndex(cellIndex);
    if (!cell.land) return false;
    if (cell.belongi == self.id) return false;
    if (areAllied(factions, self.id, cell.belongi)) return false;
    return true;
}

// 沿 direction 选下一个格：在边邻里取"边中点 - 当前格中心"方向与 direction 点积最大者，
// 并排除来路（prev）。返回下一格下标；无法前进（到边界/无更优邻格）返回 -1。
// 为什么不用 crossEdge 从格中心走：格中心到任何边的距离都 > 一格宽（方格的 0.5 是下限，
// 三角形/五边形更大），用固定步长（1.0）会永远跨不过边、绕回同一条边 —— 逐格推进必须
// 直接按几何选邻格。这与"转向塔把兵导向某方向"的语义一致（兵会沿这个方向逐格前进）。
int stepTowards(const TilingGeom& g, int cellIndex, double directionRad, int prev) {
    const int n = g.neighborCount(cellIndex);
    const double dx = std::cos(directionRad), dy = std::sin(directionRad);
    double cx = 0.0, cy = 0.0;
    g.cellCenter(cellIndex, cx, cy);
    int best = -1;
    double bestDot = -2.0;
    for (int k = 0; k < n; ++k) {
        const int nb = g.neighbor(cellIndex, k);
        if (nb < 0 || nb == prev) continue;
        // 共享边的两个端点 → 中点方向即该邻格的出向。
        double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
        if (!g.cellEdge(cellIndex, k, ax, ay, bx, by)) continue;
        const double mx = (ax + bx) * 0.5 - cx, my = (ay + by) * 0.5 - cy;
        const double len = std::sqrt(mx * mx + my * my);
        if (len <= 0.0) continue;
        const double dot = (mx / len) * dx + (my / len) * dy;
        if (dot > bestDot) {
            bestDot = dot;
            best = nb;
        }
    }
    // 至少要朝前（dot > cos(90°) 的余量）：否则视为"走到边界/被挡住"。
    return bestDot > 0.05 ? best : -1;
}

}  // namespace

std::vector<int> BuildingPlacement::samplePlaceableCells(const Map& map, const Config& cfg,
                                                          const Faction& faction,
                                                          BuildingType type, int count, Rng& rng) {
    std::vector<int> out;
    if (count <= 0) return out;
    const int total = map.cellCount();
    if (total <= 0) return out;
    // 候选空间 = 己方合法格。**不建显式列表**（大图上是每 tick 的 O(格数) 内存/重建）：
    // 改为拒绝采样——随机取格，命中合法格才收；上限 = count × 12 次尝试（防病态地图死循环，
    // 不是玩法参数）。返回列表按命中顺序（= Rng 调用序）→ 可复现。
    const int maxTries = count * 12;
    std::unordered_set<int> seen;
    for (int i = 0; i < maxTries && static_cast<int>(out.size()) < count; ++i) {
        const int cell = rng.get(total - 1);  // [0, total-1]
        if (cell < 0 || cell >= total) continue;
        if (!seen.insert(cell).second) continue;
        if (!BuildingRules::canPlaceCell(map, cfg, faction, type, cell)) continue;
        out.push_back(cell);
    }
    return out;
}

int BuildingPlacement::countEnemyCellsOnPath(const Map& map, const std::vector<Faction>& factions,
                                             const Config& cfg, const Faction& faction,
                                             int cellIndex, double directionRad,
                                             int lifespanTicks) {
    // 模拟口径（规格 §8.3）：直线飞行、山地寿命惩罚、陆→山消失、山地外不减速；
    // **忽略**抖动与命中。计数单位是"经过的格"（从所在地开始），山地格额外扣寿命。
    // 说明：真实子弹的寿命按 tick 扣，这里按"经过的格数"扣（近似，规格允许"只算经过的格"）。
    if (cellIndex < 0 || cellIndex >= map.cellCount()) return 0;
    const TilingGeom& g = map.geom();
    const int penalty = std::max(0, cfg.projectile.mountainLifespanPenalty);
    int remaining = lifespanTicks;
    int inMountain = map.atIndex(cellIndex).mountain ? 1 : 0;
    int enemyCells = isEnemyCell(map, factions, faction, cellIndex) ? 1 : 0;
    int current = cellIndex;
    int prev = -1;
    const int guard = std::max(1, lifespanTicks) + 8;  // 每格至少扣 1 → 寿命即格数上限
    for (int step = 0; step < guard; ++step) {
        if (inMountain != 0) remaining -= penalty;
        remaining -= 1;
        if (remaining <= 0) break;
        const int next = stepTowards(g, current, directionRad, prev);
        if (next < 0) break;  // 出界/撞地图边界：真实子弹此处也会 nudge 或销毁
        prev = current;
        current = next;
        const MapCell& cell = map.atIndex(current);
        if (cell.mountain && inMountain == 0) break;  // 陆→山：子弹消失
        inMountain = cell.mountain ? 1 : 0;
        if (isEnemyCell(map, factions, faction, current)) ++enemyCells;
    }
    return enemyCells;
}

int BuildingPlacement::countEnemyCellsAlong(const Map& map, const std::vector<Faction>& factions,
                                            const Faction& faction, int cellIndex,
                                            double directionRad, int maxSteps) {
    if (cellIndex < 0 || cellIndex >= map.cellCount()) return 0;
    const TilingGeom& g = map.geom();
    int current = cellIndex;
    int prev = -1;
    int enemyCells = 0;
    for (int step = 0; step < std::max(1, maxSteps); ++step) {
        const int next = stepTowards(g, current, directionRad, prev);
        if (next < 0) break;  // 到边界/无路可走：模拟结束
        prev = current;
        current = next;
        if (!map.atIndex(current).land) break;  // 走到海里就停（把兵导向陆地才有意义）
        if (isEnemyCell(map, factions, faction, current)) ++enemyCells;
    }
    return enemyCells;
}

double BuildingPlacement::chooseTurretFacing(const Map& map, const std::vector<Faction>& factions,
                                             const Config& cfg, const Faction& faction,
                                             int cellIndex, Rng& rng) {
    const int sampleCount = std::max(1, cfg.buildingsCfg.facingSampleCount);
    const Config::Weapon& weapon = cfg.weapon(cfg.buildingDef(BuildingType::turret).weapon);
    const int lifespan = std::max(1, weapon.bulletLifespanTicks);
    double best = 0.0;
    int bestScore = -1;
    for (int i = 0; i < sampleCount; ++i) {
        const double angle = rng.range(0.0, 2.0 * kPi);
        const int score =
            countEnemyCellsOnPath(map, factions, cfg, faction, cellIndex, angle, lifespan);
        if (score > bestScore) {
            bestScore = score;
            best = angle;
        }
    }
    return best;
}

double BuildingPlacement::chooseTurnTowerFacing(const Map& map, const std::vector<Faction>& factions,
                                                const Config& cfg, const Faction& faction,
                                                int cellIndex, Rng& rng) {
    const int sampleCount = std::max(1, cfg.buildingsCfg.facingSampleCount);
    const int distance = std::max(1, cfg.buildingsCfg.directionSimDistance);
    double best = 0.0;
    int bestScore = -1;
    for (int i = 0; i < sampleCount; ++i) {
        const double angle = rng.range(0.0, 2.0 * kPi);
        const int score =
            countEnemyCellsAlong(map, factions, faction, cellIndex, angle, distance);
        if (score > bestScore) {
            bestScore = score;
            best = angle;
        }
    }
    return best;
}

bool BuildingPlacement::wantsBuildingDecision(const Simulation& sim, int factionId) {
    if (factionId <= 0 || factionId >= sim.factionCount()) return false;
    const Faction& faction = sim.faction(factionId);
    if (!faction.alive) return false;
    return faction.aiId != 1;  // 玩家势力走显式入队 API
}

void BuildingPlacement::decideAndEnqueue(Simulation& sim, int factionId) {
    Faction& faction = sim.faction(factionId);
    const Config& cfg = sim.config();
    // 公平调度堆（规格 §8.1）：键 = (已花费 + 单价) / 偏好，与产兵同一套语义。
    // **aiEnabled=false 的项在构建堆时直接跳过**（不得用偏好 0 表示禁用：现有键计算把
    // pref <= 0 当作 1.0）。
    // 按堆序**逐个尝试**：堆首那种建筑可能此刻根本没有合法落点（典型：港口要求临海，
    // 而该势力当前全在内陆；或某类型已无处可放）——此时应顺延到下一种，否则堆首会
    // 长期占位、把其余建筑全饿死。每次尝试都按同一键序，仍然"只入队 1 项/ tick"。
    std::vector<int> order;
    order.reserve(kBuildingTypeCount);
    for (int t = 0; t < kBuildingTypeCount; ++t) {
        if (cfg.buildings[static_cast<size_t>(t)].aiEnabled) order.push_back(t);
    }
    if (order.empty()) return;  // 全关（第一批默认）
    const auto keyOf = [&](int t) {
        const double price = BuildingRules::price(sim, factionId, static_cast<BuildingType>(t));
        const double pref = cfg.buildings[static_cast<size_t>(t)].aiPreference > 0.0
                                ? cfg.buildings[static_cast<size_t>(t)].aiPreference
                                : 1.0;
        return (faction.buildingProducedCost[static_cast<size_t>(t)] + price) / pref;
    };
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        const double ka = keyOf(a), kb = keyOf(b);
        if (ka != kb) return ka < kb;
        return a < b;  // 平局按类型序（确定性）
    });

    for (int t : order) {
        const BuildingType type = static_cast<BuildingType>(t);
        // 库存不足：堆序在前的先检查（后续更贵的必然也不足 → 直接结束）。
        if (faction.economy < BuildingRules::price(sim, factionId, type)) return;
        // 放置位置：先在己方合法格里随机抽样候选（顺序确定），再按策略评分取最优（规格 §8.3）。
        // 无候选 → 本 tick 不选该建筑，顺延到下一种。
        const std::vector<int> candidates =
            samplePlaceableCells(sim.map(), cfg, faction, type,
                                 std::max(1, cfg.buildingsCfg.placementSampleCount), sim.rng());
        if (candidates.empty()) continue;
        const int cell = choosePlacement(sim, faction, type, candidates);
        if (cell < 0) continue;  // 该类型此 tick 无合适落点（如弹药库找不到毗邻敌方的格）
        sim.enqueueBuildOrder(factionId, BuildOrder{BuildOrder::Kind::Build, type, cell,
                                                    chooseFacing(sim, faction, type, cell)});
        return;
    }
}

// 位置选择（规格 §8.3；candidates 已由调用方抽样）。
int BuildingPlacement::choosePlacement(Simulation& sim, const Faction& faction, BuildingType type,
                                       const std::vector<int>& candidates) {
    const Config& cfg = sim.config();
    if (candidates.empty()) return -1;
    switch (type) {
        case BuildingType::harbor:
            // 随机取一个可行的临海格（候选已由 canPlace 过滤 requiresCoastal）。
            return candidates[static_cast<size_t>(sim.rng().get(static_cast<int>(candidates.size()))
                                                  - 1)];
        case BuildingType::turret:
        case BuildingType::turn_tower: {
            int bestCell = -1;
            int bestScore = -1;
            const Config::Weapon& weapon = cfg.weapon(cfg.buildingDef(type).weapon);
            const int lifespan = std::max(1, weapon.bulletLifespanTicks);
            const int distance = std::max(1, cfg.buildingsCfg.directionSimDistance);
            for (int cell : candidates) {
                const double angle = (type == BuildingType::turret)
                                         ? chooseTurretFacing(sim.map(), sim.factions(), cfg, faction,
                                                              cell, sim.rng())
                                         : chooseTurnTowerFacing(sim.map(), sim.factions(), cfg,
                                                                 faction, cell, sim.rng());
                const int score =
                    (type == BuildingType::turret)
                        ? countEnemyCellsOnPath(sim.map(), sim.factions(), cfg, faction, cell, angle,
                                                lifespan)
                        : countEnemyCellsAlong(sim.map(), sim.factions(), faction, cell, angle,
                                               distance);
                if (score > bestScore) {
                    bestScore = score;
                    bestCell = cell;
                }
            }
            return bestCell;
        }
        case BuildingType::ammo_depot: {
            // 随机取一个毗邻敌方领土的可行格。
            std::vector<int> frontier;
            const TilingGeom& g = sim.map().geom();
            for (int cell : candidates) {
                const int n = g.neighborCount(cell);
                bool adjacent = false;
                for (int k = 0; k < n && !adjacent; ++k) {
                    const int nb = g.neighbor(cell, k);
                    if (nb >= 0 && isEnemyCell(sim.map(), sim.factions(), faction, nb))
                        adjacent = true;
                }
                if (adjacent) frontier.push_back(cell);
            }
            if (frontier.empty()) return -1;
            return frontier[static_cast<size_t>(sim.rng().get(static_cast<int>(frontier.size()))
                                                - 1)];
        }
        case BuildingType::count: return -1;
    }
    return -1;
}

// 朝向选择：需方向的建筑用规格 §8.3 的逐类型策略（每格单独评一次分）。
double BuildingPlacement::chooseFacing(Simulation& sim, const Faction& faction, BuildingType type,
                                       int cell) {
    const Config& cfg = sim.config();
    switch (type) {
        case BuildingType::turret:
            return chooseTurretFacing(sim.map(), sim.factions(), cfg, faction, cell, sim.rng());
        case BuildingType::turn_tower:
            return chooseTurnTowerFacing(sim.map(), sim.factions(), cfg, faction, cell, sim.rng());
        default:
            return 0.0;  // 无方向建筑恒 0（规格 §2）
    }
}

}  // namespace lw
