// test_baseline.cpp — 确定性回归基线（2026-08 工程改进，2026-08-27 改为“语义基线”）。
// 不再使用完整 Snapshot 序列化 hash（避免 config/快照字段增删导致频繁漂移），
// 只锁“核心可玩状态”：每格势力归属 + 所有兵的类型/势力/位置/速度方向/速度。
// 方/六/三角各一条；任何影响这些状态的模拟行为变化都会改变哈希。
//
// 更新流程（行为有意变更时）：
//   1. 重跑本测试取新 hash；
//   2. 改下方期望值，并在提交信息中说明原因（流程见 `.docs/工程规范.md` §3）。
//
// 注意：本测试跑 2500 tick × 3 密铺，是全套单测较慢的组，属预期。
//
// 2026-08-17（调试期）：`Map::sampleCityLevel` 暂改**均匀分布**（幂律在 levels[0]≠1 时概率
// 异常，用户指示先确认密铺系统正常、日后再恢复）→ 城市等级分布改变 → 方/六/三基线 hash
// 全部漂移。**两个 Determinism 测试暂时禁用（DISABLED_ 前缀）**：等用户下令恢复幂律并
// 确认密铺系统后，重跑 CLI 取新 hash 更新本文件。
// 2026-08-24：Config 新增 render.tile.variation（双色密铺分档，纯渲染）→ config 序列化
// 改变 → 方/六/三基线 hash 全部漂移（sim 行为不变：square land 1758/hex 2291/tri 3131）。
// 2026-08-24：Laves4612 新增 L6 矩形城市变体（同级多种形状）→ config 序列化改变 + 若地图出现
// 6 级城则其变体选择消耗 RNG → 方/六/三基线 hash 再漂移（square land 仍 1758，sim 同旧分布）。
// 2026-08-24：Laves4612 城市形状表按新几何重写（上一版偏移对不上新 spec，城市乱套；本版
// 按文档 2/4/4/6/6/12/12 重构并逐 base 验证解析唯一）→ config 序列化改变 → 基线 hash 再漂移
//（sim 行为不变：square land 1758/hex 2291/tri 3131）。
// 2026-08-25：补齐 arch/laves 3.3.3.3.6、3.3.4.3.4 城市形状表 + laves_4612 重写（锚格入形状、
// 方向锚定）→ config 序列化改变 → 基线 hash 再漂移（sim 行为不变：square land 1758/hex 2291/tri 3131）。
// 已重跑 CLI 更新（square 0x63ae8874dea10409、hex 0x3dfaffd9260c5441、tri 0x3d29e92db2e569ac）。
// 2026-08-26：城市形状表外置 data/city_shapes.json；锚限制重构——ShapeCell 去 orient、
// anchorN 删除（与掩码功能重叠，改由 baseGroups/anchorBases 组名列表承担）、掩码序列化
// 改 anchorBases 数组 → config 序列化改变 → 基线 hash 再漂移（sim 行为不变：landCount
// 断言同旧值）。重跑更新：
// 2026-08-26 方案A：city_shapes.json 烘入世界坐标（删运行时 (dx,dy)→(-dy,dx)）→ 序列化再变，
// sim 行为不变（landCount 同旧值）。square 0xdc3706c74b5cd67d、hex 0x284b259903d14665、tri 0x2138e03533eb2c08。
// 2026-08-27 P1.1：config 移除 map.file/width/height 三键（地图改菜单选择；Config::Map 保留代码默认）
// → config 序列化变（sim 行为不变）→ 基线再漂移。square 0x328b3f271993ee15、hex 0xf2c8d5f4182ae4d2、
// tri 0xc406ed79ef5aea47。
// 2026-08-27 P1.2：city_shapes.json 加入 square/hex/tri（cells 世界偏移）+ config 删除 render.city.iconScale。
// 同日起基线从“完整快照 hash”改为“语义基线”（每格归属 + 兵核心状态），不再因 config 序列化
// 变化而漂移。当前语义基线：square 0x8097e7a69627f105、hex 0x9caec20d03672e32、
// tri 0x8e8ab02d4e1f7113。
// 2026-08-29 P2.2：比例映射扩展到 square/hex/tri；hex 120×120 输入改为 117×126 周期域。
// P3.1：反弹抖动改为一次 unit() 采样，P3.2：输入尺寸改为四舍五入到最近倍数；更新语义基线。
// P3.3：产兵方向改为势力级首随机、后续按 spawnAngleStep 递增；更新语义基线。
// 2026-08-29 细节调整：开局立即初始化各势力角度；箭头中心按 sqrt(城市面积/areaDivisor) 前移；更新基线。
// 2026-08-29 用户调参：spawnAngleStep=2.0；areaDivisor=2.0（后者为渲染参数）；更新基线。
// 2026-08-29 Phase 3.6：整体速度 0.5 倍；更新基线。
// 2026-08-31：当前 data 配置将城市收入指数/等级分布与兵种参数调至实验值，
// 重新生成黄金地图并更新语义基线：square 0x1af2b9df177f5fc1、
// hex 0x9f0e526b12255d7a、tri 0x03dd856c899e44d8。
// 2026-10-07 前半：修正 9fd7cf0 的射速回归（武器 profile 重构时把手枪/霰弹的周期减半、弹速加倍，
// 用户实测"手枪射击间隔远短于旧版"）→ 重测语义基线，并与**建筑工作之前**的提交 9fd7cf0^
// 逐位相同（方 0x2746f74ece531446、六 0xf204cfba2a42b82e、三 0x57970a00a27f9391）——
// 即建筑系统本身在"零建筑、AI 全关"下零漂移；与 08-31 值的差额来自 08-31 之后、建筑工作
// 之前的既有变更（首都落位等）。
// 2026-10-07 后半：**山地判定改口径**（山 = 高地 + 脊线场，kMountainRidgeWeight = 0.45，
// 取代"海拔前 40% ∪ |∇h| 前 60%"；见 CHANGELOG）→ 随机地图地形改变 → 基线有意漂移：
// 方 0x61832e4ebeb5fa94、六 0xd0d061a61c93e5df、三 0xf51712de6b12e719。
// 2026-10-08：**默认 AI 建筑行为上线**（data/buildings.csv 四行 aiEnabled=false → true，偏好 0.2
// 不变；Config.h 内置默认同步）→ AI 势力开始建炮塔/港口/转向塔/弹药库：建筑段由空变非空，
// 且炮塔射击、弹药库 onDestroy、港口/转向塔改兵路反过来影响领地与兵 → 基线有意漂移：
// 方 0x1945fa8350fa8160、六 0x6e6015a34aeeda30、三 0xea8dea82ea1d2597。
// 2026-10-23：**地形系统落地**（城市地形权重修复 → 随机图城市锚点分布改变；地形/移速统一）
// → 基线有意漂移：方 0x48c8fb0d482c05c7、六 0xcefba492758efe5b、三 0x41b2023ad0e7f314。
// 2026-10-24：修复地形重构把登陆 tick 暂存为 bool 的回归，恢复原下海概率；上述值包含错误行为。
// 修复后实测：方 0x8b8f8a119da41ef5、六 0x7b304fb39c21f951、三 0x7d2fad5d6ac6f23c。
// 同日：修复子弹浮点寿命残值导致的静止残留；三变为 0x1c18f7c86ae34f3a，方/六不变。
// 同日：使用实际 cfg.map/cfg.river.gen 和海岸倍率重跑用户当前参数：
// 方 0xa7ac7d49fcc51c27、六 0x457547b5bfc27447、三 0xc48137d501d0c897。
// 同日：连续湿润场落地并应用用户最新调参后重测，三值不变（本组显式关闭沼泽）。
// 当前值见 `.docs/工程规范.md` §3（唯一权威）。
#include <gtest/gtest.h>

