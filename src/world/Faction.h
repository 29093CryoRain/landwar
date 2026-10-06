// Faction.h — 势力运行时状态 + 征服/城市列表操作（翻新计划 §2.7 / §2.8，world/）。
// 定义（颜色/成本修正等）来自 Config::Faction；运行时状态在 initFromDef 中构建。
// P13（思路 9.1）：Faction::City 单格 {x,y,lastProduceArmyN} 改为 Map 注册表 City 实体
// （多格基建地块）；Faction 只持 cityIds 列表（注册表是唯一权威数据，避免结构分叉）。
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/Config.h"
#include "core/GameDefs.h"
#include "core/Random.h"
#include "sim/Buff.h"

namespace lw {

class Map;     // 前向声明
class Faction; // 前向声明（ConquerContext 先于 Faction 定义引用它）

// 建筑事项（建筑系统规格 §4.1）：每势力一条队列，逐项结算。
// Build = 建（扣费 + 落地）；EraseDemolish = 擦除已建成建筑（不返还经济、不触发 onDestroy）。
// 「擦除队列中的建造项」不走队列（直接删项，见 Simulation::enqueueBuildOrder 的注释）。
struct BuildOrder {
    enum class Kind { Build, EraseDemolish };
    Kind kind = Kind::Build;
    BuildingType type = BuildingType::turret;
    int cellIndex = -1;
    double facingRad = 0.0;  // 需方向的建筑（炮塔/转向塔）的朝向；其余恒 0
};

// 待拆建筑记录（建筑系统规格 §3）：格易主时**只记录**，由 SimStage::BuildingReconcile 消费。
// 绝不在 MovementSystem/CombatEffectSystem 遍历实体时就地销毁建筑。
// 拆除原因区分：Conquered（敌方占领 → 触发 onDestroy 效果）/ Erased（己方擦除 → 不触发）。
enum class DemolishReason { Conquered, Erased };

struct PendingDemolition {
    int buildingId = -1;         // Map 建筑注册表下标
    DemolishReason reason = DemolishReason::Conquered;
    int conquerorFactionId = 0;  // 攻占者势力（Erased 时为建筑所属势力）
    int conquerorUnitType = -1;  // 攻占者兵种（>=0 才有；特效路径 = 创建者兵种）
    int sourceCategory = 0;      // credit 来源类别（kCreditFromUnit / kCreditFromBuilding）
    double conquerorX = 0.0;     // 攻占者位置（弹药库 onDestroy 效果的位置/方向）
    double conquerorY = 0.0;
};

// 待产兵请求：配置了免费产兵概率的势力攻占城市后产生（原版立即 add_army；新版暂记待办，
// Phase 3 由 SpawnSystem 统一落地，见翻新计划 §2.8）。
struct PendingSpawn {
    int type = 0;
    int factionId = 0;
    double x = 0.0;
    double y = 0.0;
};

// 首都迁都状态（P15，思路 9.2）。状态迁移由 CapitalSystem 每 tick 推进（见开发计划 P15）。
struct CapitalState {
    int capitalCityId = -1;          // 正式首都城市 id（-1 = 无正式首都）
    int designatedCityId = -1;       // 候补新都城市 id（-1 = 未指定）
    std::uint64_t lostTick = 0;      // 首都沦陷 tick（0 = 无沦陷窗口）
    bool immediateRelocate = false;  // 无指定且窗口过期 → 之后指定任意城即立即迁都
};

// P8 科技状态（思路"科技细节"）。levels 与 config.techs 对齐（下标即科技序，0=未拥有）。
// points/threshold 由 TechSystem 推进；researchPending/candidates 仅玩家势力用（AI 恒 false/空）。
// 科技 buffs 不入快照，读档由 techBuffs(cfg, levels) 重建；unitPreference 的科技偏好加成已入
// 快照（读档自然恢复，重建路径不重复加）。阈值到点"清空+科研机会"（researchPending / AI 立即选）。
struct TechState {
    double points = 0.0;
    double threshold = 0.0;      // initFromDef 置 cfg.tech.thresholdBase；每次科研 +thresholdStep
    std::vector<int> levels;      // 与 config.techs 对齐；0=未拥有
    bool researchPending = false; // 玩家待选（有科研机会未选，游戏暂停弹三选一）
    std::vector<int> candidates;  // 玩家候选 tech 下标（-1=空位；AI 恒空）
};

// 征服上下文：Simulation 注入 conquer 所需的一切（保持 Faction::conquerIndex 可独立测试）。
struct ConquerContext {
    Map& map;
    std::vector<Faction>& factions;  // 下标即 id（0..8）
    Rng& rng;
    std::vector<PendingSpawn>& pendingSpawns;
    // 势力8 免费产兵开关：init 阶段征服首都时置 false（用户定夺 2026-08，去掉"开局免费兵"怪癖，
    // 保留"攻占城市 60% 免费产兵"特色）。其余征服路径默认 true（行为同原版）。
    bool freeArmyEnabled = true;
    std::uint64_t tick = 0;  // P13：当前逻辑帧（整城易主 lastCapturedTick 用）
    // 兵原先所在格（调用方声明；-1 = 无）。conquerIndex 占领目标格后同样尝试占领它——
    // 取代旧的"本 tick 走完剩余步长的终点格补占"（2026-09 用户定夺）。
    int originIndex = -1;
    // 发起征服的兵种（>=0）：施加兵种机制限制（密集防御「禁征服敌方陆」）；
    // -1 = 无兵种来源（首都初始化等）→ 只保留海 / 盟友两条限制。
    int attackerUnitType = -1;
    // 建筑系统 §3：格易主时把"待拆建筑"追加到这里（不就地销毁）。
    std::vector<PendingDemolition>* pendingDemolitions = nullptr;
    // credit 来源类别：kCreditFromUnit（默认，移动/子弹）/ kCreditFromBuilding（建筑效果）。
    int sourceCategory = 0;
    // 攻占者位置（弹药库 onDestroy 的效果位置）：NaN 表示未提供 → 用目标格中心兜底。
    double attackerX = 0.0;
    double attackerY = 0.0;
    bool attackerPosValid = false;
};

class Faction {
public:
    // 从定义初始化运行时状态：成本 = 定义 baseCost（P11 改版后各势力同价）。
    void initFromDef(const Config::Faction& def, const Config& cfg);
    // 读档重建运行时 buffs + mods（P7：buffs 不入快照，恒可自定义重建；P8：initial + tech）。
    void rebuildBuffsFromDef(const Config::Faction& def, const Config& cfg);
    // 从当前 buffs 重算 mods 缓存（init/读档/科技取得后调用）。纯函数、无 RNG。
    void recomputeMods();

