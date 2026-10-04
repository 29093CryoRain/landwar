#include "editor/RiverTrunkSolver.h"

#include <algorithm>
#include <cstddef>

namespace lw::editor {

namespace {

using Clock = std::chrono::steady_clock;

struct BfsTree {
    std::vector<int> dist;         // -1 = 不可达
    std::vector<int> parentEdge;   // -1 = 根
    std::vector<int> parentVertex; // -1 = 根
};

// 分量内、以 source 为根的 BFS。
BfsTree bfsFrom(const RiverTrunkGraph& graph, const RiverTrunkComponents& components,
                int componentId, int source) {
    BfsTree tree;
    tree.dist.assign(static_cast<std::size_t>(graph.vertexCount), -1);
    tree.parentEdge.assign(static_cast<std::size_t>(graph.vertexCount), -1);
    tree.parentVertex.assign(static_cast<std::size_t>(graph.vertexCount), -1);
    std::vector<int> queue{source};
    tree.dist[static_cast<std::size_t>(source)] = 0;
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const int u = queue[head];
        for (const int edge : graph.adjacency[static_cast<std::size_t>(u)]) {
            const auto& e = graph.edges[static_cast<std::size_t>(edge)];
            const int v = e.first == u ? e.second : e.first;
            if (components.componentOf[static_cast<std::size_t>(v)] != componentId ||
                tree.dist[static_cast<std::size_t>(v)] >= 0)
                continue;
            tree.dist[static_cast<std::size_t>(v)] =
                tree.dist[static_cast<std::size_t>(u)] + 1;
            tree.parentEdge[static_cast<std::size_t>(v)] = edge;
            tree.parentVertex[static_cast<std::size_t>(v)] = u;
            queue.push_back(v);
        }
    }
    return tree;
}

// 由 BFS 树重建 from → to 的边序列。
std::vector<int> pathBetween(const BfsTree& tree, int from, int to) {
    std::vector<int> path;
    for (int v = to; v != from; v = tree.parentVertex[static_cast<std::size_t>(v)]) {
        const int edge = tree.parentEdge[static_cast<std::size_t>(v)];
        if (edge < 0) return {};  // 防御：BFS 树里不该断
        path.push_back(edge);
    }
    std::reverse(path.begin(), path.end());
    return path;
}

// 两次 BFS 求一条"长路径"，O(n+m)；在树上就是精确的直径。作为兜底的保底解（限时后也必有解）。
std::vector<int> twoSweepPath(const RiverTrunkGraph& graph, const RiverTrunkComponents& components,
                              int componentId, int startVertex) {
    const BfsTree first = bfsFrom(graph, components, componentId, startVertex);
    int a = startVertex;
    for (int v = 0; v < graph.vertexCount; ++v) {
        if (components.componentOf[static_cast<std::size_t>(v)] != componentId) continue;
        if (first.dist[static_cast<std::size_t>(v)] > first.dist[static_cast<std::size_t>(a)]) a = v;
    }
    const BfsTree second = bfsFrom(graph, components, componentId, a);
    int b = a;
    for (int v = 0; v < graph.vertexCount; ++v) {
        if (components.componentOf[static_cast<std::size_t>(v)] != componentId) continue;
        if (second.dist[static_cast<std::size_t>(v)] > second.dist[static_cast<std::size_t>(b)])
            b = v;
    }
    return pathBetween(second, a, b);
}

// "最短距离最大点对"（图直径点对）之间的最短路——多项式。平局取最小顶点下标，结果确定。
// 时间用尽就返回已找到的最好点对（可能为空），调用方另有保底解。
std::vector<int> farthestPairPath(const RiverTrunkGraph& graph,
                                  const RiverTrunkComponents& components, int componentId,
                                  Clock::time_point deadline) {
    int bestA = -1;
    int bestB = -1;
    int bestDistance = -1;
    for (int s = 0; s < graph.vertexCount; ++s) {
        if (components.componentOf[static_cast<std::size_t>(s)] != componentId) continue;
        if (Clock::now() >= deadline) break;
        const BfsTree tree = bfsFrom(graph, components, componentId, s);
        for (int t = s + 1; t < graph.vertexCount; ++t) {
            if (components.componentOf[static_cast<std::size_t>(t)] != componentId) continue;
            const int distance = tree.dist[static_cast<std::size_t>(t)];
            if (distance < 0 || distance <= bestDistance) continue;
            bestDistance = distance;
            bestA = s;
            bestB = t;
        }
    }
    if (bestA < 0) return {};
    return pathBetween(bfsFrom(graph, components, componentId, bestA), bestA, bestB);
}

// 纯环：从最小顶点出发绕一圈 → "整环去掉一条边"，即环上的最长简单路径。
std::vector<int> cyclePath(const RiverTrunkGraph& graph, const std::vector<int>& vertices) {
    std::vector<char> visited(static_cast<std::size_t>(graph.vertexCount), 0);
    std::vector<int> path;
    int current = vertices.front();
    visited[static_cast<std::size_t>(current)] = 1;
    while (true) {
        int nextEdge = -1;
        int nextVertex = -1;
        for (const int edge : graph.adjacency[static_cast<std::size_t>(current)]) {
            const auto& e = graph.edges[static_cast<std::size_t>(edge)];
            const int v = e.first == current ? e.second : e.first;
            if (visited[static_cast<std::size_t>(v)]) continue;
            nextEdge = edge;
            nextVertex = v;
            break;
        }
        if (nextEdge < 0) break;  // 绕回起点
        path.push_back(nextEdge);
        visited[static_cast<std::size_t>(nextVertex)] = 1;
        current = nextVertex;
    }
    return path;
}

// 限时分支限界：在分量内穷举起点与扩展，剪枝用的上界是
// "当前长度 + 分量内未访问顶点数"（之后每走一条边至少访问一个新顶点，故不越界）。
struct BoundedSearch {
    const RiverTrunkGraph& graph;
    Clock::time_point deadline;
    std::vector<char> visited;
    std::vector<int> path;
    std::vector<int> best;
    int unvisited = 0;
    long long expansions = 0;
    bool aborted = false;