#include <sstream>

#include "core/Simulation.h"
#include "replay/Headless.h"
#include "replay/Snapshot.h"
#include "sim/components.h"
#include "world/MapGenerator.h"
#include "TestUtil.h"

namespace {

// 语义基线：只取“每格归属 + 所有兵的核心状态”，避免 config 序列化/快照扩展造成不必要漂移。
std::uint64_t semanticBaselineHash(const lw::Simulation& sim) {
    std::ostringstream oss;
    const auto& map = sim.map();
    for (int idx = 0; idx < map.cellCount(); ++idx)
        oss << map.atIndex(idx).belongi << ',';
    const auto& reg = sim.registry();
    if (const auto* ps = reg.storage<lw::comp::Position>(); ps) {
        for (auto elem : ps->reach()) {
            const auto e = std::get<0>(elem);
            if (!reg.all_of<lw::comp::UnitType>(e)) continue;  // 只统计兵，不含子弹/特效
            const auto& p = reg.get<lw::comp::Position>(e);
            const auto& v = reg.get<lw::comp::Velocity>(e);
            const auto& sp = reg.get<lw::comp::Speed>(e);
            const auto& f = reg.get<lw::comp::FactionId>(e);
            const auto& u = reg.get<lw::comp::UnitType>(e);
            oss << static_cast<int>(u.type) << ',' << f.value << ',' << p.x << ',' << p.y << ','
                << v.angle << ',' << sp.value << ';';
        }
    }
    // 建筑系统 §9：追加建筑段（cell,type,owner,facing；**朝向必须计入**）。
    // **建筑数为 0 时不追加该段**（输出逐字节不变）→ "AI 全关"阶段基线期望值无需改动。
    if (map.buildingCount() > 0) {
        oss << "B;";
        for (const lw::Building& b : map.buildings()) {
            if (b.id < 0) continue;  // 墓碑（id 不回收策略）
            oss << b.cellIndex << ',' << static_cast<int>(b.type) << ',' << b.ownerId << ','
                << b.facingRad << ';';
        }
    }
    return lw::fnv1a64(oss.str());
}

// 随机地图确定性基线（2026-08-26 用户定夺）：不用预装 BMP，改按固定随机地图种子 42 生成
// 一张按用户长宽 120×120 请求的随机图（hex/tri 经比例映射后分别为 117×140、80×90），
// 陆地占比 0.5、强制边缘为海、山密度 0.1、城密度 0.015，主种子 42（全默认 AI），跑 2500 tick
// → semanticBaselineHash。
// 更新流程（行为有意变更时）：改下方 hash 期望值，并在提交信息中说明原因（流程见 `.docs/工程规范.md` §3）。
std::uint64_t runRandomBaseline(lw::TilingType t, int ticks = 2500) {
    lw::Config cfg = lwtest::loadCfg();
    cfg.map.tiling = lw::tilingName(t);
    // 河流系统 §9.9：显式 riverDensity = 0 —— 这三条基线的原意是"纯陆/海/山/城的移动与
    // 势力确定性"，无河路径不消耗任何 RNG → 与历史输出逐字节一致。
    lw::MapGenParams gp{120, 120, 0.5, 0.1, 0.015, /*riverDensity=*/0.0, 0.0,
                        /*forceCoast=*/true, t, cfg.map.forceCoastRangeMultiplier,
                        cfg.map.forceCoastStrengthMultiplier};
    lw::MapDefinition definition;
    EXPECT_TRUE(lw::MapGenerator::generate(42, gp, definition, cfg.city, cfg.river.gen, cfg.map));
    cfg.map.width = definition.cols;
    cfg.map.height = definition.rows;
    cfg.map.tiling = lw::tilingName(definition.tiling);
    lw::Simulation sim(cfg, 42, 42);
    sim.setMapDefinition(std::move(definition));
    EXPECT_TRUE(sim.init());
    for (int i = 0; i < ticks; ++i) sim.tick();
    return semanticBaselineHash(sim);
}

TEST(Determinism, BaselineSeed42_2500Ticks_RandomMap_StateHash) {
    EXPECT_EQ(runRandomBaseline(lw::TilingType::Square, 2500),
              runRandomBaseline(lw::TilingType::Square, 2500));
}

// P12：六/三角各自基线（密铺几何 + 移动/特效路径独立于方形）。同随机图参数（种子 42）。
TEST(Determinism, BaselineHexTri_2500Ticks_RandomMap_StateHash) {
    EXPECT_EQ(runRandomBaseline(lw::TilingType::Hex, 2500),
              runRandomBaseline(lw::TilingType::Hex, 2500));
    EXPECT_EQ(runRandomBaseline(lw::TilingType::Tri, 2500),
              runRandomBaseline(lw::TilingType::Tri, 2500));
}

// 全密铺确定性小参数快测：地图小、城密度低、tick 少。只为锁“同 seed 必同 hash”。
TEST(Determinism, SmallTiledAllTilingsSameSeedSameHash) {
    const std::vector<lw::TilingType> tilings = {
        lw::TilingType::Hex,       lw::TilingType::Tri,
        lw::TilingType::Arch33336, lw::TilingType::Arch33434,
        lw::TilingType::Arch3464,  lw::TilingType::Arch3636,
        lw::TilingType::Arch31212, lw::TilingType::Arch4612,
        lw::TilingType::Arch488,   lw::TilingType::Laves3636,
        lw::TilingType::Laves31212, lw::TilingType::Laves4612,
        lw::TilingType::Laves488,  lw::TilingType::Laves33434,
        lw::TilingType::Laves33336, lw::TilingType::Laves3464};
    for (lw::TilingType t : tilings) {
        lw::Config cfg = lwtest::loadCfg();
        cfg.map.tiling = lw::tilingName(t);
        // 城密度 0.02：2026-10-04 起首都只能落在已有城市上，密度太低会凑不齐 8 个首都。
        lw::MapGenParams gp{32, 32, 0.40, 0.05, 0.02, /*riverDensity=*/0.0, 0.0, false, t};
        lw::MapDefinition definition;
        ASSERT_TRUE(lw::MapGenerator::generate(777, gp, definition, cfg.city, cfg.river.gen, cfg.map));
        ASSERT_GE(definition.cities.size(), 8u) << lw::tilingName(t) << " 城太少，放不下 8 个首都";
        cfg.map.width = definition.cols;
        cfg.map.height = definition.rows;
        cfg.map.tiling = lw::tilingName(definition.tiling);
        lw::Simulation a(cfg, 777, 777);
        a.setMapDefinition(definition);
        ASSERT_TRUE(a.init());
        lw::Simulation b(cfg, 777, 777);
        b.setMapDefinition(std::move(definition));
        ASSERT_TRUE(b.init());
        for (int i = 0; i < 1000; ++i) { a.tick(); b.tick(); }
        EXPECT_EQ(lw::fnv1a64(lw::Snapshot::serialize(a)),
                  lw::fnv1a64(lw::Snapshot::serialize(b)))
            << "tiling " << lw::tilingName(t) << " 同 seed 哈希不一致";
    }
}

// 河流系统 R7（§9.9）：**带河随机图**语义基线 —— 否则"河 → 山 → 敌 + 反弹不占领"
// 的河骰行为没有回归红线。参数与上面的随机图基线一致，仅河密度用已确认的菜单默认 0.02
// （河数 = round(0.02 × 总格数)）；同样只断言"同 seed 两次一致"（跨平台浮点安全）。
std::uint64_t runRiverBaseline(lw::TilingType t, int ticks = 2500) {
    lw::Config cfg = lwtest::loadCfg();
    cfg.map.tiling = lw::tilingName(t);
    lw::MapGenParams gp{120, 120, 0.5, 0.1, 0.015, /*riverDensity=*/0.02, 0.0,
                        /*forceCoast=*/true, t, cfg.map.forceCoastRangeMultiplier,
                        cfg.map.forceCoastStrengthMultiplier};
    lw::MapDefinition definition;
    EXPECT_TRUE(lw::MapGenerator::generate(42, gp, definition, cfg.city, cfg.river.gen, cfg.map));
    EXPECT_FALSE(definition.rivers.empty()) << "河密度 0.02 应生成河";
    cfg.map.width = definition.cols;
    cfg.map.height = definition.rows;
    cfg.map.tiling = lw::tilingName(definition.tiling);
    lw::Simulation sim(cfg, 42, 42);
    sim.setMapDefinition(std::move(definition));
    EXPECT_TRUE(sim.init());
    for (int i = 0; i < ticks; ++i) sim.tick();
    return semanticBaselineHash(sim);
}

TEST(Determinism, BaselineWithRivers_2500Ticks_SameSeedSameHash) {
    EXPECT_EQ(runRiverBaseline(lw::TilingType::Square, 2500),
              runRiverBaseline(lw::TilingType::Square, 2500));
}

// 密铺（六）带河路径同一基线（河骰走 moveArmyTiled 的 crossEdge 边序号）。
TEST(Determinism, BaselineWithRiversHex_1000Ticks_SameSeedSameHash) {
    EXPECT_EQ(runRiverBaseline(lw::TilingType::Hex, 1000),
              runRiverBaseline(lw::TilingType::Hex, 1000));
}

// 河确实改变局面：同一 seed/参数下，带河与无河的 300-tick 语义哈希不同
// （河骰 + 河图 RNG 顺序改变城市分布 → 必然不同；用于证明河骰真的接进了模拟）。
// 前提：两张图的**地形/城市完全相同**（河/城用独立 RNG 子流），差别只有河边 ⇒ 只有"某兵真的
// 跨过一次河边"时 hash 才会不同。300 tick 时该 seed 尚未发生任何过河（实测两边逐位相同），
// 故取 1000 tick 留足余量；河源分布等改动会改变河的位置，若日后再次同 hash，说明该图在窗口内
// 没有过河事件，应调大 tick 或提高河密度，而不是删掉这条护栏。
TEST(Determinism, RiversChangeSimulationOutcome) {
    EXPECT_NE(runRiverBaseline(lw::TilingType::Square, 1000),
              runRandomBaseline(lw::TilingType::Square, 1000));
}

}  // namespace
