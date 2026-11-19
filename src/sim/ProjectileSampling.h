#pragma once

#include "sim/ProjectileTraversal.h"
#include "sim/SimulationSampling.h"
#include "sim/SpatialHash.h"
#include "world/Faction.h"

namespace lw {

// 传入与 registry 当前实体位置匹配的空间索引，同一批采样可复用该索引。
struct ProjectileTargets {
    const entt::registry& registry;
    const SpatialHash& spatialHash;
    const std::vector<Faction>& factions;
    double maxArmyRadius;

    entt::entity findHit(double x, double y, int factionId, double radius) const;
};

struct ProjectileSampleInput {
    double x;
    double y;
    double angle;
    double speed;
    double lifespanTicks;
    int factionId;
    double radius;
};

struct ProjectileSampleState {
    double x;
    double y;
    double remainingLifespan;
    ProjectileTraversalResult::Stop stop = ProjectileTraversalResult::Stop::Completed;
    entt::entity hit = entt::null;
};

// visitCell 按路径顺序接收起始格及后续进入的格，留在同一格的连续 tick 只报告一次。
// targets 为空时仅考虑地图交互。传入 targets 后按当前位置预测命中，所有目标保持静止。
// 用完 maxTicks 时 stop 为 Completed，坐标和寿命可用于继续采样。
template <typename VisitCell>
SimulationSample<ProjectileSampleState> sampleProjectile(
    const Map& map, const Config& cfg, const ProjectileSampleInput& input,
    std::uint64_t maxTicks, VisitCell&& visitCell, const ProjectileTargets* targets = nullptr) {
    int lastVisited = -1;
    return sampleSimulation(ProjectileSampleState{input.x, input.y, input.lifespanTicks}, maxTicks,
                            [&](ProjectileSampleState& state, std::uint64_t) {
        const auto checkHit = [&](double x, double y) {
            if (targets) state.hit = targets->findHit(x, y, input.factionId, input.radius);
            return state.hit == entt::null;
        };
        const auto onEnter = [&](int cell) {
            if (cell != lastVisited) {
                visitCell(cell);
                lastVisited = cell;
            }
            return checkHit(state.x, state.y);
        };
        const auto result = traverseProjectile(map, cfg, state.x, state.y, input.angle, input.speed,
                                               state.remainingLifespan, onEnter, checkHit);
        state.remainingLifespan = result.remainingLifespan;
        state.stop = result.stop;
        return result.stop == ProjectileTraversalResult::Stop::Completed;
    });
}

}  // namespace lw
