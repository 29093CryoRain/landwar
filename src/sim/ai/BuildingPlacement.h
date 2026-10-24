// BuildingPlacement.h — 建筑 AI 放置策略（建筑系统规格 §8.3）。
// 每种建筑一个**纯函数**（可无头单测）：输入 = 势力 + 地图 + 配置，输出 = 一个 BuildOrder
// 或"本 tick 不选该建筑"。决策走注入的 Rng（`sim.rng()`），采样次数进 buildings.jsonc，
// 保证可复现（规格 §8.2）。放置**不推进** `Faction::spawnAngle`（产兵方向轮转只属于产兵）。
#pragma once

#include <optional>
#include <vector>

#include "core/Random.h"
#include "world/Faction.h"
#include "world/Map.h"

namespace lw {

struct Config;
class Simulation;

class BuildingPlacement {
public:
    // 该势力是否要参与建筑 AI 决策（玩家势力 aiId==1 → 否；死亡 → 否）。
    static bool wantsBuildingDecision(const Simulation& sim, int factionId);
    // 决策并至多入队 1 项（走 Simulation::enqueueBuildOrder，与玩家同一队列/结算路径）。
    static void decideAndEnqueue(Simulation& sim, int factionId);

    // 位置选择（规格 §8.3）：在已抽样的合法候选里按建筑类型策略取一个格；无合适 → -1。
    // 与 chooseFacing 分开：位置策略对炮塔/转向塔需要"先定朝向再评分"，故内部会调 chooseFacing。
    static int choosePlacement(Simulation& sim, const Faction& faction, BuildingType type,
                               const std::vector<int>& candidates);
    // 朝向选择：炮塔/转向塔用各自策略；其余恒 0（无方向建筑）。
    static double chooseFacing(Simulation& sim, const Faction& faction, BuildingType type,
                               int cell);

    // ---- 分类型策略（纯函数；供单测直接调；参数全是引用/值，不依赖 Simulation）----
    // 候选格抽样：己方合法格（canPlace 语义）中随机取 count 个（顺序确定：Rng 调用序固定）。
    // 返回**去重后**的格下标列表（可少于 count）。
    static std::vector<int> samplePlaceableCells(const Map& map, const Config& cfg,
                                                 const Faction& faction, BuildingType type,
                                                 int count, Rng& rng);
    // 炮塔：随机采样若干方向，沿方向模拟子弹（只算经过的格，不建实体、不判定），
    // 取"经过敌格最多"的方向。模拟口径见 .docs/建筑系统开发规格.md §8.3。
    static double chooseTurretFacing(const Map& map, const std::vector<Faction>& factions,
                                     const Config& cfg, const Faction& faction, int cellIndex,
                                     Rng& rng);
    // 转向塔：随机采样方向，从该格沿方向走一段距离，取"经过敌格最多"的方向（= 把兵导向敌方）。
    static double chooseTurnTowerFacing(const Map& map, const std::vector<Faction>& factions,
                                        const Config& cfg, const Faction& faction, int cellIndex,
                                        Rng& rng);
    // 沿 direction 模拟一颗武器子弹经过的敌格数（规格 §8.3：读取实际弹速与寿命，走与
    // ProjectileSystem 相同的 ProjectileTraversal；**忽略**抖动与命中）。
    static int countEnemyCellsOnPath(const Map& map, const std::vector<Faction>& factions,
                                     const Config& cfg, const Faction& faction, int cellIndex,
                                     double directionRad, double bulletSpeed,
                                     double lifespanTicks);
    // 沿 direction 逐格前进 maxSteps 格经过的敌格数（转向塔策略；遇海停止）。
    static int countEnemyCellsAlong(const Map& map, const std::vector<Faction>& factions,
                                    const Faction& faction, int cellIndex, double directionRad,
                                    int maxSteps);
};

}  // namespace lw
