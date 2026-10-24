// test_baseline_report.cpp — 语义基线**取数工具**（不是断言测试）。
// 背景：`.docs/工程规范.md` §3 规定"行为有意变更时，重跑取新 hash、改期望值、在提交信息说明原因"，
// 但语义基线 hash 只写在 `test_baseline.cpp` 的注释里，没有任何可执行入口能打印它 ——
// 每次更新都要临时改测试。本文件把取数固定下来：
//
//   ./build-linux/landwar_tests --gtest_filter='BaselineReport.*'
//
// 输出即 `.docs/工程规范.md` §3 表格要填的三个值（方/六/三）。**本文件不做任何断言**，
// 因此不会因 data/ 调参或行为变更而失败；真正的红线仍是 test_baseline.cpp 的自一致性断言。
//
// 注意：与 test_baseline.cpp 使用**完全相同的**随机图参数（种子 42、120×120、陆地 0.5、
// 山 0.1、城 0.015、无河、强制边缘海、2500 tick），否则取到的不是同一串 hash。
#include <gtest/gtest.h>

#include <cstdio>
#include <sstream>

#include "core/Simulation.h"
#include "core/GameDefs.h"
#include "replay/Headless.h"
#include "sim/components.h"
#include "world/MapGenerator.h"
#include "TestUtil.h"

namespace {

// 与 test_baseline.cpp::semanticBaselineHash 逐字相同（唯一实现，两边必须同步改）。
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

std::uint64_t runBaseline(lw::TilingType t, int ticks = 2500) {
    lw::Config cfg = lwtest::loadCfg();
    cfg.map.tiling = lw::tilingName(t);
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

}  // namespace

TEST(BaselineReport, PrintSemanticHashes) {
    const lw::TilingType tilings[3] = {lw::TilingType::Square, lw::TilingType::Hex,
                                       lw::TilingType::Tri};
    for (lw::TilingType t : tilings) {
        const std::uint64_t h = runBaseline(t);
        std::printf("semantic baseline %-6s 0x%016llx\n", lw::tilingName(t),
                    static_cast<unsigned long long>(h));
    }
}
