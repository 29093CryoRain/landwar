#include "sim/systems/MovementSystem.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "core/Simulation.h"
#include "sim/ConquestRules.h"
#include "world/TerrainRules.h"
#include "sim/systems/CombatSystem.h"

namespace lw {

namespace {

using Clock = std::chrono::steady_clock;

// 把一段时间累加到 Movement 内部细分计数器（剖析用；setMoveProfile 语义清晰）。
void setMoveProfile(std::uint64_t& slot, Clock::duration d) {
    slot += static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
}

// 逐兵子阶段计时（MoveProfile 非空才计；默认/单测 moveProfile=nullptr → 零开销）。
struct MoveTimer {
    std::uint64_t* slot = nullptr;
    Clock::time_point t0;
    MoveTimer(MoveProfile* p, std::uint64_t* s) : slot(p ? s : nullptr) {
        if (slot) t0 = Clock::now();
    }
    ~MoveTimer() {
        if (slot) {
            *slot += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
        }
    }
};

// Phase 3.1：反弹角偏置。每 tick 抖动已取消，改为反弹（地图墙/下海失败/征服反弹）时
// 添加一个随机小偏置，避免规则反射的对称性；一次 unit() 即完成一次取样。
double bounceJitter(const MoveContext& ctx) {
    return (ctx.rng.unit() * 2.0 - 1.0) * ctx.config.army.bounceJitterRangeRad;
}

// 方向角归一化到 (-π, π]。反弹/反向只关心方向（cos/sin 不变），归一化避免角度跨 tick
// 无界漂移；方/六/三/半正/Laves 统一走此约束（无密铺特判）。
double wrapAngle(double a) {
    a = std::fmod(a, 2.0 * kPi);
    if (a <= -kPi) a += 2.0 * kPi;
    if (a > kPi) a -= 2.0 * kPi;
    return a;
}

// 沿边线角（rad）反射方向角 + 随机小偏置：θ' = 2·lineAngle − θ。
// 方/六/三/半正/Laves 全部走同一条路径（边线角由 cellEdge 端点统一给出，见 edgeLineAngle）。
// 先归一化再叠抖动：方向保持在 (-π, π] 附近，不随多次反弹无界漂移。
void bounceLine(MoveContext& ctx, comp::Velocity& vel, double lineAngle) {
    vel.angle = wrapAngle(2.0 * lineAngle - vel.angle) + bounceJitter(ctx);
}

// 进入格处理的结果（原 bool 的扩展；二期反馈：过河停顿）。
struct EnterResult {
    bool bounced = false;      // true = 反弹（未进入目标格，调用方保持原格跟踪）
    bool riverPaused = false;  // true = 过河通过且已进入目标格 → 调用方结转剩余时间并推入格内侧
};

// 过河停顿：兵停在边上时，沿速度方向推进目标格内一小步（与密铺顶点穿越同一量级：相对格尺寸）。
// 否则下一 tick 的取整 / worldToCell 可能仍解析回原格 → 反复触发同一条河的河骰与停顿。
void nudgeIntoEnteredCell(const TilingGeom& g, comp::Position& pos, double angle) {
    const double nudge = std::max(1e-3, 0.02 * std::min(g.worldWidth(), g.worldHeight())
                                             / static_cast<double>(std::max(1, g.cols)));
    pos.x += nudge * std::cos(angle);
    pos.y += nudge * std::sin(angle);
}

// 穿越边的**线角**（rad）：统一取 cellEdge 两端点 atan2。方/六/三/半正/Laves 同一条路径，
// 无密铺特判（边线角相差 π 对反射等价，因结果会归一化）。
double edgeLineAngle(const TilingGeom& g, int index, int k) {
    double x0, y0, x1, y1;
    if (g.cellEdge(index, k, x0, y0, x1, y1)) return std::atan2(y1 - y0, x1 - x0);
    return 0.0;
}

// 建筑系统 §3：攻占者位置（待拆记录用）。兵移动路径能给出精确位置（弹药库 onDestroy
// 效果的方向来源）；特效路径给创建者位置（见 CombatEffectSystem）。
// 征服格（下标）归势力 factionId；开拓兵同时按规范序征服全部**边邻格**（P12：
// 与目标格共享公共边的相邻地块一次性征服——方 4（上/下/左/右，见 tiling_specs_regular.json
// 的 edgeOrder=[2,0,3,1]、六 6、三 3）。固定顺序保证势力8 攻占城市免费兵 RNG 消耗可复现。
// originIndex = 兵进入前的格（2026-09）：由 conquerIndex 一并尝试占领（顶点穿越绕过
// processEnteredCell 时也要把途经格补上；旧"终点格补占"已删除）。开拓的边邻扩散不重复带
// origin（目标格那一次已占），避免同一格被反复尝试。
void conquerCell(MoveContext& ctx, int cellIndex, int factionId, ArmyType type, int originIndex,
                 bool attackerPosValid, double attackerX, double attackerY) {
    MoveTimer conq(ctx.moveProfile, ctx.moveProfile ? &ctx.moveProfile->conquerNs : nullptr);
    conquerAtIndex(ctx, cellIndex, factionId, static_cast<int>(type), originIndex,
                   kCreditFromUnit, attackerPosValid, attackerX, attackerY);
    if (type == ArmyType::pioneer) {
        const TilingGeom& g = ctx.map.geom();
        for (int k = 0; k < g.neighborCount(); ++k) {
            const int nb = g.neighbor(cellIndex, k);
            if (nb >= 0)
                conquerAtIndex(ctx, nb, factionId, static_cast<int>(type), -1, kCreditFromUnit,
                               attackerPosValid, attackerX, attackerY);
        }
    }
}

// 建筑效果（建筑系统规格 §3）：
//   港口 —— 陆→海时，若**离开的格**（srcIdx）是己方港口格，则下海概率覆盖为 1.0
//           （在全局公式与势力 seaChanceMult 之后覆盖），并**照常掷一次骰**（不短路跳过 RNG）。
//   转向塔 —— 己方兵进入塔格后，**本 tick 剩余步长沿新方向**继续（改 vel.angle，速度不变）。
// 效果承受对象：港口/转向塔**仅对己方兵**生效（不含盟友；规格 §1）。
bool ownBuildingOfType(const MoveContext& ctx, int cellIndex, int factionId, BuildingType type) {
    const int bid = ctx.map.buildingAt(cellIndex);
    if (bid < 0) return false;
    const Building& b = ctx.map.building(bid);
    return b.ownerId == factionId && b.type == type;
}

// 进入格处理（地形系统 §3）：目标格已定（goalIdx），按 河 → 山 → 可占领性/敌方 的顺序判定。
// 成功进入后才提交目标地形速度效果（Speed = BaseSpeed × terrainSpeedFactor(目标地形)）；
// 任何反弹都保留源格速度。RNG 顺序与旧实现一致（河骰 + 过河抖动 + 下海/山/敌骰）。
// 返回 EnterResult：bounced / 过河停顿（调用方把本 tick 剩余**时间份额**结转到下一 tick）。
template <typename Bounce>
EnterResult processEnteredCell(MoveContext& ctx, int goalIdx, int srcIdx, int edgeK,
                               Bounce&& doBounce, comp::Velocity& vel, comp::Speed& speed,
                               comp::BaseSpeed& baseSpeed, comp::FactionId& fid,
                               comp::UnitType& unit, comp::LandHistory& hist,
                               comp::AllyGate& gate, double posSnapshotX, double posSnapshotY) {
    const auto& cfg = ctx.config;
    const MapCell& goalCell = ctx.map.atIndex(goalIdx);
    const MapTerrain srcTerrain = ctx.map.atIndex(srcIdx).terrain;
    const MapTerrain dstTerrain = goalCell.terrain;
    const bool srcLand = isLandTerrain(srcTerrain);
    const bool dstLand = isLandTerrain(dstTerrain);
    // 兵运动规范（开发文档 §4）：可占领性只由"势力 + 兵种 + 格"决定；海恒不可占领，
    // 但海洋走独立闸门（下海骰），不参与规则 1/2 分流。
    const int ut = static_cast<int>(unit.type);
    const bool srcConquerable = canConquerCell(ctx.map, ctx.factions, fid.value, ut, srcIdx);
    const bool dstConquerable = canConquerCell(ctx.map, ctx.factions, fid.value, ut, goalIdx);
    // 盟友边界闸门（开发文档 §12）：一次"盟友边界尝试" = 从非盟友土地一侧试图进入盟友领土。
    // 河骰 / 山骰失败与盟友规则反弹都发生在这条边界上，一并计入观测；规则 1/3 的直接穿过不计。
    const bool dstAllyLand =
        !dstConquerable && goalCell.belongi != fid.value
        && isAlliedLand(ctx.map, ctx.factions, fid.value, goalIdx);
    const bool atAllyBorder =
        dstAllyLand && !isAlliedLand(ctx.map, ctx.factions, fid.value, srcIdx);
    auto bounceAtBorder = [&] {
        if (atAllyBorder) gate.cusum += 1.0;
        doBounce();
    };
    int nextLastLandTime = hist.lastLandTime;
    bool crossedRiver = false;
    if (!dstLand && srcLand) {
        // 陆/山/沼 → 海：概率下海，失败反弹。
        double goSeaChance = (ctx.ttime - hist.lastLandTime + cfg.sea.goSeaChanceConst)
                             * ctx.goSeaProbability / cfg.sea.goSeaChanceDenominator;
        goSeaChance *= ctx.factions[static_cast<size_t>(fid.value)].mods.seaChanceMult;
        // 建筑系统 §3：己方港口格 → 覆盖为 1.0（在全局公式与 seaChanceMult 之后覆盖）。
        // **照常掷一次骰**（不短路跳过 RNG）：chance(1.0) 恒真但消耗一次 unit()。
        if (ownBuildingOfType(ctx, srcIdx, fid.value, BuildingType::harbor)) goSeaChance = 1.0;
        if (!ctx.rng.chance(goSeaChance)) {
            bounceAtBorder();
            return {true, false};
        }
    } else if (dstLand && srcLand) {
        // 河流系统 §6.1（R4）：河骰最前——失败 → 反弹并立即返回（速度/占领全部保持原样）。
        if (edgeK >= 0 && ctx.map.hasRiverEdge(srcIdx, edgeK)) {
            const double riverChance =
                std::clamp(cfg.river.crossChance
                               * cfg.units[ut].riverCrossMult,
                           0.0, 1.0);
            if (!ctx.rng.chance(riverChance)) {
                bounceAtBorder();
                return {true, false};
            }
            crossedRiver = true;
        }
        // 山地骰：目标为山（含山→山、陆→山、沼→山）都掷进入概率；失败反弹。
        if (dstTerrain == MapTerrain::Mountain) {
            if (!ctx.rng.chance(mountainEnterChanceFor(cfg, ut))) {
                bounceAtBorder();
                return {true, false};
            }
        }
        // 攻占敌方/中立领地：先征服目标格（开拓连占边邻格），再掷敌方反弹
        //（与山地骰独立：既敌又山时两骰各掷一次）。
        if (goalCell.belongi != fid.value) {
            if (!dstConquerable) {
                if (srcConquerable) {
                    // 盟友边界闸门：持续受压已报警 → 本次穿越放行（不反弹、不征服），清零统计量。
                    if (atAllyBorder && gate.cusum >= cfg.allyGate.alarmThreshold) {
                        gate.cusum = 0.0;
                    } else {
                        bounceAtBorder();
                        return {true, false};
                    }
                }
            } else {
                conquerCell(ctx, goalIdx, fid.value, unit.type, srcIdx, /*attackerPosValid=*/true,
                            posSnapshotX, posSnapshotY);
                if (srcConquerable) {
                    double reboundChance =
                        cfg.units[ut].bounceMult
                        * ctx.factions[static_cast<size_t>(fid.value)].mods.bounceChanceMult;
                    if (ctx.rng.chance(reboundChance)) {
                        bounceAtBorder();
                        return {true, false};
                    }
                }
            }
        }
    } else if (dstLand && !srcLand) {
        // 海→陆 登陆：目标为山先掷进入概率（失败→反弹留海）；通过后登陆 + 征服。
        if (dstTerrain == MapTerrain::Mountain
            && !ctx.rng.chance(mountainEnterChanceFor(cfg, ut))) {
            bounceAtBorder();
            return {true, false};
        }
        nextLastLandTime = ctx.ttime;
        if (dstConquerable)
            conquerCell(ctx, goalIdx, fid.value, unit.type, srcIdx, /*attackerPosValid=*/true,
                        posSnapshotX, posSnapshotY);
    }
    // 真正进入目标格：按目标地形统一重算速度（离开旧地形的因子不通过除法恢复）。
    speed.value = baseSpeed.value
                  * terrainSpeedFactor(cfg, ut, dstTerrain, baseSpeed.value);
    hist.lastLandTime = nextLastLandTime;
    if (atAllyBorder) gate.cusum = 0.0;
    // 建筑系统 §3：己方转向塔 —— 进入格后本 tick 剩余步长沿新方向继续（只改方向）。
    {
        const int bid = ctx.map.buildingAt(goalIdx);
        if (bid >= 0) {
            const Building& b = ctx.map.building(bid);
            if (b.ownerId == fid.value && b.type == BuildingType::turn_tower) vel.angle = b.facingRad;
        }
    }
    if (crossedRiver) {
        // 过河（真正进入目标格）：方向随机抖动一次；本 tick 剩余时间由调用方结转下一 tick。
        vel.angle += (ctx.rng.unit() * 2.0 - 1.0) * cfg.river.crossAngleJitterRad;
        return {false, true};
    }
    return {false, false};
}

// 通用移动路径（方/六/三/半正/Laves 统一）：crossEdge 边穿越 + 顶点穿越 + 边线反射反弹 + 边邻征服。
// 边界语义：废除环绕后统一为**反弹**（沿所撞边的直线角反射 + 随机小偏置）。
// 地形系统 §3.2：本 tick 预算是"时间份额"（1.0 = 整 tick），每段用当前速度换算距离；
// 过河结转也是时间份额，速度改变时按新速度执行结转时间。
static void moveArmyGeom(MoveContext& ctx, entt::entity e, comp::Position& pos,
                         comp::Velocity& vel, comp::Speed& speed, comp::BaseSpeed& baseSpeed,
                         comp::Collider& col, comp::FactionId& fid, comp::UnitType& unit,
                         comp::LandHistory& hist, comp::MoveCarry& carry, comp::AllyGate& gate) {
    const auto& map = ctx.map;
    const TilingGeom& g = map.geom();
    int cellIdx = g.worldToCell(pos.x, pos.y);
    // 起始位置若恰落顶点/越界（贴界 spawn）：向内微调一步再取（仅起始兜底，非循环）。
    if (cellIdx < 0) {
        pos.x = std::clamp(pos.x, kEps, map.worldWidth() - kEps);
        pos.y = std::clamp(pos.y, kEps, map.worldHeight() - kEps);
        cellIdx = g.worldToCell(pos.x, pos.y);
    }
    // 起始地形速度统一重算（科技等在上一 tick 内改 BaseSpeed 时立即生效）。
    const MapTerrain startTerrain =
        cellIdx >= 0 ? map.atIndex(cellIdx).terrain : MapTerrain::Land;
    speed.value = baseSpeed.value
                  * terrainSpeedFactor(ctx.config, static_cast<int>(unit.type), startTerrain,
                                       baseSpeed.value);
    // 本 tick 时间预算：过河停顿结转优先（不补满）；否则整 tick。
    double remTime = 1.0;
    if (carry.value > 0.0) {
        remTime = carry.value;
        carry.value = 0.0;
    }
    // 盟友边界闸门（开发文档 §12）：泄漏按**本 tick 步长**归一（= 速度 × 时间预算）。
    const auto& gateCfg = ctx.config.allyGate;
    gate.cusum = std::max(
        0.0, gate.cusum - (gateCfg.leakPerCell + gateCfg.tolerancePerCell)
                              * (speed.value * remTime));
    int guard = 0;
    while (remTime > 1e-9) {
        if (++guard > 1000) {
            spdlog::warn("moveArmyGeom: stuck guard (pos {:.3f},{:.3f} cell {} remTime {:.4f})",
                         pos.x, pos.y, cellIdx, remTime);
            break;
        }
        // 战斗检查：每跨一格一次（§2.4）。
        {
            MoveTimer ct(ctx.moveProfile, &ctx.moveProfile->combatNs);
            if (CombatSystem::checkAt(ctx, e, pos, col, fid)) return;
        }
        // 无速度（冻结/测试/未来停止状态）→ 不再移动或触发顶点微扰。
        if (!(speed.value > 1e-12)) break;
        const double speedThisSegment = speed.value;
        double remDist = remTime * speedThisSegment;
        const auto t_geom = ctx.moveProfile ? Clock::now() : Clock::time_point{};
        const int crossed =
            (cellIdx >= 0) ? g.crossEdge(cellIdx, pos.x, pos.y, vel.angle, remDist) : -1;
        if (ctx.moveProfile)
            ctx.moveProfile->geomNs += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t_geom).count());
        // 本段耗时（tick 份额）；速度变化只在下一次进入格成功后发生。
        const double timeLeftInSegment = remDist / speedThisSegment;
        remTime = std::min(remTime, std::max(0.0, timeLeftInSegment));
        if (crossed == -2) {
            // 走完本段：本 tick 不再跨边、没有新的"进入格"事件 → 不征服。
            pos.x = std::clamp(pos.x, 0.0, map.worldWidth());
            pos.y = std::clamp(pos.y, 0.0, map.worldHeight());
            return;
        }
        if (crossed == -1) {
            // 顶点命中/贴边：沿方向 nudge 穿越顶点，重新解析。真实换格也必须走与跨边相同的
            // 地形/海/山/敌方格检查（不能借顶点绕过）；被拒绝时退回原格并反向。
            const double nudge = std::max(1e-3, 0.02 * std::min(map.worldWidth(),
                                                               map.worldHeight())
                                                      / static_cast<double>(std::max(1, g.cols)));
            const double beforeX = pos.x, beforeY = pos.y;
            const double attackerX = pos.x, attackerY = pos.y;
            pos.x += nudge * std::cos(vel.angle);
            pos.y += nudge * std::sin(vel.angle);
            const int nextCell = g.worldToCell(pos.x, pos.y);
            if (nextCell != cellIdx) {
                if (nextCell >= 0) {
                    const auto doVertexBounce = [&] {
                        vel.angle = wrapAngle(vel.angle + kPi + 4.0 * kEps) + bounceJitter(ctx);
                    };
                    const EnterResult result = processEnteredCell(
                        ctx, nextCell, cellIdx, /*edgeK=*/-1, doVertexBounce, vel, speed,
                        baseSpeed, fid, unit, hist, gate, attackerX, attackerY);
                    if (result.bounced) {
                        // 退回顶点并沿新方向推回原格内侧，避免下一轮再次命中同一顶点。
                        pos.x = beforeX;
                        pos.y = beforeY;
                        pos.x += nudge * std::cos(vel.angle);
                        pos.y += nudge * std::sin(vel.angle);
                    } else {
                        cellIdx = nextCell;
                    }
                    continue;
                }
                // 顶点落在图外：贴地图边界顶点/角 → 反向 + jitter。
                pos.x = beforeX;
                pos.y = beforeY;
                vel.angle = wrapAngle(vel.angle + kPi + 4.0 * kEps) + bounceJitter(ctx);
                continue;
            }
            continue;  // nudge 后仍在原格
        }
        // 正常穿越：crossed = 边序号；先判邻格是否越界（地图边界），再进入。
        int nr, nc;
        g.neighborRaw(cellIdx, crossed, nr, nc);
        const bool offX = (nc < 0 || nc >= g.cols);
        const bool offY = (nr < 0 || nr >= g.rows);
        if (offX || offY) {
            bounceLine(ctx, vel, edgeLineAngle(g, cellIdx, crossed));
            continue;
        }
        const int nb = g.neighbor(cellIdx, crossed);
        if (nb < 0) {  // 防御（不应发生；界内已判）
            bounceLine(ctx, vel, edgeLineAngle(g, cellIdx, crossed));
            continue;
        }
        const auto doBounce = [&] { bounceLine(ctx, vel, edgeLineAngle(g, cellIdx, crossed)); };
        const double posSnapshotX = pos.x - std::cos(vel.angle) * 1e-6;
        const double posSnapshotY = pos.y - std::sin(vel.angle) * 1e-6;
        const EnterResult result = [&] {
            MoveTimer et(ctx.moveProfile, &ctx.moveProfile->enterNs);
            return processEnteredCell(ctx, nb, cellIdx, crossed, doBounce, vel, speed, baseSpeed,
                                      fid, unit, hist, gate, posSnapshotX, posSnapshotY);
        }();
        if (!result.bounced) {
            cellIdx = nb;
            if (result.riverPaused) {
                // 过河停顿：本 tick 剩余时间结转到下一 tick（不补满）。
                carry.value = remTime;
                nudgeIntoEnteredCell(g, pos, vel.angle);
                remTime = 0.0;
                break;
            }
        }
    }
    pos.x = std::clamp(pos.x, 0.0, map.worldWidth());
    pos.y = std::clamp(pos.y, 0.0, map.worldHeight());
}

}  // namespace

