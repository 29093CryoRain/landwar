// BuildingSystem.cpp — 建筑队首结算 + AI 决策入队 + 拆除对账（建筑系统规格 §3/§4/§8）。
// 三个入口：
//   BuildingSystem::update            —— SimStage::Building：队首结算 → AI 决策入队（按 turnOrder）
//   BuildingReconcileSystem::update   —— SimStage::BuildingReconcile：消费待拆记录（幂等）
//   BuildingRules::*                  —— 放置/结算的唯一判定入口（入队与结算共用）
#include "sim/systems/BuildingRules.h"

#include <cassert>
#include <cmath>

#include <spdlog/spdlog.h>

#include "core/MathUtil.h"
#include "core/Simulation.h"
#include "sim/ai/BuildingPlacement.h"
#include "sim/systems/SpawnSystem.h"

namespace lw {

namespace {

// 建筑贴图/朝向无关：弹药库 onDestroy 的默认方向（无攻占者位置时的兜底）。
constexpr double kDefaultEffectAngle = 0.0;

// 把建筑 onDestroy 的效果列表落成实体（规格 §5.2：弹药库 = bomb + laser + mine，吃拥有者科技）。
// 位置 = 建筑所在格中心；方向 = 指向攻占者（弹药库"释放一次激光"的合理朝向）；
// credit = 建筑所属势力 + 建筑类型（击杀按建筑类别计入统计，规格 §9）。
void spawnOnDestroyEffects(Simulation& sim, const Building& b,
                           const PendingDemolition& pending) {
    const Config& cfg = sim.config();
    const Faction& owner = sim.faction(b.ownerId);
    const FactionMods& mods = owner.mods;
    double wx = 0.0, wy = 0.0;
    sim.map().cellCenter(b.cellIndex, wx, wy);
    double angle = kDefaultEffectAngle;
    if (pending.conquerorX != 0.0 || pending.conquerorY != 0.0) {
        // atan2 的退化输入（同一点）返回 0，与默认方向一致，无需特判。
        angle = std::atan2(pending.conquerorY - wy, pending.conquerorX - wx);
    }
    comp::Creator creator;
    creator.x = wx;
    creator.y = wy;
    creator.factionId = b.ownerId;
    creator.unitType = static_cast<int>(b.type);
    creator.sourceCategory = kCreditFromBuilding;
    for (DeathEffect effect : cfg.buildingDef(b.type).onDestroy) {
        switch (effect) {
            case DeathEffect::bomb: {
                // 等同爆炸兵：半径 = bomb.baseRadius × 通用爆炸增幅 × 爆炸兵专属增幅。
                const double radius = cfg.effect.bomb.baseRadius * mods.explosionRadiusAdd
                                      * mods.bombExplosionRadiusAdd;
                SpawnSystem::spawnCombatEffect(sim, wx, wy, b.ownerId, CombatEffectType::bomb, radius,
                                               creator);
                break;
            }
            case DeathEffect::laser: {
                // 等同激光兵：位置 + 方向 + 参数槽（p0=角；p1/p2 由 CombatEffectSystem 推进）。
                const int beams = 1 + mods.laserExtraBeams;
                for (int i = 0; i < beams; ++i) {
                    double beamAngle = angle;
                    if (beams > 1)
                        beamAngle += cfg.effect.laser.beamSpreadPIFrac * kPi
                                     * (static_cast<double>(i) - (beams - 1) * 0.5);
                    SpawnSystem::spawnCombatEffect(sim, wx, wy, b.ownerId, CombatEffectType::laser,
                                                   beamAngle, creator);
                }
                break;
            }
            case DeathEffect::mine: {
                // 等同地雷兵：布设在建筑格中心（就绪延迟/超时/引爆半径均走 effect.mine 配置）。
                SpawnSystem::spawnCombatEffect(sim, wx, wy, b.ownerId, CombatEffectType::mine, 0.0,
                                               creator);
                break;
            }
            case DeathEffect::none: break;
        }
    }
}

}  // namespace

// ---- BuildingRules ----

bool BuildingRules::hasSeaNeighbor(const Map& map, int cellIndex) {
    const TilingGeom& g = map.geom();
    if (cellIndex < 0 || cellIndex >= map.cellCount()) return false;
    const int n = g.neighborCount(cellIndex);
    for (int k = 0; k < n; ++k) {
        const int nb = g.neighbor(cellIndex, k);
        if (nb >= 0 && !map.atIndex(nb).land) return true;
    }
    return false;
}

bool BuildingRules::cellQueued(const Faction& faction, int cellIndex) {
    for (const BuildOrder& order : faction.buildQueue)
        if (order.cellIndex == cellIndex) return true;
    return false;
}

bool BuildingRules::canPlaceCell(const Map& map, const Config& cfg, const Faction& faction,
                                  BuildingType type, int cellIndex) {
    if (cellIndex < 0 || cellIndex >= map.cellCount()) return false;
    const MapCell& cell = map.atIndex(cellIndex);
    if (!cell.land) return false;                     // 必须陆地
    if (cell.belongi != faction.id) return false;      // 必须己方（不含盟友；规格 §6.2）
    if (cell.cityId >= 0) return false;                // 非城市基建格
    if (cell.buildingId >= 0) return false;            // 一格一个建筑
    const Config::Building& def = cfg.buildingDef(type);
    if (def.requiresCoastal && !hasSeaNeighbor(map, cellIndex)) return false;
    return true;
}

bool BuildingRules::canPlace(const Simulation& sim, int factionId, BuildingType type,
                             int cellIndex) {
    if (factionId <= 0 || factionId >= sim.factionCount()) return false;
    return canPlaceCell(sim.map(), sim.config(), sim.faction(factionId), type, cellIndex);
}

bool BuildingRules::canEnqueue(const Simulation& sim, int factionId, BuildingType type,
                               int cellIndex) {
    if (!canPlace(sim, factionId, type, cellIndex)) return false;
    return !cellQueued(sim.faction(factionId), cellIndex);
}

bool BuildingRules::canErase(const Simulation& sim, int factionId, int cellIndex) {
    if (factionId <= 0 || factionId >= sim.factionCount()) return false;
    if (cellIndex < 0 || cellIndex >= sim.map().cellCount()) return false;
    const int bid = sim.map().buildingAt(cellIndex);
    if (bid < 0) return false;
    return sim.map().building(bid).ownerId == factionId;
}

bool BuildingRules::canEnqueueErase(const Simulation& sim, int factionId, int cellIndex) {
    if (!canErase(sim, factionId, cellIndex)) return false;
    return !cellQueued(sim.faction(factionId), cellIndex);
}

double BuildingRules::price(const Simulation& sim, int factionId, BuildingType type) {
    const double base = sim.config().buildingDef(type).cost;
    const auto& mult = sim.faction(factionId).mods.buildingCostMult;
    return base * mult[static_cast<size_t>(static_cast<int>(type))];
}

// ---- BuildingSystem ----

void BuildingSystem::settleHead(Simulation& sim, int factionId) {
    Faction& faction = sim.faction(factionId);
    if (!faction.alive) return;
    if (faction.buildQueue.empty()) return;
    auto it = faction.buildQueue.begin();
    const BuildOrder& order = *it;

    if (order.kind == BuildOrder::Kind::Build) {
        // 队首不可建（除"队列成员资格"外按 §4.2 判定）→ 出队丢弃，**不退款**。
        if (!BuildingRules::canPlace(sim, factionId, order.type, order.cellIndex)) {
            faction.buildQueue.erase(it);
            return;
        }
        // 经济不足 → 队首等待（不跳过，保持"解决队首"语义）。
        const double cost = BuildingRules::price(sim, factionId, order.type);
        if (faction.economy < cost) return;
        const int id =
            sim.map().addBuilding(order.type, factionId, order.cellIndex, order.facingRad);
        if (id < 0) {  // 防御：canPlace 已排除；竞态不可能存在（单线程）
            faction.buildQueue.erase(it);
            return;
        }
        faction.economy -= cost;
        ++faction.buildingCount;
        faction.buildingProducedCost[static_cast<size_t>(static_cast<int>(order.type))] += cost;
        faction.buildQueue.erase(it);
        return;
    }

    // EraseDemolish：己方擦除 → 销毁己方建筑（Erased，**不触发** onDestroy）；不返还经济。
    if (!BuildingRules::canErase(sim, factionId, order.cellIndex)) {
        faction.buildQueue.erase(it);  // 建筑已不存在/已易主 → 出队丢弃
        return;
    }
    const int bid = sim.map().buildingAt(order.cellIndex);
    sim.map().removeBuilding(bid);
    faction.buildingCount = sim.map().buildingCountOf(factionId);
    faction.buildQueue.erase(it);
}

void BuildingSystem::update(Simulation& sim) {
    // 每势力每 tick 至多结算队首 1 项，顺序按已洗牌的 turnOrder（与经济/产兵同一轮，规格 §4.3）。
    for (int playerIdx : sim.turnOrder()) {
        const int factionId = sim.factionIdForTurnIndex(playerIdx);
        settleHead(sim, factionId);
        // AI 决策入队（玩家势力走 aiId=1 → 不入队；AI 与玩家共用同一队列与结算路径）。
        if (BuildingPlacement::wantsBuildingDecision(sim, factionId))
            BuildingPlacement::decideAndEnqueue(sim, factionId);
    }
}

// ---- TurretSystem（炮塔周期射击）----

void TurretSystem::update(Simulation& sim) {
    Map& map = sim.map();
    if (map.buildingCount() == 0) return;
    // 按注册表下标升序迭代（顺序确定；与 RNG 无关：炮塔发射不消耗 Rng）。
    for (int id = 0; id < map.buildingCount(); ++id) {
        Building& b = map.building(id);
        if (b.id < 0) continue;  // 墓碑
        const Config::Building& def = sim.config().buildingDef(b.type);
        const Config::Weapon& weapon = sim.config().weapon(def.weapon);
        // 建筑只认"有周期动作 + 有周期"的武器；炮塔的 profile 用 fireTurret（语义标记），
        // 也接受兵种动作（数据上把炮塔指向 pistol profile 也能工作）。
        if (weapon.periodic == PeriodicAction::none || weapon.periodTicks <= 0) continue;
        // 射速增益：建筑→profile 的显式映射（炮塔用手枪 profile → 读手枪列的 actionRateMult）。
        // 规格 §5.4：科技加成按 profile 寻址；第一批只有炮塔射击，映射落在 weapon id 上。
        const int rateIndex = sim.config().weaponIndex(def.weapon);
        double rate = 1.0;
        if (rateIndex >= 0 && rateIndex < kArmyTypeCount)
            rate = sim.faction(b.ownerId).mods.actionRateMult[static_cast<size_t>(rateIndex)];
        const int period =
            std::max(1, static_cast<int>(std::llround(static_cast<double>(weapon.periodTicks) / rate)));
        if (++b.actionCounter < period) continue;
        b.actionCounter = 0;
        double wx = 0.0, wy = 0.0;
        map.cellCenter(b.cellIndex, wx, wy);
        // 炮塔只有一个方向（facingRad）：单发（bulletCount==1 的 profile）。多发 profile 在此
        // 按"正前方扇形均布"展开，与兵种的 firePistol 语义不同（炮塔不散射）。
        const int count = std::max(1, weapon.bulletCount);
        for (int i = 0; i < count; ++i) {
            double angle = b.facingRad;
            if (count > 1) {
                const double half = kPi * weapon.bulletSpreadPIFrac / 2.0;
                angle = b.facingRad - half + (2.0 * half) * i / (count - 1);
            }
            SpawnSystem::spawnWeaponProjectile(
                sim, wx, wy, b.ownerId, weapon, angle, weapon.bulletSpeed,
                static_cast<ArmyType>(rateIndex >= 0 && rateIndex < kArmyTypeCount ? rateIndex : 0),
                kCreditFromBuilding);
        }
    }
}

// ---- BuildingReconcileSystem ----

namespace {
// 该建筑是否已在待拆记录里（对账扫描判定"漏记"用）。
bool hasPendingRecord(const std::vector<PendingDemolition>& pending, int buildingId) {
    for (const PendingDemolition& p : pending)
        if (p.buildingId == buildingId) return true;
    return false;
}
}  // namespace

void BuildingReconcileSystem::update(Simulation& sim) {
    // 先兜底扫描"格已易主**且没有待拆记录**"（Debug assert 暴露遗漏路径；Release 拆掉但不生成
    // onDestroy 效果）。**有待拆记录的正常拆除不在此处理** —— 移动/爆炸/激光等所有征服路径都会
    // 记录，先扫描一律拆掉会把正常路径的 onDestroy 效果吞掉。
    // 又：**不能反查 MapCell::buildingId** —— 对账的一致性条件只有"建筑所在格是否已易主"，
    // 扫描全格会把测试/调试路径里手工摆的 buildingId（未登记注册表）当成漏记而误报。
    // 幂等：**无待拆记录时零开销**（规格 §3）——扫描只用于"漏记"这种不该发生的情况，
    // 没有记录就说明本阶段没有易主，无需遍历全部建筑（大图上建筑数可达数千）。
    Map& map = sim.map();
    const std::vector<PendingDemolition>& records = sim.pendingDemolitions();
    if (records.empty()) return;
    for (int id = 0; id < map.buildingCount(); ++id) {
        const Building& b = map.building(id);
        if (b.id < 0) continue;  // 墓碑
        if (b.cellIndex < 0 || b.cellIndex >= map.cellCount()) continue;
        const int owner = map.atIndex(b.cellIndex).belongi;
        if (owner == b.ownerId) continue;
        if (hasPendingRecord(records, b.id)) continue;  // 正常路径：下面统一消费
        assert(false && "BuildingReconcile: cell changed owner without a pending demolition record");
        spdlog::error("building {} (owner {}) lost its cell {} to {} without a demolition record; "
                      "removing without onDestroy effects",
                      b.id, b.ownerId, b.cellIndex, owner);
        sim.faction(b.ownerId).buildingCount = 0;  // 稍后统一重算
        map.removeBuilding(b.id);
    }
    // 消费待拆记录（幂等：无记录时零开销）。
    for (const PendingDemolition& pending : sim.pendingDemolitions()) {
        if (pending.buildingId < 0 || pending.buildingId >= map.buildingCount()) continue;
        const Building& b = map.building(pending.buildingId);
        if (b.id < 0) continue;  // 已被兜底扫描清掉
        if (pending.reason == DemolishReason::Conquered
            && pending.conquerorFactionId != b.ownerId) {
            spawnOnDestroyEffects(sim, b, pending);
        }
        map.removeBuilding(b.id);
    }
    sim.pendingDemolitions().clear();
    // 建筑数双簿记重算（拆除路径多、逐处增量易漂移；对账是天然收敛点）。
    for (Faction& f : sim.factions()) f.buildingCount = map.buildingCountOf(f.id);
}

}  // namespace lw
