// Config.h — 全部魔法数字外置（翻新计划 §3.5 data/config.jsonc）。
// 默认值内置于本结构，JSON 仅作覆盖；缺键保持默认，保证无配置文件也能运行。
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/GameDefs.h"
#include "core/Paths.h"

namespace lw {

struct TextVars;  // core/TextRender.h：techEffects 的文本上下文（实现与调用方才需完整定义）

// 配置层的通用增益定义。科技 levels 与势力 buffs 共用同一格式；source 在运行时补充。
struct BuffDef {
    BuffType type = BuffType::UnitSpeedAdd;
    int param = -1;          // 兵种下标（-1 = 全兵种）
    double magnitude = 0.0;
};

// 三分量加权平均（双色势力派生色共用，2026-08 视觉工程改进 ⑫）：
// 逐通道 round(a·wa + b·wb + c·wc)，结果夹到 [0,255]。
inline std::array<int, 3> weightedMix3(const std::array<int, 3>& a, const std::array<int, 3>& b,
                                       const std::array<int, 3>& c, double wa, double wb,
                                       double wc) {
    std::array<int, 3> out{};
    for (int i = 0; i < 3; ++i) {
        const double v = static_cast<double>(a[static_cast<size_t>(i)]) * wa
                         + static_cast<double>(b[static_cast<size_t>(i)]) * wb
                         + static_cast<double>(c[static_cast<size_t>(i)]) * wc;
        out[static_cast<size_t>(i)] = v < 0.0 ? 0 : (v > 255.0 ? 255 : static_cast<int>(v + 0.5));
    }
    return out;
}

struct Config {
    // 统一文本表条目（data/texts.csv，2026-10）：key 为唯一引用键；category/tag 是门类与
    // 门类内角色，必须与 key 的三段点分自洽（category.<名字>.<tag>），由 validate 强校验。
    // 校验是双向的（文本系统扩展 §4）：category/tag 必须在注册表内，名字必须来自该 category 的
    // 唯一名字来源（tech id / BuffType / ArmyType），孤儿文案直接失败。
    struct TextEntry {
        std::string key;
        std::string category;
        std::string tag;
        // 可选第 4 段（key 的第 4 段与 CSV 的 scope 列互为照抄）：科技 = 级别号（"1".."N"），
        // 空 = 对全等级通用。查找顺序：级专用 → 通用（见 techDesc/techDetail/techEffects）。
        std::string scope;
        // 数值格式原语（仅 buff 行有意义，可空）：`{value}` 在模板里没有行内 spec 时用它，
        // 仍为空则按 BuffKind 兜底。原语集合见 core/TextFormat.h 与 .docs/文本系统扩展.md §3。
        std::string format;
        std::string text;
    };
    // 游戏内描述性文案的唯一来源（科技 desc/detail、buff 数值句式、兵种显示名）。
    // 空表 = 未提供文本表（仅限程序化构造/内联 JSON）；不参与模拟，仅展示。
    std::vector<TextEntry> texts;

    struct Map {
        std::string file;  // optional explicit native map path; empty means random generation
        int width = 105;
        int height = 95;
        int blockSize = 15; // 正方形单格边长（逻辑屏幕像素）；其他密铺按平均面积归一化
        int panelWidth = 600;
        int capitalMinDistance = 28;
        // 随机图生成：城市锚点格的地形权重（地形系统 §5.3）。只影响落点，不改变目标座数；
        // 海不可成城。默认沿用旧数据里的山地 0.3，普通陆地/沼泽 1.0。
        struct CityTerrainWeight {
            double land = 1.0;
            double mountain = 0.3;
            double swamp = 1.0;
        } cityTerrainWeight;
        // 地形共用噪声；featureCount 越小，山地/海陆斑块越大。
        struct NoiseGen {
            double featureCount = 6.0;
            int octaves = 2;
            double lacunarity = 2.0;
            double gain = 0.5;
        } noiseGen;
        struct MountainGen {
            double ridgeWeight = 0.45;  // H = 归一化海拔 + ridgeWeight × 归一化山脊
            int ridgeSmoothPasses = 1;  // 山脊场的边邻平均次数；0 = 不平滑
        } mountainGen;
        // 随机图沼泽生成评分参数（地形系统 §5.2/§6）。densityScale = 固定校准倍率 K；
        // 本轮未完成实验校准，默认值只保证系统可运行，校准后按第 6 节回填。
        struct SwampGen {
            double riverWeight = 1.0;   // 距河加分权重
            double seaWeight = 1.0;     // 距海加分权重
            double lowWeight = 1.0;     // 低海拔加分权重
            double flatWeight = 1.0;    // 平坦加分权重
            double riverRangeU = 12.0;  // 距河衰减尺度（世界单位 U）
            double seaRangeU = 12.0;    // 距海岸衰减尺度（世界单位 U）
            double slopeScale = 0.8;    // 坡度衰减尺度（世界梯度模长）
            double bias = 0.15;         // 基础扣分，使最不适宜环境得负分
            double neighborBonus = 64.0;  // 邻格加分 q（按 q·x/d 生效，d=边邻度数；高 q 增强聚合）
            double densityScale = 0.5;    // 固定校准倍率 K（全密铺共用；2026-10-23 快速采样暂定，待 §6 全量校准）
        } swampGen;
        // 随机图强制边缘海：边缘海拔衰减范围/强度倍率，1.0 为生成器当前值。
        double forceCoastRangeMultiplier = 1.0;
        double forceCoastStrengthMultiplier = 1.0;
        // P12：密铺类型（square/hex/tri）。默认 square → 基线不变；非方形地图由随机图
        // 生成器产出（预装 .landmap 恒为方形）。进快照（config 序列化 → 基线变更，已接受）。
        std::string tiling = "square";
        TilingType tilingType() const { return tilingFromName(tiling); }
    } map;

    struct Army {
        double baseSpeed = 0.3;
        double baseSize = 1.1; // 基础碰撞半径（世界单位 U）
        // 反弹角偏置的弧度半区间；每次反弹取一次 unit()，范围为 [-range, range)。
        double bounceJitterRangeRad = 0.03;
        // 首次产兵方向随机，之后每次按此弧度逆时针递增。
        double spawnAngleStep = 1.0;
    } army;

    struct Sea {
        double initialGoSeaProbability = 1.0;
        // P14：timeToUnify 已移除——原仅被旧经济魔法公式引用；goSeaIncrease 为独立常量，不再由它推导。
        double goSeaIncrease = 1.7 / 20000.0;   // 下海概率每 tick 增量 = 1.7/20000
        double goSeaChanceConst = 110.0;        // 下海概率 = (ttime-last+110)*p/17700
        double goSeaChanceDenominator = 17700.0;
        // 2026-08：cyanSeaMult 已删除（旧死键）；下海概率倍率统一由各势力的
        // Faction::seaMult 定义承担。
        // 海陆速度统一（Phase 9）：下海 speed ×seaSpeedMult，登陆 /seaSpeedMult（互逆）。
        double seaSpeedMult = 0.5;
    } sea;

