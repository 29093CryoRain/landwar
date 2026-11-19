// GameDefs.h — 核心类型与常量定义（翻新计划 §3.1 core/GameDefs.h）。
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>

namespace lw {

// 兵种类型（原版 type 值，见翻新计划 §2.2）。P9：新增手枪/霰弹（射弹兵）。
enum class ArmyType : int {
    normal = 0,    // 普通
    vanguard = 1,  // 先锋
    pioneer = 2,   // 开拓
    laser = 3,     // 激光
    bomb = 4,      // 爆炸
    mine = 5,      // 地雷
    pistol = 6,    // 手枪（P9 射弹兵）
    shotgun = 7,   // 霰弹（P9 射弹兵）
    count = 8,
};

inline const char* armyTypeName(ArmyType type) {
    switch (type) {
        case ArmyType::normal: return "normal";
        case ArmyType::vanguard: return "vanguard";
        case ArmyType::pioneer: return "pioneer";
        case ArmyType::laser: return "laser";
        case ArmyType::bomb: return "bomb";
        case ArmyType::mine: return "mine";
        case ArmyType::pistol: return "pistol";
        case ArmyType::shotgun: return "shotgun";
        case ArmyType::count: break;
    }
    return "?";
}

inline bool armyTypeFromName(const std::string& name, ArmyType& out) {
    for (int i = 0; i < static_cast<int>(ArmyType::count); ++i) {
        const ArmyType candidate = static_cast<ArmyType>(i);
        if (name == armyTypeName(candidate)) {
            out = candidate;
            return true;
        }
    }
    return false;
}

// 死亡特效（P9 行为抽象：DeathSystem 按此生成，替代硬编码 switch(type)）。
enum class DeathEffect : int {
    none = 0,  // 无特效
    laser = 1, // 激光（死亡光束）
    bomb = 2,  // 爆炸
    mine = 3,  // 地雷
};

// 建筑类型（建筑系统规格 §2）。第一批四种。
// **不得扩展 ArmyType**：后者是 Config::units、Faction::armyCost、FactionMods、Statistics、
// SpriteSheet 与快照校验的数组维度；建筑是独立的一维（Faction::buildingCost 与之平行）。
enum class BuildingType : int {
    turret = 0,     // 炮塔：需方向，周期向该方向发射子弹（武器 profile）
    harbor = 1,     // 港口：己方兵从此格入海必成功
    turn_tower = 2, // 转向塔：需方向，己方兵进入后本 tick 剩余步长沿新方向
    ammo_depot = 3, // 弹药库：地块被攻占时释放爆炸 + 激光 + 地雷
    count = 4,
};

inline constexpr int kBuildingTypeCount = static_cast<int>(BuildingType::count);

// 建筑类型 ↔ 配置字符串的唯一映射表（枚举值即下标；Config 解析/序列化、CSV 连接键
// `buildings.csv` 的 type 列、文本表 `building.<type>.*` 的名字来源都读这一份）。
// **新增 BuildingType 只改这张表**（顺序必须与枚举一致，static_assert 会拦住写错位置）。
struct BuildingTypeNameEntry {
    BuildingType type;
    const char* name;
};
inline constexpr std::array<BuildingTypeNameEntry, 4> kBuildingTypeTable = {{
    {BuildingType::turret, "turret"},
    {BuildingType::harbor, "harbor"},
    {BuildingType::turn_tower, "turn_tower"},
    {BuildingType::ammo_depot, "ammo_depot"},
}};

constexpr bool buildingTypeTableOrdered() {
    for (std::size_t i = 0; i < kBuildingTypeTable.size(); ++i)
        if (static_cast<std::size_t>(kBuildingTypeTable[i].type) != i) return false;
    return true;
}
static_assert(buildingTypeTableOrdered(), "kBuildingTypeTable 必须按 BuildingType 枚举值顺序排列");

inline std::string buildingTypeName(BuildingType t) {
    const std::size_t i = static_cast<std::size_t>(t);
    return i < kBuildingTypeTable.size() ? kBuildingTypeTable[i].name : "turret";
}

inline bool buildingTypeFromName(const std::string& s, BuildingType& out) {
    for (const auto& entry : kBuildingTypeTable) {
        if (s == entry.name) {
            out = entry.type;
            return true;
        }
    }
    return false;
}

// 建筑 AI 放置策略 id（建筑系统规格 §5.2/§8.3）。`building.placement` 的字符串 →
// 纯函数映射在 sim/ai/BuildingPlacement.cpp；**未知 id 在 config 校验期报错**，不静默回退。
enum class PlacementStrategy : int {
    none = 0,       // 无策略（该建筑不参与 AI，或配置漏填）
    turret = 1,     // 炮塔：随机采样方向，取"模拟子弹经过敌格最多"的方向
    harbor = 2,     // 港口：随机取一个可行临海格
    turn_tower = 3, // 转向塔：随机采样方向，取"步行经过敌格最多"的方向
    ammo_depot = 4, // 弹药库：随机取一个毗邻敌方领土的可行格
};

struct PlacementStrategyNameEntry {
    PlacementStrategy strategy;
    const char* name;
};
inline constexpr std::array<PlacementStrategyNameEntry, 5> kPlacementStrategyTable = {{
    {PlacementStrategy::none, ""},
    {PlacementStrategy::turret, "turret"},
    {PlacementStrategy::harbor, "harbor"},
    {PlacementStrategy::turn_tower, "turn_tower"},
    {PlacementStrategy::ammo_depot, "ammo_depot"},
}};

inline const char* placementStrategyName(PlacementStrategy s) {
    const std::size_t i = static_cast<std::size_t>(s);
    return i < kPlacementStrategyTable.size() ? kPlacementStrategyTable[i].name : "";
}

// 名字 → 策略。未知返回 false（调用方记错误，不静默回退）。
inline bool placementStrategyFromName(const std::string& s, PlacementStrategy& out) {
    for (const auto& entry : kPlacementStrategyTable) {
        if (!entry.name[0]) continue;  // none 无名字（空串不参与匹配）
        if (s == entry.name) {
            out = entry.strategy;
            return true;
        }
    }
    return false;
}

// 死亡特效名 ↔ 枚举（建筑 onDestroy 列表与 units 的 deathEffect 共用唯一映射）。
inline const char* deathEffectName(DeathEffect de) {
    switch (de) {
        case DeathEffect::laser: return "laser";
        case DeathEffect::bomb: return "bomb";
        case DeathEffect::mine: return "mine";
        case DeathEffect::none: return "none";
    }
    return "none";
}

inline DeathEffect deathEffectFromName(const std::string& s) {
    if (s == "laser") return DeathEffect::laser;
    if (s == "bomb") return DeathEffect::bomb;
    if (s == "mine") return DeathEffect::mine;
    return DeathEffect::none;
}

// 周期动作（P9 行为抽象：UnitActionSystem 按此周期性触发）。
enum class PeriodicAction : int {
    none = 0,        // 无周期动作
    firePistol = 1,  // 手枪：向正前方发 1 颗恒定速度子弹
    fireShotgun = 2, // 霰弹：向随机方向发 3 颗随机速度子弹
    fireTurret = 3,  // 炮塔（建筑）：向建筑朝向发 1 颗武器 profile 子弹
};

// CombatEffect 类型（原版 Effect.type 值，见翻新计划 §2.6）。
enum class CombatEffectType : int {
    bomb = 0,  // 爆炸
    mine = 1,  // 地雷（布设状态）
    laser = 2, // 激光
};

// 增益类型（P7 纯数值类；P8 科技=追加 source="tech:<id>" 的 buff）。
// 原定义于 sim/Buff.h，迁入本公共头：Config（tech 表）需引用 BuffType，且 Config↔Buff 互相包含，
// 放公共头打破循环。param 语义见各注释；magnitude 语义随类型（增量/乘数/条数）。
// 聚合规则（思路「科技细节」：数值增加默认加算、数值减小默认乘算）：见 sim/Buff.cpp computeMods。
enum class BuffType : int {
    UnitCostMult,        // param=-1 全兵 | 兵种下标；造价乘数（<1 便宜；乘算）
    UnitSpeedAdd,         // param=-1 全兵 | 兵种下标；速度增幅（累计倍率）
    SeaChanceMult,       // 下海概率乘数（<1 少下海；乘算）
    BounceChanceMult,    // 碰敌反弹概率乘数（<1 少反弹；乘算）
    EconomyGainAdd,      // 经济产出增幅（累计倍率）
    ExplosionRadiusAdd,  // 所有爆炸效果半径增幅（累计倍率）
    BombExplosionRadiusAdd, // 爆炸兵死亡产生的爆炸半径增幅（累计倍率）
    MineExplosionRadiusAdd, // 地雷产生的爆炸半径增幅（累计倍率）
    LaserDurationAdd,    // 激光寿命增幅（累计倍率）
    LaserLengthAdd,      // 激光长度增幅（累计倍率）
    LaserWidthAdd,       // 激光击杀宽度增幅（累计倍率）
    LaserExtraBeams,     // 额外激光条数（加算）
    MineTimeoutAdd,      // 地雷超时增幅（累计倍率）
    FreeArmyChanceMult,  // 攻占城市免费兵概率乘数（乘算）
    FreeArmyChance,      // 攻占城市触发免费兵的基础概率（加算）
    // P8 科技新增：
    UnitActionRateAdd,   // param=兵种；周期动作（射速）增幅（累计倍率）
    ProjectileCountExtra,// param=兵种；每次齐射额外子弹数（条数，加和）
    TechGainAdd,         // 科技点产出增幅（累计倍率）
    // 特性（布尔）：该兵种不能征服敌方势力陆格（密集防御；己方/中立不受限；magnitude 忽略）。
    UnitNoEnemyConquer,
};

// BuffType ↔ 配置字符串的唯一映射表（枚举值即下标）：Config 解析/序列化、统一文本表
// `buff.<TypeName>.template` 的 key、以及文本校验的"buff 名字来源"都读这一份。
// **新增 BuffType 只改这张表**（顺序必须与枚举一致，下面的 static_assert 会拦住写错位置）。
struct BuffTypeNameEntry {
    BuffType type;
    const char* name;
};
inline constexpr std::array<BuffTypeNameEntry, 19> kBuffTypeTable = {{
    {BuffType::UnitCostMult, "UnitCostMult"},
    {BuffType::UnitSpeedAdd, "UnitSpeedAdd"},
    {BuffType::SeaChanceMult, "SeaChanceMult"},
    {BuffType::BounceChanceMult, "BounceChanceMult"},
    {BuffType::EconomyGainAdd, "EconomyGainAdd"},
    {BuffType::ExplosionRadiusAdd, "ExplosionRadiusAdd"},
    {BuffType::BombExplosionRadiusAdd, "BombExplosionRadiusAdd"},
    {BuffType::MineExplosionRadiusAdd, "MineExplosionRadiusAdd"},
    {BuffType::LaserDurationAdd, "LaserDurationAdd"},
    {BuffType::LaserLengthAdd, "LaserLengthAdd"},
    {BuffType::LaserWidthAdd, "LaserWidthAdd"},
    {BuffType::LaserExtraBeams, "LaserExtraBeams"},
    {BuffType::MineTimeoutAdd, "MineTimeoutAdd"},
    {BuffType::FreeArmyChanceMult, "FreeArmyChanceMult"},
    {BuffType::FreeArmyChance, "FreeArmyChance"},
    {BuffType::UnitActionRateAdd, "UnitActionRateAdd"},
    {BuffType::ProjectileCountExtra, "ProjectileCountExtra"},
    {BuffType::TechGainAdd, "TechGainAdd"},
    {BuffType::UnitNoEnemyConquer, "UnitNoEnemyConquer"},
}};

constexpr bool buffTypeTableOrdered() {
    for (std::size_t i = 0; i < kBuffTypeTable.size(); ++i)
        if (static_cast<std::size_t>(kBuffTypeTable[i].type) != i) return false;
    return true;
}
static_assert(buffTypeTableOrdered(), "kBuffTypeTable 必须按 BuffType 枚举值顺序排列");

// 名字映射入口。未知字符串由 buffTypeFromName 返回 false（调用方警告并跳过，不静默回退）。
inline std::string buffTypeName(BuffType t) {
    const std::size_t i = static_cast<std::size_t>(t);
    // 越界（枚举损坏）回退表内第二项，与旧 switch 的 default 行为一致。
    return i < kBuffTypeTable.size() ? kBuffTypeTable[i].name : kBuffTypeTable[1].name;
}

inline bool buffTypeFromName(const std::string& s, BuffType& out) {
    for (const auto& entry : kBuffTypeTable) {
        if (s == entry.name) {
            out = entry.type;
            return true;
        }
    }
    return false;
}

// credit 来源类别（建筑系统 §9）：统计"建筑击杀"要能区分"兵击杀"。
// 与 sourceIndex 组成完整来源：kCreditFromUnit + 兵种下标 / kCreditFromBuilding + 建筑类型下标。
inline constexpr int kCreditFromUnit = 0;
inline constexpr int kCreditFromBuilding = 1;

using FactionId = int;

// 1 号固定保留给战役玩家势力；自由模式可选势力从 2 号开始。
inline constexpr FactionId kCampaignPlayerFaction = 1;

// 默认势力数（含中立势力 0）与默认可玩势力数。
// 运行时实际数量由 Config::factions.size() - 1 决定；这两个常量只保留
// 旧 API/测试的默认容量语义，不应作为游戏逻辑的循环上界。
inline constexpr int kFactionTotal = 10;     // 内置默认定义：0..9
inline constexpr int kPlayerFactionCount = 8; // 旧默认值：1..8
inline constexpr int kMaxFactionCount = 64;  // JSON 势力 id 的防御上限（含中立）
inline constexpr FactionId kNeutralFaction = 0;

// 兵种数量（数组维度用，= ArmyType::count）。
inline constexpr int kArmyTypeCount = static_cast<int>(ArmyType::count);

// 数学常量（原版 Define.h 的 PI / eps）。
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kEps = 0.000001;

// 密铺类型（P12 异种地图；类型定义放公共头，几何在 world/tiling/Tiling.h）。
// 2026-08-16 起扩展：7 种半正（阿基米德）密铺 + 7 种 Laves 密铺（对偶）。
// 不做 3.3.3.4.4 及其 Laves 对偶五边形，不为其预留编号。
enum class TilingType : int {
    Square = 0,
    Hex = 1,  // 正六边形（尖顶：顶点在正上下方）
    Tri = 2,  // 正三角形（正向/反向两种朝向）
    // ---- 半正（阿基米德）密铺 ----
    Arch33336 = 3,  // 3.3.3.3.6（三角形:六边形 = 8:1）
    Arch33434 = 4,  // 3.3.4.3.4（三角形:正方形 = 2:1）
    Arch3464 = 5,   // 3.4.6.4（三角形:正方形:六边形 = 2:3:1）
    Arch3636 = 6,   // 3.6.3.6（三角形:六边形 = 2:1）
    Arch31212 = 7,  // 3.12.12（三角形:十二边形 = 2:1）
    Arch4612 = 8,   // 4.6.12（正方形:六边形:十二边形 = 3:2:1）
    Arch488 = 9,    // 4.8.8（正方形:八边形 = 1:1）
    // ---- Laves 密铺（半正密铺的对偶，单种凸多边形面）----
    Laves3636 = 10,  // 对偶 3.6.3.6：菱形
    Laves31212 = 11, // 对偶 3.12.12：等腰三角形
    Laves4612 = 12,  // 对偶 4.6.12：不等边三角形
    Laves488 = 13,   // 对偶 4.8.8：等腰直角三角形
    Laves33434 = 14, // 对偶 3.3.4.3.4：五边形
    Laves33336 = 15, // 对偶 3.3.3.3.6：五边形
    Laves3464 = 16,  // 对偶 3.4.6.4：筝形（四边形）
};

inline constexpr int kTilingTypeCount = 17;

inline const char* tilingName(TilingType t) {
    switch (t) {
        case TilingType::Square: return "square";
        case TilingType::Hex: return "hex";
        case TilingType::Tri: return "tri";
        case TilingType::Arch33336: return "arch_33336";
        case TilingType::Arch33434: return "arch_33434";
        case TilingType::Arch3464: return "arch_3464";
        case TilingType::Arch3636: return "arch_3636";
        case TilingType::Arch31212: return "arch_31212";
        case TilingType::Arch4612: return "arch_4612";
        case TilingType::Arch488: return "arch_488";
        case TilingType::Laves3636: return "laves_3636";
        case TilingType::Laves31212: return "laves_31212";
        case TilingType::Laves4612: return "laves_4612";
        case TilingType::Laves488: return "laves_488";
        case TilingType::Laves33434: return "laves_33434";
        case TilingType::Laves33336: return "laves_33336";
        case TilingType::Laves3464: return "laves_3464";
    }
    return "square";
}

inline TilingType tilingFromName(const std::string& name) {
    if (name == "hex") return TilingType::Hex;
    if (name == "tri") return TilingType::Tri;
    if (name == "arch_33336") return TilingType::Arch33336;
    if (name == "arch_33434") return TilingType::Arch33434;
    if (name == "arch_3464") return TilingType::Arch3464;
    if (name == "arch_3636") return TilingType::Arch3636;
    if (name == "arch_31212") return TilingType::Arch31212;
    if (name == "arch_4612") return TilingType::Arch4612;
    if (name == "arch_488") return TilingType::Arch488;
    if (name == "laves_3636") return TilingType::Laves3636;
    if (name == "laves_31212") return TilingType::Laves31212;
    if (name == "laves_4612") return TilingType::Laves4612;
    if (name == "laves_488") return TilingType::Laves488;
    if (name == "laves_33434") return TilingType::Laves33434;
    if (name == "laves_33336") return TilingType::Laves33336;
    if (name == "laves_3464") return TilingType::Laves3464;
    return TilingType::Square;
}

// 事件时间格式（P4 修正：消息显示事件发生时间，用户可读的秒，不显示 debug 风格变量名）：
// tick → "(Xs)"（60tick/s → 20000 tick ≈ 333s）。Simulation/事件系统共用一份。
inline std::string formatEventTime(std::uint64_t tick, double tickRate) {
    const int secs = static_cast<int>(static_cast<double>(tick) / (tickRate > 0 ? tickRate : 60.0));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "(%ds)", secs);
    return std::string(buf);
}

}  // namespace lw
