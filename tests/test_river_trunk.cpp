#include <gtest/gtest.h>

#include <chrono>
#include <vector>

#include "editor/RiverTrunkSolver.h"

namespace {

using lw::editor::buildRiverTrunkGraph;
using lw::editor::findRiverTrunkComponents;
using lw::editor::RiverTrunkComponents;
using lw::editor::RiverTrunkGraph;
using lw::editor::RiverTrunkResult;
using lw::editor::solveRiverTrunkComponent;

using Clock = std::chrono::steady_clock;

RiverTrunkResult solve(const RiverTrunkGraph& graph, const RiverTrunkComponents& components,
                       int componentId, int limitMs = 10000) {
    return solveRiverTrunkComponent(graph, components, componentId,
                                    Clock::now() + std::chrono::milliseconds(limitMs));
}

// 路径合法性：边依次首尾相接、不重复经过顶点（首边的起点由第二条边定出来）。
void expectSimplePath(const RiverTrunkGraph& graph, const std::vector<int>& path) {
    ASSERT_FALSE(path.empty());
    for (const int edge : path) {
        ASSERT_GE(edge, 0);
        ASSERT_LT(edge, static_cast<int>(graph.edges.size()));
    }
    int entry = graph.edges[path[0]].first;
    if (path.size() >= 2) {
        // 第一条边与第二条边的公共端点是"关节"；起点取第一条边的另一端。
        const auto& first = graph.edges[path[0]];
        const auto& second = graph.edges[path[1]];
        const bool firstIsJoint = second.first == first.first || second.second == first.first;
        const bool secondIsJoint = second.first == first.second || second.second == first.second;
        ASSERT_TRUE(firstIsJoint || secondIsJoint)
            << "边 " << path[0] << " 与边 " << path[1] << " 不相接";
        ASSERT_FALSE(firstIsJoint && secondIsJoint)
            << "边 " << path[0] << " 与边 " << path[1] << " 端点重合";
        entry = firstIsJoint ? first.second : first.first;
    }
    std::vector<int> vertices{entry};
    for (const int edge : path) {
        const auto& e = graph.edges[static_cast<std::size_t>(edge)];
        ASSERT_TRUE(e.first == entry || e.second == entry) << "边 " << edge << " 与上一条边不相接";
        const int exit = e.first == entry ? e.second : e.first;
        for (const int seen : vertices) ASSERT_NE(seen, exit) << "路径重复经过顶点 " << exit;
        vertices.push_back(exit);
        entry = exit;
    }
}

// 树：直径即最长简单路径（无需分支限界）。
TEST(RiverTrunkSolver, TreeDiameterIsLongestPath) {
    // 0-1；0-2-3；0-4-5-6 → 最长是 3-2-0-4-5-6（5 条边）。
    const RiverTrunkGraph graph =
        buildRiverTrunkGraph(7, {{0, 1}, {0, 2}, {2, 3}, {0, 4}, {4, 5}, {5, 6}});
    const RiverTrunkComponents components = findRiverTrunkComponents(graph);
    ASSERT_EQ(components.count, 1);
    const RiverTrunkResult result = solve(graph, components, 0);
    EXPECT_FALSE(result.timedOut);
    ASSERT_EQ(result.edgeIndices.size(), 5u);
    expectSimplePath(graph, result.edgeIndices);
}

// 纯环：度数全 ≤ 2，最长简单路径 = 整个环去掉一条边。
TEST(RiverTrunkSolver, CycleDropsOneEdge) {
    const RiverTrunkGraph graph = buildRiverTrunkGraph(
        6, {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 0}});
    const RiverTrunkComponents components = findRiverTrunkComponents(graph);
    ASSERT_EQ(components.count, 1);
    const RiverTrunkResult result = solve(graph, components, 0);
    EXPECT_FALSE(result.timedOut);
    ASSERT_EQ(result.edgeIndices.size(), 5u);
    expectSimplePath(graph, result.edgeIndices);
}

// 带环 + 分支：分支限界要能在限时内找到最优解。
TEST(RiverTrunkSolver, BranchAndBoundFindsOptimalOnCyclicGraph) {
    // 三角形 0-1-2-0 加尾巴 2-3：最长简单路径是 0-1-2-3（3 条边）。
    const RiverTrunkGraph graph =
        buildRiverTrunkGraph(4, {{0, 1}, {1, 2}, {2, 0}, {2, 3}});
    const RiverTrunkComponents components = findRiverTrunkComponents(graph);
    ASSERT_EQ(components.count, 1);
    const RiverTrunkResult result = solve(graph, components, 0);
    EXPECT_FALSE(result.timedOut);
    ASSERT_EQ(result.edgeIndices.size(), 3u);
    expectSimplePath(graph, result.edgeIndices);

    // 时限已过（deadline = now）→ 立刻退回"最短距离最大点对之间的最短路"：
    // 这里最远点对是 (0,3) 或 (1,3)，最短路 0-2-3（2 条边），比最优解短。
    const RiverTrunkResult fallback = solve(graph, components, 0, 0);
    EXPECT_TRUE(fallback.timedOut);
    ASSERT_EQ(fallback.edgeIndices.size(), 2u);
    expectSimplePath(graph, fallback.edgeIndices);
}

TEST(RiverTrunkSolver, FindsConnectedComponents) {
    const RiverTrunkGraph graph = buildRiverTrunkGraph(6, {{0, 1}, {2, 3}, {3, 4}});
    const RiverTrunkComponents components = findRiverTrunkComponents(graph);
    EXPECT_EQ(components.count, 2);
    ASSERT_EQ(components.componentEdges.size(), 2u);
    EXPECT_EQ(components.componentEdges[0].size(), 1u);
    EXPECT_EQ(components.componentEdges[1].size(), 2u);
    EXPECT_EQ(components.componentOf[5], -1);  // 无边顶点不成分量
}

}  // namespace