    // 地形规则（地形系统 §3/§4/§9）：统一地形因子的参数来源。地形枚举见 MapTerrain。
    struct Terrain {
        struct Mountain {
            double enterChance = 0.5;  // 目标为山时成功进入概率（失败反弹）
            double speedMult = 0.5;    // 山地地形速度因子（由统一重算入口读取）
            // 子弹在山地每 tick 的寿命消耗倍率：普通地形 1，山默认 2（旧"正常消耗 1 +
            // 额外惩罚 1"合并）。取代已删除的 projectile.mountainLifespanPenalty。
            double projectileLifespanCostMult = 2.0;
        } mountain;
        struct Swamp {
            // 地形速度因子：v = 兵的无地形速度，v0 = army.baseSpeed；v >= v0*thresholdMult
            // → speedMultFast，否则 speedMultSlow。相邻沼泽不累乘（每次进入按目标格重算）。
            double speedMultFast = 2.0 / 3.0;
            double speedMultSlow = 1.0 / 3.0;
            double speedThresholdMult = 1.0;
        } swamp;
    } terrain;

    // 河流系统（§6.4 玩法层）：河是**边**属性（world/Map.h 的 EdgeFeature），不是格属性；
    // 河边两侧必须都是陆地（加载/编辑器校验保证），因此只有"陆→陆"跨边才可能触发河骰。
    struct River {
        double crossChance = 0.5;  // 过河概率基线（clamp [0,1]；占位待实验）
        // 过河方向抖动半区间（rad）：河骰通过、且最终进入目标格时，方向 += (unit()*2-1)*本值。
        // 与 army.bounceJitterRangeRad 同型（那是反弹抖动），必须 >= 0、有限。
        double crossAngleJitterRad = 0.35;
        // 随机成河参数（§9.8）。全部进 config.jsonc，供"我调整并观察效果"。
        // σ 评分 = gradientWeight ×（顺坡方向点积）+ mouthWeight ×（候选点临海 ? 1 : 0）。
        // softmax 的**温度固定为 1**（权重本身就是 logit 尺度）：数学上温度与所有权重只以
        // "整体缩放"的方式出现（softmax 对整体缩放不变），故再多一个温度键是冗余的；
        // **直行项已删除**：它在 3 价顶点格型（六边形/12 边形）上两个非回头候选与上一步
        // 方向的点积严格相等 → 加同一常数 → softmax 里必然抵消（实测输出逐边相同），而方格上
        // 恰有一个"正前方"候选 → 变成二值偏好、做出长直线河 —— 无法作为通用的"抑制蛇行"旋钮。
        // 二期反馈：河流专用梯度再经两道处理（都**只作用于河流**，山脉不受影响）：
        //   ① 更大采样面积：中心差分步长 = (1/64) × gradientSmoothScale（噪声坐标）；
        //   ② 幅度裁剪：g_smooth = clip(|g|, gmin, gmax)·g/|g|。
        struct Gen {
            double gradientWeight = 1.0;  // 顺坡方向项权重（含大小 → 坡陡处方向性更强；即 logit 尺度）
            bool flowDownhill = true;     // true = 顺坡（-∇h）
            double mouthWeight = 0.0;     // 临海顶点引力（>0 = 更爱入海）
            // 梯度幅度下限/上限（噪声坐标单位）：<gmin 平地被抬到 gmin（保住方向性，减少内陆短河）、
            // >gmax 陡坡被压到 gmax（降低"一冲到底"的确定性 → 河更长）。要求 0 <= gmin <= gmax、有限。
            // 默认值来自 8 seed × 100×84 实测（见开发文档 §15）：长河（≥20 边）条数 5.4→7.5、
            // 长河边占比 48%→54%（对比"无裁剪 + 原步长"）。占位待实验。
            double gmin = 0.25;
            double gmax = 0.40;
            // 河流梯度的中心差分步长倍率：step = (1/64) × 本值（噪声坐标），差分窗口 = 本值/32。
            // 越大 → 覆盖范围越大、梯度越大尺度（河流更顺、更长）。要求 > 0、有限。
            // 参考：噪声域约 6 单位宽；8→h=1/8（局部），32→h=1/2（约一个最细 octave 格），
            // 48→h=3/4（约 1/4 张图的大尺度坡度）。实测（100×84×10 seed）均值河长随本值单调上升。
            double gradientSmoothScale = 48.0;
            // 河源抽样时**山地格相对平原格的权重**（`land && mountain` 记此值，平原记 1），必须 >= 0。
            // 于是 P(河源在山地) = w·M / (w·M + P)（M/P = 山地/平原陆地格数）——**自动随山密度上升**：
            // 山越多 → 山地源越多；山少 → 平原源越多。同一参数在山密度不同的图上给出不同的分布，
            // 无需为每张图改参数。特例：w = 0 → 全平原；w = 1 → 源分布 = 陆地面积占比；
            // w 越大越偏向山地（M > 0 且 P > 0 时不会退化成 100%，只趋近）。占位待实验。
            double mountainSourceWeight = 10.0;
            int maxStepsPerRiver = 400;   // 单河最大边数（0 = 不限）
            int sourceRetryPerRiver = 8;  // 源顶点临海时的重试次数
        } gen;
    } river;

    // 盟友边界闸门（CUSUM 检测"被盟友领土围死"，落地规格见 .docs/兵运动与盟友系统开发文档.md §12，
    // 算法出处 .docs/包围检测.md）：每兵维护统计量 S（`comp::AllyGate.cusum`），
    //   S ← max(0, S − (leakPerCell + tolerancePerCell) × 本 tick 步长) + 本 tick 盟友边界反弹数；
    // 泄漏项乘**步长**（= 该兵速度）→ 判据按"每格尝试次数"计，与兵速无关。
    // S ≥ alarmThreshold → 下一次穿越盟友边界时放行一次（不反弹、不占领）并清零 S。
    // 无联盟时永不触发（无盟友边界反弹）→ 与今日逐位一致。
    struct AllyGate {
        // c：参考泄漏率（次/格）。边界尝试率低于 c 的兵视为"路过"，边界近似绝对硬。
        // 默认 0.03 次/格：普通兵 0.15 格/tick → 约 0.005 次/tick。
        double leakPerCell = 0.03;
        // η：容忍裕度（次/格），与 c 同量纲；判据有效泄漏率为 c+η。默认取 0.1c。
        double tolerancePerCell = 0.003;
        // h：CUSUM 报警阈值（证据量）。判据松紧的主旋钮：误放行概率 ≈ (r/(c+η))^h（几何下降），
        // 放行延迟 ≈ h/(r−c−η)（线性上升）。默认 5：40 格封闭地块约 4.4 s 放行；越大越精确、
        // 越慢（6 约 5.3 s、8 约 6.5 s），越小越快越易误放行（4 约 3.4 s、3 约 2.6 s、2 约 2.5 s）。
        double alarmThreshold = 5.0;
    } allyGate;