    // 城市列表操作（原版 insert_city / remove_city，见翻新计划 §2.8；P13 改为 cityId 列表）。
    void insertCity(int cityId, double level);
    void removeCity(int cityId, double level);
    // removeCity 无法仅凭 cityIds 得到剩余城市等级，易主路径在移除最高城后调用重扫。
    void recomputeMaxCityLevel(const Map& map);

    // 按格下标征服（全密铺统一路径）。势力8 攻占城市时按概率记待产兵请求。
    // 若 ctx.originIndex >= 0（兵进入前的格），占完目标格后一并尝试占它。
    void conquerIndex(ConquerContext& ctx, int index);

    // ---- 运行时状态 ----
    int id = 0;
    std::string name;
    bool selected = false; // 是否由本局选项选入（与 alive 分离，选入后即使灭亡仍属于本局）
    bool alive = false;
    int aiId = 0;  // 产兵 AI id（0=默认 AI，1=玩家；来自 Options，P1）
    // 盟友：-1 = 无联盟；否则联盟序号（同号即互为盟友，天然是等价关系）。
    // 唯一写入点 = Simulation::initFactions（来自 Options.alliances）；中立势力恒为 -1。
    int allianceId = -1;
    std::array<int, 3> color = {127, 127, 127};
    int cityCount = 0;       // fcitys（始终 == cities.size()）
    int landCount = 0;       // flands
    int numArmyProduced = 0; // num_army_have_produced
    // 经济 = **留存值（库存）**（Phase 9 用户定夺）：每 tick 累加收益，产兵扣该兵成本（≥0）。
    double economy = 0.0;
    double economyRate = 0.0;  // 最近一次经济系统计算的每 tick 产出
    double techRate = 0.0;     // 最近一次科技系统计算的每 tick 产出
    double maxCityLevel = 0.0; // 所持城市中的最高等级
    double freeArmyChance = 0.0;  // 兼容汇总值；实际概率由 mods 按兵种保存
    double bombRadiusBonus = 0.0; // 爆炸半径相对增幅（来自定义，不绑定势力 ID）
    double mineTriggerBombRadiusBonus = 0.0; // 地雷引爆爆炸半径相对增幅
    // 产兵方向：spawnAngle 是下一次产兵使用的角度；首次产兵前由 spawnAngleSet 区分未初始化。
    double spawnAngle = 0.0;
    bool spawnAngleSet = false;

    // 增益（P7）：初始 buff 来自定义（source="faction"）；mods 为聚合缓存（系统读取面）。
    std::vector<Buff> buffs;
    FactionMods mods;

    // P15：首都迁都状态机（初始首都由 initFactions 在征服初始城后设置）。
    CapitalState capitalState;

    // 兵种单价（= 定义 baseCost，P11 改版：势力 costDiv 价格折扣已移除 → 各势力同价）与
    // 累计花费（公平调度堆的排序键）。
    std::array<double, kArmyTypeCount> armyCost{};
    std::array<double, kArmyTypeCount> producedCost{};
    // P11 改版：兵种偏好系数（来自 Config::Faction.unitPreference；默认 AI 排序键
    // (已花费+单价)/偏好，>1 → 该兵种上花费更多；未来与科技挂钩）。
    std::array<double, kArmyTypeCount> unitPreference{};

    // 建筑系统 §8.1：建筑单价的平行字段（既有字段名无 army 前缀，故这里加前缀以区分兵/建筑）。
    std::array<double, kBuildingTypeCount> buildingCost{};
    std::array<double, kBuildingTypeCount> buildingProducedCost{};  // 累计花费（公平调度堆排序键）
    std::array<double, kBuildingTypeCount> buildingPreference{};    // 偏好系数（>1 → 花更多）

    // 建筑事项队列（规格 §4.1；上限 config.buildings.queueLimit）与建筑数（灭亡判定 §9）。
    // 进快照（Snapshot v16）。势力灭亡 → 清空队列。
    std::vector<BuildOrder> buildQueue;
    int buildingCount = 0;  // 恒 == Map::buildingCountOf(id)（双簿记，add/remove 处 assert）

    // P13：所持城市 id 列表（Map 注册表下标；注册表是唯一权威数据）。cityCount == 本列表大小。
    std::vector<int> cityIds;

    // P8：科技状态（见上 TechState）。
    TechState tech;

    // P8：科技等级 = 所有已拥有科技等级之和（排行榜"科技等级"列；每次科研 +1）。纯函数。
    int techLevel() const;
};

}  // namespace lw