MoveContext MovementSystem::makeContext(Simulation& sim) {
    MoveContext ctx{sim.map(),      sim.factions(),       sim.rng(),
                    sim.pendingSpawns(), sim.deaths(),     sim.registry(),
                    sim.spatialHash(),   sim.goSeaProbability(),
                    static_cast<int>(sim.tickCount()), sim.config(),
                    &sim.stats(),   // P11：统计通道（conquerAtIndex/markDead 记录 credit）
                    &sim.pendingDemolitions()};  // 建筑 §3：格易主时记录待拆建筑
    ctx.moveProfile = sim.profile().enabled ? &sim.profile().move : nullptr;  // 剖析开关
    return ctx;
}

void MovementSystem::update(Simulation& sim) {
    MoveContext ctx = makeContext(sim);
    // 性能细分：hash 重建 / 排序 / 逐兵 move（2026-08 分析；非剖析态仅一次分支判断）。
    const bool prof = sim.profile().enabled;
    const auto t_h0 = prof ? Clock::now() : Clock::time_point{};
    ctx.spatialHash.build(ctx.registry, ctx.map.geom());  // P12：按密铺格分桶
    const auto t_h1 = prof ? Clock::now() : Clock::time_point{};
    if (prof) setMoveProfile(sim.profile().moveHashNs, t_h1 - t_h0);
    auto view = ctx.registry
                    .view<comp::Position, comp::Velocity, comp::Speed, comp::BaseSpeed,
                          comp::Collider, comp::FactionId, comp::UnitType, comp::LandHistory>();
    // P9 确定性：按实体 id 降序迭代（等价无回收时视图逆序），与存储序无关 →
    // 快照读档后逐 tick RNG 与直跑一致。移动有 RNG（crossEdge 顶点穿越/下海/山地/征服/反弹）。
    std::vector<entt::entity> armies(view.begin(), view.end());
    std::sort(armies.begin(), armies.end(), [](entt::entity a, entt::entity b) {
        return entt::to_integral(a) > entt::to_integral(b);
    });
    const auto t_loop = prof ? Clock::now() : Clock::time_point{};
    if (prof) setMoveProfile(sim.profile().moveSortNs, t_loop - t_h1);
    for (auto e : armies) {
        if (ctx.registry.all_of<comp::Dead>(e)) continue;  // 本 tick 已被战斗标死
        moveArmy(ctx, e);
    }
    if (prof) setMoveProfile(sim.profile().moveLoopNs, Clock::now() - t_loop);
}

