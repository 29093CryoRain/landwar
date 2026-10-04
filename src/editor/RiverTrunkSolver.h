#pragma once

#include <chrono>
#include <utility>
#include <vector>

namespace lw::editor {

// ---- 单主干河流求解（2026-09-29 重做）----
// 一段鼠标按下采样出的河边集，通常是一个"边数略大于点数-1"的图：一条主干加若干分支。
// 用户实际想画的，是这张图里的**最长简单路径**。该问题是 NP-hard，所以这里做成纯图算法
// （不依赖地图/密铺，可无头测试）：树 / 纯链 / 纯环直接精确求解，其余跑限时分支限界，
// 超时就用多项式可解的"最短距离最大点对之间的最短路"兜底。
struct RiverTrunkGraph {
    int vertexCount = 0;
    std::vector<std::pair<int, int>> edges;   // 无向边；不应有自环
    std::vector<std::vector<int>> adjacency;  // 顶点 → 关联边下标
};

// 由顶点数与无向边建出邻接表。
RiverTrunkGraph buildRiverTrunkGraph(int vertexCount, std::vector<std::pair<int, int>> edges);

// 连通分量：顶点 → 分量号（无边的顶点为 -1，分量按最小顶点下标升序编号）；分量 → 边下标。
struct RiverTrunkComponents {
    int count = 0;
    std::vector<int> componentOf;
    std::vector<std::vector<int>> componentEdges;
};
RiverTrunkComponents findRiverTrunkComponents(const RiverTrunkGraph& graph);

// 求解结果：edgeIndices 是路径**依次经过**的边下标。
struct RiverTrunkResult {
    std::vector<int> edgeIndices;
    // true = 限时内没搜完，退回了多项式兜底路径（"最短距离最大点对之间的最短路"与两次 BFS
    // 长路径中更长的一个；分支限界期间找到更长的解时也取那个）。
    bool timedOut = false;
};

// 求一个连通分量的最长简单路径。deadline 是整次结算共用的时限，必须是 steady_clock 的时间点。
RiverTrunkResult solveRiverTrunkComponent(const RiverTrunkGraph& graph,
                                          const RiverTrunkComponents& components,
                                          int componentId,
                                          std::chrono::steady_clock::time_point deadline);

}  // namespace lw::editor