    // 武器 profile（buildings 规格 §5.4 第一步）：周期动作 + 射弹属性的**唯一来源**。
    // 兵种只引用 profile（Unit::weapon，键 = profile 的 id）；建筑（炮塔）引用同一张表，
    // 因此"炮塔子弹 = 手枪子弹"不需要把建筑耦合到兵种表。id 全局唯一，进快照/配置校验。
    struct Weapon {
        std::string id;                  // 唯一 id（units.csv/jsonc 的 weapon 列引用它）
        PeriodicAction periodic = PeriodicAction::none;  // 周期动作（none = 不发射）
        int periodTicks = 0;             // 动作间隔（tick；periodic 非 none 时有效）
        double bulletSpeed = 0.0;        // 子弹基础速度（U/tick；手枪=恒定值，霰弹=随机中心）
        double bulletSpeedJitter = 0.0;  // 子弹速度随机半区间（U/tick；霰弹 ±；手枪 0）
        int    bulletCount = 1;          // 每次齐射子弹数
        int    bulletLifespanTicks = 0;  // 子弹寿命（tick）
        double bulletSize = 0.3;         // 子弹碰撞半径（世界单位 U）
        // P9（2026-08-07）散射：向正前方扇形齐射。全角 = bulletSpreadPIFrac·π
        //（霰弹 40° = 2π/9；手枪单发 → 0）。单颗在均布占位上加 ±(frac·半角) 抖动。
        double bulletSpreadPIFrac = 0.0;      // 散射总角（π 的分数；0 = 无散射）
        double bulletSpreadJitterFrac = 0.3;  // 角度抖动（半角的分数，均布上的轻度扰动）
    };
    // 武器表（下标 0..7 与 ArmyType 同名同序：normal/vanguard/.../shotgun —— 兵种名字与
    // 武器名字一一对应的约定由 initDefaultWeapons 与数据文件共同保证）。
    std::vector<Weapon> weapons;
    // id → weapons 下标（找不到返回 -1）。纯函数。
    int weaponIndex(const std::string& id) const {
        for (size_t i = 0; i < weapons.size(); ++i)
            if (weapons[i].id == id) return static_cast<int>(i);
        return -1;
    }
    // 武器 profile 查询（id 为空/未知 → 返回空 profile；调用方按"无周期动作"处理）。
    const Weapon& weapon(const std::string& id) const {
        static const Weapon kEmpty{};
        const int i = weaponIndex(id);
        return i >= 0 ? weapons[static_cast<size_t>(i)] : kEmpty;
    }
    // 兵种引用的武器 profile（Unit::weapon 为空 → 空 profile）。
    const Weapon& unitWeapon(int unitType) const {
        static const Weapon kEmpty{};
        if (unitType < 0 || unitType >= kArmyTypeCount) return kEmpty;
        return weapon(units[static_cast<size_t>(unitType)].weapon);
    }

    // 兵种基础定义（下标 = ArmyType）。
    struct Unit {
        double cost = 1.0;        // 产兵经济成本
        double speedMult = 1.0;   // 速度乘数（先锋2、激光/爆炸/地雷0.6）
        double sizeMult = 1.0;    // 碰撞半径乘数（结果仍为世界单位 U）
        double bounceMult = 1.0;  // 撞敌方领土反弹概率乘数（先锋0.4=60% 不反弹；开拓1.0 恒反弹）
        // 视觉半径（逻辑像素，zoom=1 空间）：army.png 对应子图的目测视觉大小（略小于
        // 最远像素距离，用户目测校准）。点选兵用（Phase 8，按兵种外置表）。
        // 校准值（2026-08，用户目测）：普通12/先锋13/开拓15/激光20/爆炸21/地雷17。
        double visualRadius = 12.0; // 点选视觉半径（逻辑屏幕像素，zoom=1）
        // 山地特性（细节改进，2026-08）：开拓兵进入概率更高（0.5×1.6=0.8 → 阻挡 20%）、
        // 在山地不减速（普通兵山地地形因子 = terrain.mountain.speedMult）。
        double mountainEnterMult = 1.0;  // 山地进入概率乘数（开拓 1.6）
        bool   mountainNoSlow = false;   // 山地中不减速（开拓 true）
        // P9 行为抽象：死亡特效（spawnArmy 填入 comp::Behavior）。
        // deathEffect 与迁移前硬编码映射一致：laser→laser、bomb→bomb、mine→mine、其余→none。
        DeathEffect deathEffect = DeathEffect::none;  // 死亡时生成的特效
        // 周期动作与射弹属性**不在此**：见 Weapon（unitWeapon(兵种) 取用）。
        std::string weapon;  // 武器 profile id（空 = 无武器）
        // 河流系统 §6.4：过河概率乘数（与 mountainEnterMult 同型；河骰通过率 =
        // clamp(cfg.river.crossChance × 本值, 0, 1)）。
        double riverCrossMult = 1.0;
    };
    std::array<Unit, 8> units = {{
        /* normal   */ {1.0,  1.0, 1.0, 1.0, 12.0, 1.0, false, DeathEffect::none,  "normal",  1.0},
        /* vanguard */ {3.97, 2.0, 1.0, 0.4, 13.0, 1.0, false, DeathEffect::none,  "vanguard", 1.0},
        /* pioneer  */ {4.03, 1.0, 1.0, 1.0, 15.0, 1.6, true,  DeathEffect::none,  "pioneer", 1.0},
        /* laser    */ {17.0, 0.6, 1.8, 1.0, 20.0, 1.0, false, DeathEffect::laser, "laser",   1.0},
        /* bomb     */ {23.0, 0.6, 1.8, 1.0, 21.0, 1.0, false, DeathEffect::bomb,  "bomb",    1.0},
        /* mine     */ {13.0, 0.6, 1.4, 1.0, 17.0, 1.0, false, DeathEffect::mine,  "mine",    1.0},
        /* pistol   */ {80.0, 0.5, 1.3, 1.0, 14.0, 1.0, false, DeathEffect::none,  "pistol",  1.0},
        /* shotgun  */ {120.0,0.5, 1.3, 1.0, 16.0, 1.0, false, DeathEffect::none,  "shotgun", 1.0},
    }};