    void dfs(int u) {
        if (path.size() > best.size()) best = path;
        if (aborted) return;
        if (path.size() + static_cast<std::size_t>(unvisited) <= best.size()) return;
        if ((++expansions & 255) == 0 && Clock::now() >= deadline) {
            aborted = true;
            return;
        }
        for (const int edge : graph.adjacency[static_cast<std::size_t>(u)]) {
            const auto& e = graph.edges[static_cast<std::size_t>(edge)];
            const int v = e.first == u ? e.second : e.first;
            if (visited[static_cast<std::size_t>(v)]) continue;
            visited[static_cast<std::size_t>(v)] = 1;
            --unvisited;
            path.push_back(edge);
            dfs(v);
            path.pop_back();
            ++unvisited;
            visited[static_cast<std::size_t>(v)] = 0;
            if (aborted) return;
        }
    }
};

}  // namespace

RiverTrunkGraph buildRiverTrunkGraph(int vertexCount, std::vector<std::pair<int, int>> edges) {
    RiverTrunkGraph graph;
    graph.vertexCount = std::max(0, vertexCount);
    graph.edges = std::move(edges);
    graph.adjacency.assign(static_cast<std::size_t>(graph.vertexCount), {});
    for (std::size_t edge = 0; edge < graph.edges.size(); ++edge) {
        const auto& e = graph.edges[edge];
        if (e.first < 0 || e.first >= graph.vertexCount || e.second < 0 ||
            e.second >= graph.vertexCount)
            continue;
        graph.adjacency[static_cast<std::size_t>(e.first)].push_back(static_cast<int>(edge));
        if (e.second != e.first)
            graph.adjacency[static_cast<std::size_t>(e.second)].push_back(static_cast<int>(edge));
    }
    return graph;
}

