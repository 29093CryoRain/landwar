// BaselineUtil.h — 基线测试与取数入口共用的场景及摘要口径。
#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <utility>

#include "core/Hash.h"
#include "core/Simulation.h"
#include "sim/components.h"
#include "world/MapGenerator.h"
#include "TestUtil.h"

namespace lwtest {

// 语义基线：只取“每格归属 + 所有兵的核心状态”，避免 config 序列化/快照扩展造成不必要漂移。
inline std::uint64_t semanticBaselineHash(const lw::Simulation& sim) {
    // 基线按原自由模式的势力编号记录结果，使纯编号迁移不改变摘要。
    const auto baselineFactionId = [](int id) {
        if (id == lw::kNeutralFaction) return id;
        if (id == lw::kCampaignPlayerFaction) return -1;
        return id - 1;
    };
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    const auto& map = sim.map();
    for (int idx = 0; idx < map.cellCount(); ++idx)
        oss << baselineFactionId(map.atIndex(idx).belongi) << ',';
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
            oss << static_cast<int>(u.type) << ',' << baselineFactionId(f.value) << ','
                << p.x << ',' << p.y << ',' << v.angle << ',' << sp.value << ';';
        }
    }
    // 建筑系统 §9：追加建筑段（cell,type,owner,facing；**朝向必须计入**）。
    // **建筑数为 0 时不追加该段**（输出逐字节不变）→ "AI 全关"阶段基线期望值无需改动。
    if (map.buildingCount() > 0) {
        oss << "B;";
        for (const lw::Building& b : map.buildings()) {
            if (b.id < 0) continue;  // 墓碑（id 不回收策略）
            oss << b.cellIndex << ',' << static_cast<int>(b.type) << ','
                << baselineFactionId(b.ownerId) << ',' << b.facingRad << ';';
        }
    }
    return lw::fnv1a64(oss.str());
}

// 只记录生成地图的语义，不包含 JSON 格式版本、缩进或生成配置字段。
inline std::uint64_t mapBaselineHash(const lw::MapDefinition& definition) {
    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << std::setprecision(std::numeric_limits<double>::max_digits10);
    oss << lw::tilingName(definition.tiling) << ',' << definition.cols << ',' << definition.rows;
    oss << ";T;";
    for (const auto terrain : definition.terrain) oss << lw::terrainCode(terrain);
    oss << ";C;";
    for (const auto& city : definition.cities)
        oss << city.baseIndex << ',' << city.level << ',' << city.shapeVariant << ';';
    oss << "M;";
    for (const int mark : definition.cityMarks) oss << mark << ',';
    oss << ";R;";
    for (const auto& river : definition.rivers) oss << river.cell << ',' << river.edge << ';';
    return lw::fnv1a64(oss.str());
}

struct BaselineResult {
    std::uint64_t mapHash = 0;
    std::uint64_t stateHash = 0;
    std::size_t swampCells = 0;
    std::size_t riverEdges = 0;
};

// 固定场景：种子 42、120×120、陆地 0.5、山 0.1、城 0.015、河 0.005、沼泽 0.08、
// 强制海岸、默认 AI、2500 tick。配置读取当前 data/，河/沼密度参数只供对照测试使用。
inline lw::MapGenParams baselineParams(const lw::Config& cfg, lw::TilingType tiling,
                                      double riverDensity = 0.005, double swampDensity = 0.08) {
    return {120, 120, 0.5, 0.1, 0.015, riverDensity, swampDensity,
            /*forceCoast=*/true, tiling, cfg.map.forceCoastRangeMultiplier,
            cfg.map.forceCoastStrengthMultiplier};
}

inline std::uint64_t runBaselineSimulation(lw::Config cfg, lw::MapDefinition definition, int ticks) {
    cfg.map.width = definition.cols;
    cfg.map.height = definition.rows;
    cfg.map.tiling = lw::tilingName(definition.tiling);
    lw::Simulation sim(cfg, 42, 42);
    sim.setMapDefinition(std::move(definition));
    if (!sim.init()) {
        ADD_FAILURE() << "baseline simulation initialization failed: " << cfg.map.tiling;
        return 0;
    }
    for (int i = 0; i < ticks; ++i) sim.tick();
    return semanticBaselineHash(sim);
}

inline BaselineResult runRandomBaseline(lw::TilingType tiling, int ticks = 2500,
                                        double riverDensity = 0.005, double swampDensity = 0.08) {
    lw::Config cfg = loadCfg();
    cfg.map.tiling = lw::tilingName(tiling);
    const auto gp = baselineParams(cfg, tiling, riverDensity, swampDensity);
    lw::MapDefinition definition;
    if (!lw::MapGenerator::generate(42, gp, definition, cfg.city, cfg.river.gen, cfg.map)) {
        ADD_FAILURE() << "baseline generation failed: " << lw::tilingName(tiling);
        return {};
    }
    BaselineResult result;
    result.mapHash = mapBaselineHash(definition);
    result.swampCells = static_cast<std::size_t>(std::count(
        definition.terrain.begin(), definition.terrain.end(), lw::MapTerrain::Swamp));
    result.riverEdges = definition.rivers.size();
    if (swampDensity > 0.0) {
        EXPECT_GT(result.swampCells, 0u) << lw::tilingName(tiling);
    }
    if (riverDensity > 0.0) {
        EXPECT_GT(result.riverEdges, 0u) << lw::tilingName(tiling);
    }
    result.stateHash = runBaselineSimulation(std::move(cfg), std::move(definition), ticks);
    return result;
}

}  // namespace lwtest