    // ---- 建筑系统（.docs/建筑系统开发规格.md §5）----
    // 建筑定义（下标 = BuildingType）。**单值列**在 data/buildings.csv（连接键 type），
    // **行为参数**在 data/buildings.jsonc（按 type 叠加），与 units 同款 CSV+JSONC 混合。
    // 费用扣除时机是**结算时**（不是入队时，规格 §1）；造价乘数走 FactionMods::buildingCostMult。
    struct Building {
        BuildingType type = BuildingType::turret;
        double cost = 0.0;      // 建造经济成本（结算时扣，× mods.buildingCostMult）
        double scale = 1.0;     // 贴图目标宽度（世界单位 U；1.0 = 一格宽）
        double yOffset = 0.0;   // 贴图竖向偏移（世界单位 U；正 = 向上）
        // false → 不参与 AI 决策（**不是**用偏好 0 表示禁用，规格 §8.1）。CSV 的单元格是
        // 字符串 true/false，故配置层用 int 承载（0/1），避免为一个布尔列引入额外解析分支。
        // 2026-10-08：默认 AI 建筑行为上线，四行默认 true（与 data/buildings.csv 同步）。
        int aiEnabled = 1;
        double aiPreference = 0.2;  // 默认 AI 排序键的偏好系数（参照 unitPreference）
        // 方向箭头远离建筑的距离（世界单位 U；仅需方向建筑用，0 = 贴着建筑中心）。
        // 第二段（定向态）按下鼠标时，箭头在 0.3s 内从建筑中心匀减速滑到这个半径上（规格 §7）。
        double arrowRadius = 1.0;
        // 行为参数（buildings.jsonc）。
        bool needsFacing = false;      // 放置时须指定方向（炮塔/转向塔）
        bool requiresCoastal = false;  // 港口：至少一个边邻是海
        bool turnToFacing = false;     // 转向塔：己方兵进入后本 tick 剩余步长沿塔方向
        std::string weapon;            // 武器 profile id（炮塔用；空 = 不发射）
        std::vector<DeathEffect> onDestroy;  // 被敌方攻占时释放的效果（弹药库 = bomb+laser+mine）
        PlacementStrategy placement = PlacementStrategy::none;  // AI 放置策略（未知 id 报错）
    };
    // 建筑表（下标 = BuildingType 枚举值）。默认构造填充内置默认（见 initDefaultBuildings）。
    // **指定初始化**：加字段时不会因位置错位而静默改掉别的字段（单位表已用同一写法）。
    std::array<Building, kBuildingTypeCount> buildings = {{
        {.type = BuildingType::turret, .cost = 100.0, .scale = 1.0, .yOffset = 0.0,
         .aiEnabled = 1, .aiPreference = 0.2, .arrowRadius = 1.0, .needsFacing = true,
         .requiresCoastal = false, .turnToFacing = false, .weapon = "pistol",
         .onDestroy = {}, .placement = PlacementStrategy::turret},
        {.type = BuildingType::harbor, .cost = 50.0, .scale = 1.0, .yOffset = 0.0,
         .aiEnabled = 1, .aiPreference = 0.2, .arrowRadius = 1.0, .needsFacing = false,
         .requiresCoastal = true, .turnToFacing = false, .weapon = "",
         .onDestroy = {}, .placement = PlacementStrategy::harbor},
        {.type = BuildingType::turn_tower, .cost = 150.0, .scale = 1.0, .yOffset = 0.0,
         .aiEnabled = 1, .aiPreference = 0.2, .arrowRadius = 1.0, .needsFacing = true,
         .requiresCoastal = false, .turnToFacing = true, .weapon = "",
         .onDestroy = {}, .placement = PlacementStrategy::turn_tower},
        {.type = BuildingType::ammo_depot, .cost = 350.0, .scale = 1.0, .yOffset = 0.0,
         .aiEnabled = 1, .aiPreference = 0.2, .arrowRadius = 1.0, .needsFacing = false,
         .requiresCoastal = false, .turnToFacing = false, .weapon = "",
         .onDestroy = {DeathEffect::bomb, DeathEffect::laser, DeathEffect::mine},
         .placement = PlacementStrategy::ammo_depot},
    }};
    // 建筑专属标量（config.jsonc 的 buildingsCfg 段；单值列在 buildings.csv）。
    struct Buildings {
        int queueLimit = 64;  // 每势力事项队列上限（满则入队失败并告警，不静默丢弃）
        // AI 放置策略采样参数（规格 §8.3／"待实验"纪律：数值一律进配置）。
        int placementSampleCount = 16;    // 公共候选抽样次数
        int facingSampleCount = 16;       // 需方向建筑的朝向抽样次数
        int directionSimDistance = 20;    // 转向塔策略的模拟距离（格）
        // 未知 placement id 收集（加载期记录 → validate 报错；规格 §5.2 不静默回退）。
        // 纯加载期临时量，不参与模拟/快照（toJson 不输出）。
        std::vector<std::string> unknownPlacements;
    } buildingsCfg;
    // 建筑定义查询（按枚举值）。
    const Building& buildingDef(BuildingType t) const {
        const int i = static_cast<int>(t);
        return buildings[static_cast<size_t>(i >= 0 && i < kBuildingTypeCount ? i : 0)];
    }

    struct Faction {
        int id = 0;
        std::string name; // 菜单/消息显示名；缺省时由配置加载器补齐
        std::string description; // 菜单中的势力简介
        // 按 UTF-8 字符顺序指定名称颜色来源：primary 或 secondary；不足部分用 primary。
        std::vector<std::string> nameColors = {"primary"};
        std::array<int, 3> color = {127, 127, 127};   // 主色（双色系统⑫：渲染色主源；旧单色语义保留）
        std::array<int, 3> secondary = {191, 191, 191};  // 副色（双色系统⑫：旧势力默认浅灰）
        // P11 改版（用户定夺）：势力特色**不再影响兵种价格**（原 costDiv 价格折扣已移除），
        // 改由【兵种偏好系数】unitPreference 驱动默认 AI 的产兵分配（见 ProductionAI）。
        // 值 = 各兵种偏好系数（默认 1.0；>1 → 默认 AI 在该兵种上花费更多）。未来与科技挂钩。
        std::array<double, kArmyTypeCount> unitPreference = {1, 1, 1, 1, 1, 1, 1, 1};
        std::vector<BuffDef> buffs; // 声明式初始增益，与 tech.levels 使用同一格式
        // 以下字段保留为运行时/旧快照的派生兼容值，不再作为 factions.json 的配置入口。
        double speedMultAll = 1.0;      // 全兵速乘数
        double seaMult = 1.0;           // 下海概率乘数
        double bounceMultAll = 1.0;     // 全兵反弹概率乘数
        double pioneerSpeedMult = 1.0;  // 开拓兵速度乘数
        int extraLaserBeams = 0;        // 额外激光条数
        double laserDurationMult = 1.0; // 激光寿命乘数
        double laserLengthMult = 1.0;   // 激光长度乘数
        // 爆炸半径相对基础值的增加比例；0.7 表示基础值增加 70%。
        double bombRadiusBonus = 0.0;
        double mineTriggerBombRadiusBonus = 0.0;
        double freeArmyChance = 0.0;    // 兼容汇总值；实际概率按 buffs 的 param 分兵种
    };
    std::vector<Faction> factions;  // 下标即 id（0=中立；其余数量由 JSON 决定）

    // ---- 双色势力渲染派生色（视觉工程改进 ⑫；纯函数，四舍五入）----
    // 主色 = factions[id].color、副色 = factions[id].secondary。
    // 地块格填色 = 主:副:白 加权平均（render.tileMix）；城市图标填色 = 主:副:黑 加权（render.city.mix）。
    // id 越界 → 中性灰。实现见 Config.cpp（含单测）。
    std::array<int, 3> factionTileColor(int id) const;
    // 地块格填色（±variation 渐变，2026-08 双色密铺分档）：t∈[0,1] 渐变位置（0=副色侧、
    // 1=主色侧、0.5=中点 = factionTileColor(id)）。arch/laves 密铺按格类型/朝向分档取不同 t。
    std::array<int, 3> factionTileColor(int id, double t) const;
    std::array<int, 3> factionCityColor(int id) const;
    std::array<int, 3> factionSpawnArrowColor(int id) const;