void MovementSystem::moveArmy(MoveContext& ctx, entt::entity e) {
    if (ctx.registry.all_of<comp::Dead>(e)) return;
    auto& pos = ctx.registry.get<comp::Position>(e);
    auto& vel = ctx.registry.get<comp::Velocity>(e);
    auto& speed = ctx.registry.get<comp::Speed>(e);
    auto& baseSpeed = ctx.registry.get<comp::BaseSpeed>(e);
    auto& col = ctx.registry.get<comp::Collider>(e);
    auto& fid = ctx.registry.get<comp::FactionId>(e);
    auto& unit = ctx.registry.get<comp::UnitType>(e);
    auto& hist = ctx.registry.get<comp::LandHistory>(e);
    // 过河停顿结转（二期反馈）。用 get_or_emplace：单测/旧实体可能未带该组件（正常产兵/读档必带）。
    auto& carry = ctx.registry.get_or_emplace<comp::MoveCarry>(e);
    // 盟友边界闸门统计量（开发文档 §12）；同样用 get_or_emplace 兼容未带该组件的实体。
    auto& gate = ctx.registry.get_or_emplace<comp::AllyGate>(e);

    MoveTimer loopTimer(ctx.moveProfile, ctx.moveProfile ? &ctx.moveProfile->loopNs : nullptr);
    // 全密铺统一走几何路径（方/六/三/半正/Laves 同一条）。
    moveArmyGeom(ctx, e, pos, vel, speed, baseSpeed, col, fid, unit, hist, carry, gate);
}

}  // namespace lw
