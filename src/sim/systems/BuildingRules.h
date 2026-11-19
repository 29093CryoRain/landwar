// BuildingRules.h — 建筑放置/结算的**唯一判定入口**（建筑系统规格 §4.2/§4.3）。
// 入队校验与队首结算都走这里，保证"入队时判定"与"结算时判定"不出现两套规则；
// 唯一差别是队首结算不看"该格是否已在本势力队列中"（队首自身不计为重复）。
#pragma once

#include "core/Config.h"
#include "world/Faction.h"
#include "world/Map.h"

namespace lw {

class Simulation;

// 放置/拆除可行性（纯查询：不消耗 Rng、不改状态）。
class BuildingRules {
public:
    // 同上，但**不依赖 Simulation**（AI 放置策略/单测用）：factions 表提供盟友判定。
    static bool canPlaceCell(const Map& map, const Config& cfg, const Faction& faction,
                             BuildingType type, int cellIndex);
    // 该格能否建设施 type 的建筑（规格 §4.2「Build 项」）：
    //   格在界内 ∧ 陆地 ∧ 属于己方（**不含盟友**）∧ 非城市基建格 ∧ 该格无建筑 ∧
    //   建筑自身要求（requiresCoastal：至少一个边邻是海）。
    // 注意：**不含**"该格不在本势力队列中"这一条（队首自身不计为重复；入队时另外判）。
    static bool canPlace(const Simulation& sim, int factionId, BuildingType type, int cellIndex);
    // 入队时的完整校验 = canPlace ∧ 该格不在本势力队列的任何项里（同格重复排队在此拦下）。
    static bool canEnqueue(const Simulation& sim, int factionId, BuildingType type, int cellIndex);
    // 拆除判定（`Simulation::demolishBuilding` 的入口）：格在界内 ∧ **格属于该势力**
    //（拆除只作用于己方领土，§6.2）∧ 该格有**己方**建筑。
    static bool canDemolish(const Simulation& sim, int factionId, int cellIndex);
    // 该格是否已在某势力的建造队列中。
    static bool cellQueued(const Faction& faction, int cellIndex);
    // 该格是否有边邻是海（港口放置要求）。
    static bool hasSeaNeighbor(const Map& map, int cellIndex);
    // 结算造价 = 定义 cost × mods.buildingCostMult[type]。
    static double price(const Simulation& sim, int factionId, BuildingType type);
};

// 建筑系统（SimStage::Building，规格 §3/§4.3）：队首结算 → AI 决策入队。
class BuildingSystem {
public:
    static void update(Simulation& sim);
    // 单势力结算队首（至多 1 项）：经济足够则扣费落地；队首不可建 → 出队丢弃不退款；
    // 经济不足 → 队首**等待**（不跳过，保持"解决队首"语义）。
    static void settleHead(Simulation& sim, int factionId);
};

// 炮塔周期射击（SimStage::UnitAction，规格 §3/§5.4）：与兵同 tick 发射，子弹在本阶段之后的
// SimStage::Projectile 求解。射速与弹道都取自建筑引用的武器 profile（建筑不读 Config::units）；
// 射速增益按"兵种→profile"的显式映射寻址（炮塔用手枪的 profile → 读 mods 的手枪列）。
class TurretSystem {
public:
    // 炮塔按武器配置均匀展开扇形，供实际发射和 AI 评分共用。
    template <typename Fire>
    static void forEachShot(const Config::Weapon& weapon, double facing, Fire&& fire) {
        const int count = weapon.bulletCount;
        if (count == 1) {
            fire(facing);
            return;
        }
        const double half = kPi * weapon.bulletSpreadPIFrac / 2.0;
        for (int i = 0; i < count; ++i)
            fire(facing - half + (2.0 * half) * i / (count - 1));
    }

    static void update(Simulation& sim);
};

// 摧毁对账（SimStage::BuildingReconcile，规格 §3）：消费"待拆建筑"记录。
// 幂等：无记录时零开销；发现"格已易主但无记录"时 assert（Debug 暴露遗漏路径）+ 兜底拆除
// （Release 不生成 onDestroy 效果）。
class BuildingReconcileSystem {
public:
    static void update(Simulation& sim);
};

}  // namespace lw