    struct Effect {
        struct Bomb {
            int lifetimeTicks = 8;     // tt>8 消亡（数据配置 16）
            int conquerEveryTicks = 2; // tt%2==0 时占领/击杀（数据配置 4）
            double expansionRate = 1.0; // 爆炸半径时间推进倍率
            double baseRadius = 2.4;   // 炸弹死亡爆炸基础半径（世界单位 U）
        } bomb;
        struct Mine {
            double radius = 1.4;           // 静态半径
            int armTicks = 600;            // 10s 后进入可引爆状态
            int checkEveryTicks = 12;      // 每 12 tick 探测
            int timeoutTicks = 3600;       // 60s 超时自爆
            double triggerRadius = 1.54;    // 地雷触发距离（世界单位 U，不依赖地雷自身半径）
            double triggerBombRadius = 1.1; // 引爆/超时自爆爆炸初始半径（世界单位 U）
        } mine;
        struct Laser {
        int durationTicks = 22;        // 基础寿命（数据配置 44；绿5 ×1.5 = 66）
            double length = 30.0;          // 基础长度（绿5 ×1.5 = 45）
        int extendPerTick = 2;         // 每 tick 至多增长（数据配置 1）
            double killExtraRadius = 0.1;  // 击杀判定额外半径
            double beamSpreadPIFrac = 1.0 / 11.0;  // 绿5 三束的 ±π/11 夹角
        } laser;
    } effect;

    // P9 射弹全局参数（子弹绘制尺寸；山地寿命消耗倍率在 terrain.mountain）。
    struct Projectile {
        int drawSize = 32;  // 子弹 sprite 边长（逻辑像素，zoom=1；= sprite 原生 32）
    } projectile;

    // P14 经济重构（开发计划 P14，思路 9.3）：朴素逐 tick 收入模型。
    //   landIncome = perLandIncome × landCount；cityIncome = perLandIncome × cityBaseMult × Σ level^alpha
    //   （alpha = city.levelIncomeExponent）；capitalIncome = capitalBase + cityEconomyRate(正式首都)（P15 接入）。
    // 具体数值**不进开发文档、全部走 config、待实验**（思路 9.3 数值纪律）——此处给占位，验收后调参。
    struct Economy {
        double initialEconomy = 1.1;   // 初始库存（产兵启动资金；保留）
        double perLandIncome = 0.003;  // P14：普通领地每 tick 收益（待实验）
        double cityBaseMult = 8.0;     // P14：1 级城收入 = 该值 × 普通领地（待实验）
        double capitalBase = 0.0;      // P14/P15：正式首都城市收入加成（直接加数值；P15 接入，本阶段占位）
    } economy;

    // P13 城市系统（多格基建地块 + 等级 + 幂律分布，思路 9.1）。
    // P12 改版：等级形状表**按密铺**（正方形沿用 w×h 语义；六边形轴向偏移；
    // 三角形 U 偏移 + 朝向）。等级集按密铺（方 {1,2,4,6,9}、六 {1,3,4,6,7,9}、
    // 三 {1,2,4,6,8}）；普通/等面积密铺中等级数值恰好等于格数，半正密铺按实际面积。
    // 形状格 = 相对锚格中心的**世界单位 U 偏移**（ShapeCell{dx,dy}）——parity-free，
    // 放置时经 worldToCell 解析；不同朝向需在形状表中显式定义并用 anchorBases 限制。
    //（Map::shapeCells）；半正/Laves 已烘焙世界帧、锚格朝向由数据保证，运行时不旋转。
    struct City {
        // 形状格（相对锚格中心的世界单位 U 偏移）。
        struct ShapeCell {
            double dx = 0.0;
            double dy = 0.0;
        };
        struct Shape {
            // 锚点基础格限制位掩码（半正/Laves 表驱动；bit b = 允许 b 号基础格作锚）。
            // 0 = 不限制（方/六/三与未限制的形状）。用于"仅限朝向横平竖直的正方形"等规则。
            // JSON 中存为 "anchorBases": [组名或基础格编号的数组]；组名在 baseGroups 中定义
            //（几何完全一致的基础格归为一组）。运行时统一展开为本位掩码。
            std::uint32_t anchorBaseMask = 0;
            std::vector<ShapeCell> cells;  // cells[0] = 锚格（(0,0)）
        };
        // 一个密铺的等级集 + 形状表。levels 为去重等级；shapes 为全部形状变体
        // （同级多形状：Laves 部分等级有两种形状），shapeLevelIndex[s] 指向 levels。
        // 2026-08-16：levels 改 double——城市等级统一表示基建区域面积（U²）；Laves 因每格面积为 1，
        // 数值恰好等于离散格数。levelIndex 用容差匹配（同一实数的 JSON 往返/采样浮点）。
        struct TilingSet {
            std::vector<double> levels;
            std::vector<Shape> shapes;
            std::vector<int> shapeLevelIndex;
            // 贴图等级（1..10，与 levels 等长；空 = 缺省按 lround(levels[i]) 推导）。
            // 特例：Arch31212 的 4 级城（实际等级 3.43）用 4 级贴图（文档"为了与 3 级区分"）、
            // Arch3636 新增 4 级城（实际 4.5）用 4 级贴图——实际等级≠四舍五入，需显式指定。
            std::vector<int> iconLevels;
            int levelIndex(double level) const {
                constexpr double kTol = 1e-9;
                for (int i = 0; i < static_cast<int>(levels.size()); ++i)
                    if (std::fabs(levels[static_cast<size_t>(i)] - level) <= kTol) return i;
                return -1;
            }
            // 实际等级 → 贴图等级（缺省 lround；超范围 clamp 1..10）。
            int iconLevelFor(double level) const {
                const int li = levelIndex(level);
                if (li < 0) return std::clamp(static_cast<int>(std::lround(level)), 1, 10);
                if (li < static_cast<int>(iconLevels.size()) && iconLevels[static_cast<size_t>(li)] > 0)
                    return iconLevels[static_cast<size_t>(li)];
                return std::clamp(static_cast<int>(std::lround(levels[static_cast<size_t>(li)])), 1, 10);
            }
            int firstShapeIndex(double level) const {
                const int li = levelIndex(level);
                if (li < 0) return -1;
                for (int s = 0; s < static_cast<int>(shapeLevelIndex.size()); ++s)
                    if (shapeLevelIndex[static_cast<size_t>(s)] == li) return s;
                return -1;
            }
            int variantCount(double level) const {
                const int li = levelIndex(level);
                if (li < 0) return 0;
                int n = 0;
                for (int s : shapeLevelIndex)
                    if (s == li) ++n;
                return n;
            }
            const Shape* shapeFor(double level, int variant = 0) const {
                const int li = levelIndex(level);
                if (li < 0 || variant < 0) return nullptr;
                // 不假设同级变体在 shapes 中连续（T1）：按出现顺序取第 variant 个。
                int seen = 0;
                for (int s = 0; s < static_cast<int>(shapeLevelIndex.size()); ++s) {
                    if (s >= static_cast<int>(shapes.size())) break;
                    if (shapeLevelIndex[static_cast<size_t>(s)] != li) continue;
                    if (seen == variant) return &shapes[static_cast<size_t>(s)];
                    ++seen;
                }
                return nullptr;
            }
        };
        // alpha：n 级城经济收入 = n^alpha × 1 级城（>=1，数值待实验；P14 经济重构读取）。
        double levelIncomeExponent = 1.0;
        // gamma：等级幂律指数增量（>0，思路默认 0.5）。采样总指数 s = alpha + gamma。
        // 2026-08 起采样公式改为 .docs/临时文本.txt 的修正幂律：
        //   P(x) ∝ n_x * (x + beta)^{-s}
        // beta 按当前密铺最小等级动态取 (1 - minLevel)/2。
        double levelRankExponent = 0.5;
        // 各密铺等级/形状表（默认从 data/city_shapes.jsonc 加载；代码内置表作无文件兜底。
        // P1.2 起所有密铺（含 square/hex/tri）的 cells 统一为世界单位 U 偏移，config.jsonc 的
        // city 段仍可覆盖。**唯一存储**：sets[枚举值]（下标 0/1/2 = square/hex/tri）。
        // JSON 侧仍保留 `shapes`（square）/`hex`/`tri` 具名段以兼容旧文件，加载时折进 sets。
        std::array<TilingSet, kTilingTypeCount> sets;
        // 默认构造：填充全部密铺内置等级/形状表（裸 City{} 即可用，Map::cityConfig_ 等）。
        City();
        // 幂律总指数 s = alpha + gamma（采样用；经济 alpha 仍为 levelIncomeExponent）。纯函数。
        double rankExponent() const { return levelIncomeExponent + levelRankExponent; }
        const TilingSet& setFor(TilingType t) const {
            const int i = static_cast<int>(t);
            return sets[static_cast<size_t>(i >= 0 && i < kTilingTypeCount ? i : 0)];
        }
    } city;