RiverTrunkComponents findRiverTrunkComponents(const RiverTrunkGraph& graph) {
    RiverTrunkComponents result;
    result.componentOf.assign(static_cast<std::size_t>(graph.vertexCount), -1);
    for (int start = 0; start < graph.vertexCount; ++start) {
        if (result.componentOf[static_cast<std::size_t>(start)] >= 0) continue;
        if (graph.adjacency[static_cast<std::size_t>(start)].empty()) continue;  // 无边顶点不成分量
        const int id = result.count++;
        std::vector<int> queue{start};
        result.componentOf[static_cast<std::size_t>(start)] = id;
        std::vector<int> edges;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const int u = queue[head];
            for (const int edge : graph.adjacency[static_cast<std::size_t>(u)]) {
                edges.push_back(edge);
                const auto& e = graph.edges[static_cast<std::size_t>(edge)];
                const int v = e.first == u ? e.second : e.first;
                if (result.componentOf[static_cast<std::size_t>(v)] < 0) {
                    result.componentOf[static_cast<std::size_t>(v)] = id;
                    queue.push_back(v);
                }
            }
        }
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        result.componentEdges.push_back(std::move(edges));
    }
    return result;
}

RiverTrunkResult solveRiverTrunkComponent(const RiverTrunkGraph& graph,
                                          const RiverTrunkComponents& components, int componentId,
                                          Clock::time_point deadline) {
    RiverTrunkResult result;
    if (componentId < 0 || componentId >= components.count) return result;
    if (components.componentEdges[static_cast<std::size_t>(componentId)].empty()) return result;

    std::vector<int> vertices;
    int maxDegree = 0;
    for (int v = 0; v < graph.vertexCount; ++v) {
        if (components.componentOf[static_cast<std::size_t>(v)] != componentId) continue;
        vertices.push_back(v);
        const int degree = static_cast<int>(graph.adjacency[static_cast<std::size_t>(v)].size());
        maxDegree = std::max(maxDegree, degree);
    }
    const std::size_t n = vertices.size();
    const std::size_t m = components.componentEdges[static_cast<std::size_t>(componentId)].size();

    // 兜底解：先算一次 O(n+m) 的两次 BFS 长路径（限时用尽时也一定有解），树直接就是精确解；
    // 环状图再取"最短距离最大点对之间的最短路"与它中更长的那个作为分支限界的初始解。
    result.edgeIndices = twoSweepPath(graph, components, componentId, vertices.front());
    if (m == n - 1) return result;  // 树（含纯链）：两次 BFS 即最长简单路径
    if (maxDegree <= 2) {           // 连通、非树、度数 ≤ 2 → 纯环
        result.edgeIndices = cyclePath(graph, vertices);
        return result;
    }
    const std::vector<int> farthest =
        farthestPairPath(graph, components, componentId, deadline);
    if (farthest.size() > result.edgeIndices.size()) result.edgeIndices = farthest;

    BoundedSearch search{.graph = graph,
                         .deadline = deadline,
                         .visited = {},
                         .path = {},
                         .best = result.edgeIndices,
                         .unvisited = 0,
                         .expansions = 0,
                         .aborted = false};
    search.visited.assign(static_cast<std::size_t>(graph.vertexCount), 0);
    for (const int start : vertices) {
        if (Clock::now() >= deadline) {
            search.aborted = true;
            break;
        }
        search.visited[static_cast<std::size_t>(start)] = 1;
        search.unvisited = static_cast<int>(n) - 1;
        search.dfs(start);
        search.visited[static_cast<std::size_t>(start)] = 0;
        if (search.aborted) break;
    }
    result.timedOut = search.aborted;
    result.edgeIndices = std::move(search.best);
    return result;
}

}  // namespace lw::editor