    // P15 首都系统（思路 9.2）：迁都冷却等。数值待实验（只动 config 不动代码）。
    struct Capital {
        // 迁都冷却（tick）：首都沦陷后经此窗口方可正式迁都。= 迁都冷却秒数 × sim.tickRate。
        // 统一规范名 capital.relocationDelayTicks（计划与代码均不写死具体秒数）。
        double relocationDelayTicks = 3600.0;  // 占位 60s @60tick；待实验
    } capital;

    struct Sim {
        double tickRate = 60.0;
        int maxArmyGuard = 50000;  // 防跑飞保险，非实际瓶颈 //实际上现在远小于该数值时, 就卡得不能玩了.
    } sim;

    struct Render {
        int windowWidth = 2175;
        int windowHeight = 1425;
        int armyDrawSize = 48;
        // 山地线稿按原始 mountain.png 参数预烘焙；所有参数仅影响渲染，不消耗模拟 RNG。
        struct Mountain {
            int sourceWidth = 128;           // mountain.png 源图宽（源图像素）
            int sourceHeight = 128;          // mountain.png 源图高（源图像素）
            // 源图像素中的线宽；最终逻辑屏幕线宽还要乘 blockSize*zoom/sourceWidth。
            double strokeWidthPx = 6.0;
            // 面积缩放基准（世界面积 U²）；山纹非线条部分的缩放 = sqrt(cellArea / 此值)。
            double areaReference = 1.0;
            double colorDarken = 0.08;       // 山线颜色 = 势力色 × 此比例
            std::vector<std::array<double, 4>> segments = {
                {0.0, 119.0, 47.0, 1.0},
                {47.0, 1.0, 92.3, 127.0},
                {79.0, 90.0, 98.0, 53.0},
                {98.0, 53.0, 127.0, 127.0}};
        } mountain;
        // 沼泽静态波纹（地形系统 §8.1/§8.2）：世界坐标正弦线，裁剪到沼泽格。
        // 振幅/周期/行距/线宽全部以世界单位 U 表示；spacingU 是相邻基线距离，不是线宽。
        struct Swamp {
            double amplitudeU = 0.06;
            double periodU = 0.8;       // 水平波长（用户 2026-10-23：原 1.6，周期减半）
            double spacingU = 0.32;     // 相邻波纹基线间距
            double strokeWidthU = 0.025; // 线宽（远细于行距）
            double colorDarken = 0.08;  // 与山纹相同：势力色 × 此比例
            double minCellPx = 3.0;     // 单格屏幕像素低于此值不画
            int samplesPerPeriod = 8;   // 每波长的采样段数（LOD 绘制参数；降低段数换性能）
            int maxLinesPerCell = 64;   // 单格绘制行数安全上限（非玩法参数）
        } swamp;
        // 海洋动态波浪（地形系统 §8.3）：固定暗灰色，不乘势力色；只依赖世界坐标、配置与
        // 模拟时间（暂停冻结、倍速同步、读档/回放同图案）。
        struct Sea {
            double amplitudeU = 0.13;   // A：波形振幅（U）
            double periodU = 4.0;       // 波长（d = 2π / periodU）
            double spacingU = 1.0;      // 世界生成行的基线间距（U）
            double strokeWidthU = 0.045;
            std::array<int, 3> color = {112, 124, 136};  // RGB 0-255
            // y = A·sin(d·x + C(t)) + B(t)：
            //   C(t) = phaseAmplitudeRad·sin(phaseFrequencyPerTick·t + phaseOffsetRad)
            //   B(t) = bobAmplitudeU·sin(bobFrequencyPerTick·t + bobPhaseRad)
            // C 与 B 使用不同参数，模拟横向涌动与整体上下浮动。
            double phaseAmplitudeRad = 1.0;       // C 的振幅（rad）
            double phaseFrequencyPerTick = 0.006; // C 的角频率（rad/tick）
            double phaseOffsetRad = 0.0;          // C 的初相
            double bobAmplitudeU = 0.18;          // B 的振幅（U）
            double bobFrequencyPerTick = 0.0035;  // B 的角频率（rad/tick）
            double bobPhaseRad = 1.1;             // B 的初相
            // 有限波纹由世界坐标散列生成，与地块/密铺无关；两端渐细、渐隐。
            double lengthMinU = 3.0;             // 波纹长度下限（U）
            double lengthMaxU = 6.0;             // 波纹长度上限（U）
            double gapU = 1.5;                   // 同一行相邻波纹的最小留白（U）
            double rowJitterU = 0.2;             // 基线纵向位置偏移半幅（U）
            double endFadeU = 0.75;              // 两端渐细/渐隐长度（最多各占半条）
            double opacityMin = 0.35;            // 每条波纹固定透明度下限（0..1）
            double opacityMax = 0.85;            // 每条波纹固定透明度上限（0..1）
            double phaseOffsetJitterRad = 0.60;   // 每条波纹 C 初相偏移半幅（rad）
            double bobPhaseJitterRad = 0.25;     // 每条波纹 B 初相偏移半幅（rad）
            double minCellPx = 4.0;               // 单格屏幕像素低于此值不画
            int samplesPerPeriod = 8;
        } sea;
        // 双色势力渲染混合比例（视觉工程改进 ⑫；JSON: render.tile）：
        // 地块格填色 = 主色:副色:白 加权平均（主副比例接近，默认 0.35:0.35:0.30）。
        // variation（2026-08 双色密铺分档）：arch/laves 密铺按格类型/朝向分档时，
        // 主/副权重围绕 (primary, secondary) 对称摆动的半宽——档位 t∈[0,1] 处权重 =
        //   primary - variation + 2·variation·t （主权重）、
        //   secondary + variation - 2·variation·t （副权重）、白权重恒 white。
        // 即颜色随档位在 [(P-variation, S+variation, W) → (P+variation, S-variation, W)]
        // 闭区间内渐变（t=0 副色侧 / t=0.5 中点 / t=1 主色侧）；t=0.5 时权重恰为无渐变值。
        struct TileMix {
            double primary = 0.35;
            double secondary = 0.35;
            double white = 0.30;
            double variation = 0.1;
        } tileMix;
        // P13 城市渲染常数（render/CityRenderer）：细线围区阈值 / 细线势力色加深系数。
        // 等级图标不再有全局 iconScale 表：所有密铺（含 square）统一走预计算
        // iconFitScale[tilingName][texLevel]；缺失时按 1 倍缩放兜底（P1.2/P1.3）。
        struct City {
            // 每世界单位 U 的屏幕像素阈值（逻辑像素）：超过此值 → 高缩放档。
            double lineMinCellPx = 20.0;
            // （2026-08-08：`minIconSizePx` 已移除——普通城市随缩放继续缩小（无下限），
            // 正式首都/候补的保底最小宽改由 `capital.minIconSizePx` 承担。）
            // 细线宽（逻辑像素；仅高缩放绘制基建地块外廓）。
            double lineThickness = 1.5;
            // 高缩放细线颜色加深系数（0-1）：细线颜色 = 势力色 × lineDarken（与图标同势力色处理，
            // 但加深以便与城市图标区分）。0 → 黑，1 → 势力色原色。
            double lineDarken = 0.7;
            // 预计算"贴图最大内接框宽"（世界单位 U，中心 = 基建地块几何中心，不平移）。
            // 注意：字段名虽含 Scale，实际保存的是宽度，不是无量纲倍率。
            // 键：tilingName -> 贴图等级(1..10) -> fitW。由交互工具人工调定并经
            // tools/apply_city_icon_fit_scales.py 取同级最小值后写入。
            // 渲染时 fitW(U) = iconFitScale[tiling][texLevel] × cellPx；方形也使用此表，
            // 缺失时按 1 倍缩放兜底（不再乘以 iconScale）。
            std::unordered_map<std::string, std::unordered_map<int, double>> iconFitScale;
            // 贴图竖直平移（世界单位 U，正=向上；由交互工具逐条目人工调定）。
            // 每项 = 某贴图等级 + 某同级形状变体 + 某**锚基础格类**（baseGroups 一个数组）的偏移，
            // 同类内取均值（2026-08-26 去重：不再按单个 anchorB 展开）。渲染时 iconCy = centerY + value，
            // 命中条件 = iconLevel + variant 匹配 且 城市实际 anchorB ∈ bases。
            struct IconFitOffsetY {
                int iconLevel = 1;        // 贴图等级（1..10）
                int variant = 0;          // 同级形状变体下标（City::shapeVariant）
                std::vector<int> bases;   // 该锚基础格类的全部基础格（baseGroups 一个数组的值）
                double value = 0.0;       // 世界单位偏移（同类均值）
            };
            std::unordered_map<std::string, std::vector<IconFitOffsetY>> iconFitOffsetY;
            // 等级塔图标颜色加深系数（0-1）：图标色 = 势力色 × iconDarken（与玩家指示"城市显示
            // 亮度"×0.8 一致）。城市图标此前用满色势力色，在亮色陆地上对比弱 → 大城看不清
            //（2026-08-07 反馈），加深以提升对比度。0 → 黑，1 → 势力色原色。
            double iconDarken = 0.8;
            // 双色势力渲染（视觉工程改进 ⑫；JSON: render.city.mix）：城市图标填色 =
            // 主色:副色:黑 加权平均（主比例显著高，默认 0.60:0.20:0.20）。
            struct Mix {
                double primary = 0.60;
                double secondary = 0.20;
                double black = 0.20;
            } mix;
            // 产兵方向箭头颜色 = 主色:副色:黑加权平均（arrow2.png）。
            struct SpawnArrow {
                double primary = 0.60;
                double secondary = 0.10;
                double black = 0.30;
                // 城市面积为 U²；箭头距离使用 sqrt(area / 此值)，此值是面积尺度。
                double areaDivisor = 3.0;
            } spawnArrow;
            // 图标中心 = 基建地块几何中心（2026-08-07：移除 offsetY 错开偏移，见 P13 后续修订）。
        } city;

        // P15 首都渲染常数（render/CityRenderer）：首都图标/更粗细线/候补虚化。
        // 放大/缩小行为同普通城市（复用 city.lineMinCellPx 高缩放阈值）。
        struct Capital {
            // 低缩放**正式首都/候补**图标保底最小宽（逻辑像素）：首都不随缩放继续缩小到该值以下
            //（普通城市无此下限、随缩放继续缩小）。2026-08-08 用户定夺：使缩到最小时首都渲染得
            // 比之前更大（原 city.minIconSizePx=12 → 本值 20，数值待实验）。
            int minIconSizePx = 20;
            // 正式首都基建区细线宽（比普通城市粗；高缩放才画）。
            double lineThickness = 2.5;
            // 候补指定新都虚化首都图标透明度（0-1）。
            double designatedAlpha = 0.45;
        } capital;
        // 建筑渲染（建筑系统规格 §7）。
        struct Building {
            double ghostAlpha = 0.45;  // 预放置幽灵/队列中未建成建筑的透明度（参照 capital.designatedAlpha）
            // 临时资产目录（data/building/<type>.png 与 invalid.png）；正式贴图就位后直接替换同名文件。
            std::string dir = "data/building";
        } building;
        // 城市选择命中与产兵指示（交互命中半径除外，其余为视觉参数）。
        struct Player {
            double hoverCityRadius = 2.0;    // 城市命中半径（世界单位 U）
            double markerAlpha = 0.85;       // 指示圈透明度（0-1）
            double markerRotateSpeed = 0.03; // 指示圈旋转角 / tick（rad）
            // 环外径（标称 U）= max(城市 AABB w,h) + 此边距。
            double markerRingMargin = 1.5;
            // 箭头尖端与城市 AABB 边缘的间距（标称 U）。
            double markerArrowGap = 0.6;
        } player;
        // 河流渲染（河流系统 §7.2/§10）：粗纯黑折线，画在城层之下（由 MapRenderer→CityRenderer
        // 的调用次序保证）。**线宽是世界量**：屏幕线宽 = max(minPx, widthU × 每 U 像素数)，
        // 于是随缩放同比变化（放大变粗、缩小变细）但永不细于 minPx（§7.2 "缩放 + 最小宽度"）。
        struct River {
            double widthU = 0.12;                  // 河线宽（世界单位 U），必须 > 0
            std::array<int, 3> color = {0, 0, 0};  // 河线颜色（RGB 0-255），纯黑默认
            double minPx = 0.9;                    // 屏幕线宽下限（逻辑像素），必须 >= 0
            // LOD：单格屏幕像素小于此值时整层不画（0 = 始终画，必须 >= 0）。
            double minCellPx = 0.0;
        } river;
    } render;

    // 消息面板（P4）：消息持续留存（不自动消失），仅超上限丢最旧。
    struct Ui {
        int messageMaxShown = 12;  // 面板同时展示上限（超量立即丢弃最旧）
    } ui;

    // P8 科技系统（思路"科技细节"节为准，覆盖计划 P8 的 pointsEveryTicks 模型）：
    //   科技点 = 城市产出（每 tick 每座 n 级城产 n × pointsPerCityLevel × mods.techGainMult 点）；
    //   阈值门槛：points >= threshold → 清空科技点 + 获得一次科研机会，threshold += thresholdStep。
    //   玩家 3 选 1（candidates 用游戏 Rng 采样）；AI 随机选一个可升级科技。
    //   节奏（用户定夺 2026-08-08 放慢默认）：pointsPerCityLevel 默认 0.01（占位待实验）。
    struct Tech {
        using Level = BuffDef;  // 一条效果（Add 为直接增量；升级 = 用新一级整组替换旧组）
        struct TechDef {
            std::string id;     // 唯一 id（事件 data / 排序键）
            std::string name;   // 显示名（如"节流·普通兵"）；描述性文案在 texts 按 id 取
            // levels[i] = 第 i+1 级的**一组**累计效果（可多条，如"密集防御"= 造价 + 禁征服）；
            // maxLevel = size。取当前级时整组生效（不逐条叠加低等级）。
            std::vector<std::vector<Level>> levels;
            std::vector<int> preferenceUnits;  // 每级使默认 AI 这些兵种偏好 +preferencePerLevel
        };
        double thresholdBase = 1000.0;    // 初始阈值（到阈值清点 + 科研机会）
        double thresholdStep = 1000.0;    // 每次科研后阈值提升
        double pointsPerCityLevel = 0.01; // 每级城市每 tick 科技点系数（放慢默认，占位待实验）
        double preferencePerLevel = 0.5;  // 每级默认 AI 兵种偏好加成
        int playerCandidateCount = 3;     // 玩家候选科技数（思路"随机刷新出三个科技"）
        std::vector<TechDef> techs;
        // id → techs 下标（找不到返回 -1）。纯函数。
        int techIndex(const std::string& id) const {
            for (size_t i = 0; i < techs.size(); ++i)
                if (techs[i].id == id) return static_cast<int>(i);
            return -1;
        }
    } tech;

    // 文本表查询：key → 文案（找不到返回 nullptr）。线性扫描（表 ~百条，非热路径）。
    const std::string* text(const std::string& key) const;
    // 文本条目查询（含 format 列）：找不到返回 nullptr。buff 渲染用（需要行级默认格式）。
    const TextEntry* textEntry(const std::string& key) const;
    // 兵种显示名（texts: unit.<type>.displayName）；缺键回退单位配置键（normal/vanguard/...）。
    // 统计面板与 buff 文案模板的 {unit} 共用此唯一入口。
    std::string unitDisplayName(int unitType) const;
    // 全兵种显示名（texts: unit.all.displayName，如"所有兵种"）；缺键返回空串。
    // 用于 param=-1 时 {unit} 的默认文本（空串 = 句子里不出现兵种名，保持旧显示）。
    std::string unitAllDisplayName() const;
    // 科技短描述/机制长描述（texts: tech.<id>.desc / tech.<id>.detail）；缺键返回空串。
    // level>0 时优先取级专用 `tech.<id>.<tag>.<level>`，没有则回退通用 `tech.<id>.<tag>`。
    // 科技不缓存文案：文案只存 texts 一份，展示端按 id（+当前/待选等级）取。
    std::string techDesc(const std::string& techId, int level = 0) const;
    std::string techDetail(const std::string& techId, int level = 0) const;
    // 上述两者的共用实现：级专用 → 通用 → 空串。
    std::string techText(const std::string& techId, const char* tag, int level) const;
    // 该级"手写的效果块"（texts: tech.<id>.effects[.<level>]）渲染结果；返回 nullopt = 不存在，
    // 让调用方按 levels 的 buff 自动生成效果行（文本系统扩展 §2：整块替换，不按下标覆盖）。
    std::optional<std::string> techEffects(const std::string& techId, int level,
                                           const TextVars& vars) const;

    // 从 JSON/JSONC 文本解析（覆盖默认值，缺键保持默认）。
    static Config loadFromJson(const std::string& jsonText);
    // 从文件解析；核心文件同目录的 render.jsonc/techs.jsonc/factions.jsonc/units.jsonc/texts.jsonc
    // 按对应顶层段覆盖核心配置。其中 techs/factions/units/texts 为 CSV+JSONC 混合（.csv 提供
    // 必填单值列，.jsonc 提供独有/可选字段并按连接键叠加）。
    // A（path）缺失/损坏时回退 fallbackPath（默认 data/default/config.jsonc——发行包里由打包脚本
    // 从 data/ 生成的只读副本；**仓库开发树不保留该目录**，因此开发时缺失就直接用代码内置默认值），
    // 分片也从 fallbackPath 同目录取（CSV 与 .jsonc 成对，不跨目录混用）。
    static Config loadFromFile(const std::string& path);
    // 显式指定回退配置（测试用；也可给工具复用）。fallbackPath == path 时不做二次尝试。
    static Config loadFromFile(const std::string& path, const std::string& fallbackPath);
    // 严格校验指定配置及其同目录分片，不触发 loadFromFile 的回退；供发布检查/CLI 使用。
    // units/factions/techs/texts 分片存在时，其 CSV 侧车缺失即视为错误。
    static bool validateFile(const std::string& path, std::string* err = nullptr);
    // 从外置 data/city_icon_fits.jsonc 加载 render.city.iconFitScale/iconFitOffsetY（2026-08-26）。
    // 该两块不再读 config.json；缺省空（任何密铺缺 fit 时按 1 倍缩放兜底，P1.2/P1.3）。
    static void loadCityIconFits(Config& c);

    // 默认构造：填充内置武器 profile 表（weapons），使裸 Config{} 即可用于无配置文件路径
    // （与 Config::City::City() 填充城市形状表同理）。
    Config();
    // 仅填充内置武器 profile 表（id 与 ArmyType 同名同序），不构造完整 Config、不触碰磁盘。
    // 定义在 Config.h 之后，供上面的默认构造函数使用（前向声明，避免头文件循环）。
    static void initWeapons(std::vector<Weapon>& v);

    // 序列化完整配置为 JSON（存档/回放用，Phase 6）。
    // 与 loadFromJson 键一一对称，保证 loadFromJson(toJson(cfg)) == cfg（往返无损）。
    std::string toJson() const;

    // 校验已解析配置的类型派生值、数值域和跨字段约束。
    bool validate(std::string* err = nullptr) const;
};

// 仅填充内置默认势力表（0..8），不构造完整 Config、不触碰磁盘（M5：供 Simulation 兜底复用）。
void initDefaultFactions(std::vector<Config::Faction>& v);

// 单位实际山地进入概率 = 基础 × 兵种乘数（封顶 1.0）。细节改进：开拓兵更高（阻挡概率降低）。
inline double mountainEnterChanceFor(const Config& cfg, int unitType) {
    return std::min(1.0, cfg.terrain.mountain.enterChance
                             * cfg.units[static_cast<size_t>(unitType)].mountainEnterMult);
}

// 单位在山地中是否减速（细节改进：开拓兵不减速）。进山/出山/下海的复原都以此为准。
inline bool slowsInMountain(const Config& cfg, int unitType) {
    return !cfg.units[static_cast<size_t>(unitType)].mountainNoSlow;
}

}  // namespace lw
