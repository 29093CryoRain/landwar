// MapGenerator.cpp — 连续海拔/山脊场 → 海陆 → 山 → 河 → 沼泽 → 城市。
// 各随机阶段使用独立子流；噪声与山地参数来自 map.noiseGen / map.mountainGen。
#include "world/MapGenerator.h"
#include "world/RiverGenerator.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/Random.h"
#include "core/Hash.h"
#include "core/Paths.h"
#include "world/Map.h"
#include "world/tiling/Tiling.h"

namespace lw {
namespace {

constexpr std::uint32_t kStageNoise = 0x0001u;
constexpr std::uint32_t kStageRiver = 0x0002u;
constexpr std::uint32_t kStageCity = 0x0003u;
constexpr std::uint32_t kStageSwamp = 0x0004u;

// 连续噪声场中心差分的基准步长（噪声坐标单位）。
constexpr double kGradientBaseStep = 1.0 / 64.0;

// 河流生成用的中心差分步长：步长越大 → 采样面积越大 → 梯度越平滑（只在河流生成里生效）。
// gradientSmoothScale 已在 Config::validate 保证 > 0 且有限。
double riverSampleStep(const Config::River::Gen& params) {
    return kGradientBaseStep * params.gradientSmoothScale;
}

double noiseBaseCell(const TilingGeom& geometry, const Config::Map::NoiseGen& params) {
    const double span = geometry.hasSkewedPeriod()
                            ? static_cast<double>(std::max(geometry.cols, geometry.rows))
                            : std::max(geometry.worldWidth(), geometry.worldHeight());
    return span / params.featureCount;
}

// 值噪声（lattice 随机值 + 双线性 + smoothstep）。确定性：perm 由 Rng(seed) 洗牌生成。
class ValueNoise2D {
public:
    ValueNoise2D(Rng& rng, const Config::Map::NoiseGen& params) : params_(params) {
        std::array<unsigned char, 256> p{};
        for (int i = 0; i < 256; ++i) p[static_cast<size_t>(i)] = static_cast<unsigned char>(i);
        for (int i = 255; i > 0; --i) {  // Fisher-Yates（用注入 rng，确定性）
            const int j = rng.get(i);    // [0, i]
            std::swap(p[static_cast<size_t>(i)], p[static_cast<size_t>(j)]);
        }
        perm_ = p;
    }

    // 格点随机值 ∈ [0,1)（坐标哈希两次查表）。
    double hash(int ix, int iy) const {
        const unsigned a = perm_[static_cast<unsigned>(ix) & 255u];
        const unsigned b = perm_[(a + static_cast<unsigned>(iy)) & 255u];
        return static_cast<double>(b) / 255.0;
    }

    // fBm：默认 2 octave（lacunarity 2、gain 0.5），归一化到 [0,1]。
    // 2026-09-24 修"异种密铺碎格"：3 octave 时最细波长 = baseCell/4 ≈ 5 U，与异种密铺
    // 最大格（1.9~3.5 U）同量级 —— 阈值等值线曲率半径 λ/2π ≈ 0.83 U ≈ 最小格尺寸，
    // 海岸线能在单格内绕出小圈（实测 arch_31212 孤岛 19 个）；改为 2 octave 后最细波长
    // = baseCell/2 ≈ 10 U（≈3~5 倍最大格），配合"梯度取自场"与"边缘衰减取自位置"，
    // 实测孤岛 19→1、孤山 138→28（全 17 密铺 × 多种子）。
    double fbm(double x, double y) const {
        double sum = 0.0, amp = 1.0, norm = 0.0;
        for (int o = 0; o < params_.octaves; ++o) {
            sum += amp * at(x, y);
            norm += amp;
            x *= params_.lacunarity;
            y *= params_.lacunarity;
            amp *= params_.gain;
        }
        return sum / norm;
    }

    // 山脊噪声（ridged multifractal）：每 octave 取 1-|2n-1| 再平方 → 在 n=0.5 处形成锐利"脊线"，
    // 多 octave 叠加 → 蜿蜒的山脉，而不是平滑块状。**2 octave**：最细脊线波长 = baseCell/2
    // ≈ 3~5 格（与基准场同尺度）—— 若用 3 octave，最细脊线只有约一格宽，会在异种密铺的小格上
    // 退化成碎点（这正是 2026-09-24 那次"碎格"问题的成因）。
    double ridgeFbm(double x, double y) const {
        double sum = 0.0, amp = 1.0, norm = 0.0;
        for (int o = 0; o < params_.octaves; ++o) {
            const double n = at(x, y);
            double r = 1.0 - std::abs(2.0 * n - 1.0);
            r *= r;
            sum += amp * r;
            norm += amp;
            x *= params_.lacunarity;
            y *= params_.lacunarity;
            amp *= params_.gain;
        }
        return sum / norm;
    }

    // 解析梯度（固定步长中心差分）：与网格无关，故不受格型/格面积影响。
    // 步长取 baseCell/64 ≪ 最细 octave 的格点间距（baseCell/4），无混叠。
    void gradient(double x, double y, double h, double& gx, double& gy) const {
        gx = (fbm(x + h, y) - fbm(x - h, y)) / (2.0 * h);
        gy = (fbm(x, y + h) - fbm(x, y - h)) / (2.0 * h);
    }

    // 单 octave 值噪声采样（供外部拼单 octave 场，如 crease 脊线场）。
    double at(double x, double y) const {
        const int x0 = static_cast<int>(std::floor(x));
        const int y0 = static_cast<int>(std::floor(y));
        const double fx = fade(x - x0);
        const double fy = fade(y - y0);
        const double v00 = hash(x0, y0), v10 = hash(x0 + 1, y0);
        const double v01 = hash(x0, y0 + 1), v11 = hash(x0 + 1, y0 + 1);
        const double a = v00 + fx * (v10 - v00);
        const double b = v01 + fx * (v11 - v01);
        return a + fy * (b - a);
    }

private:
    static double fade(double t) { return t * t * (3.0 - 2.0 * t); }

    Config::Map::NoiseGen params_;
    std::array<unsigned char, 256> perm_{};
};

bool hasOutsidePointNeighbor(const TilingGeom& g, int index) {
    for (int k = 0; k < g.pointNeighborCount(index); ++k)
        if (g.pointNeighbor(index, k) < 0) return true;
    return false;
}

// 强制海岸的第二部分：降低靠近真实地图边界的海拔，使海岸从边缘向内自然形成。
void applyCoastElevationFalloff(std::vector<double>& height, bool forceCoast,
                                const TilingGeom& geometry, double rangeMultiplier,
                                double strengthMultiplier) {
    constexpr double kBaseEdgeBand = 3.0;
    constexpr double kBaseEdgeStrength = 0.5;
    const double edgeBand = kBaseEdgeBand * rangeMultiplier;
    const double edgeStrength = kBaseEdgeStrength * strengthMultiplier;
    if (!forceCoast || edgeBand <= 0.0 || edgeStrength <= 0.0) return;

    for (size_t index = 0; index < height.size(); ++index) {
        const double distance = geometry.centerBoundaryDistance(static_cast<int>(index));
        if (distance >= edgeBand) continue;

        const double u = 1.0 - distance / edgeBand;
        const double smooth = u * u * (3.0 - 2.0 * u);
        height[index] = std::max(0.0, height[index] - edgeStrength * smooth);
    }
}

}  // namespace

// 前向声明（generate 分派用；实现见文件后部）。
static bool generateTiled(MapDefinition& out, std::uint32_t seed, const MapGenParams& p,
                          const Config::City& cityConfig, const Config::River::Gen& riverGen,
                          const Config::Map& mapConfig);

static bool finishDefinition(MapDefinition& out, const MapGenParams& p,
                             const Config::City& cityConfig, const Config::Map& mapConfig,
                             const std::vector<bool>& land, const std::vector<bool>& mountain,
                             const std::vector<bool>& swamp, const std::vector<MapEdgeRef>& rivers,
                             Rng& cityRng) {
    out.cols = p.width;
    out.rows = p.height;
    out.tiling = p.tiling;
    out.terrain.resize(land.size());
    for (size_t i = 0; i < land.size(); ++i)
        out.terrain[i] = !land[i] ? MapTerrain::Sea
                         : mountain[i] ? MapTerrain::Mountain
                         : swamp[i]    ? MapTerrain::Swamp
                                       : MapTerrain::Land;

    Map map;
    map.configureCanonical(p.tiling, p.width, p.height);
    map.setCityConfig(cityConfig);
    for (int idx = 0; idx < map.cellCount(); ++idx)
        map.atIndex(idx).terrain = out.terrain[static_cast<size_t>(idx)];
    out.rivers = rivers;  // 河（§9.2）：只序列化边，顶点由边导出
    // 城市落点按锚点地形权重（map.cityTerrainWeight）；目标座数只由 cityDensity × 陆地格数决定。
    map.populateRandomCities(cityRng, p.cityDensity, mapConfig);
    out.cities.reserve(map.cityCount());
    for (const City& city : map.cities())
        out.cities.push_back({city.level, city.baseIndex, city.shapeVariant});
    return out.validate();
}

// ---- 沼泽生成（地形系统 §5.2/§5.3）----
// 距离一律用格心到线段的世界单位欧氏距离（不用 BFS 格数）。
struct ElevationSegment {
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
};

double pointSegmentDistance(double px, double py, double x0, double y0, double x1, double y1) {
    const double dx = x1 - x0, dy = y1 - y0;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 1e-18) return std::hypot(px - x0, py - y0);
    const double t = std::clamp(((px - x0) * dx + (py - y0) * dy) / len2, 0.0, 1.0);
    return std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
}

// 静态线段 AABB 树：仍求精确欧氏最近距离，避免每格扫描完整河网/海岸/山界。
class SegmentDistanceIndex {
public:
    explicit SegmentDistanceIndex(std::vector<ElevationSegment> segments)
        : segments_(std::move(segments)) {
        nodes_.reserve(segments_.size() * 2);
        if (!segments_.empty()) build(0, segments_.size());
    }

    double distance(double x, double y) const {
        double best = std::numeric_limits<double>::infinity();
        if (!nodes_.empty()) search(0, x, y, best);
        return best;
    }

private:
    struct Node {
        double minX, minY, maxX, maxY;
        std::size_t begin, end;
        int left = -1, right = -1;
    };
    std::vector<ElevationSegment> segments_;
    std::vector<Node> nodes_;

    int build(std::size_t begin, std::size_t end) {
        const auto& first = segments_[begin];
        Node node{std::min(first.x0, first.x1), std::min(first.y0, first.y1),
                  std::max(first.x0, first.x1), std::max(first.y0, first.y1), begin, end};
        for (std::size_t i = begin + 1; i < end; ++i) {
            const auto& s = segments_[i];
            node.minX = std::min({node.minX, s.x0, s.x1});
            node.minY = std::min({node.minY, s.y0, s.y1});
            node.maxX = std::max({node.maxX, s.x0, s.x1});
            node.maxY = std::max({node.maxY, s.y0, s.y1});
        }
        const int index = static_cast<int>(nodes_.size());
        nodes_.push_back(node);
        if (end - begin > 8) {
            const std::size_t middle = begin + (end - begin) / 2;
            const bool splitX = node.maxX - node.minX >= node.maxY - node.minY;
            std::nth_element(segments_.begin() + begin, segments_.begin() + middle,
                             segments_.begin() + end, [splitX](const auto& a, const auto& b) {
                return splitX ? a.x0 + a.x1 < b.x0 + b.x1 : a.y0 + a.y1 < b.y0 + b.y1;
            });
            const int left = build(begin, middle);
            const int right = build(middle, end);
            nodes_[static_cast<std::size_t>(index)].left = left;
            nodes_[static_cast<std::size_t>(index)].right = right;
        }
        return index;
    }

    static double lowerBound(const Node& node, double x, double y) {
        return std::hypot(std::max({node.minX - x, 0.0, x - node.maxX}),
                          std::max({node.minY - y, 0.0, y - node.maxY}));
    }

    void search(int index, double x, double y, double& best) const {
        const auto& node = nodes_[static_cast<std::size_t>(index)];
        if (lowerBound(node, x, y) > best) return;
        if (node.left < 0) {
            for (std::size_t i = node.begin; i < node.end; ++i) {
                const auto& s = segments_[i];
                best = std::min(best, pointSegmentDistance(x, y, s.x0, s.y0, s.x1, s.y1));
            }
            return;
        }
        int first = node.left, second = node.right;
        if (lowerBound(nodes_[static_cast<std::size_t>(second)], x, y)
            < lowerBound(nodes_[static_cast<std::size_t>(first)], x, y)) std::swap(first, second);
        search(first, x, y, best);
        search(second, x, y, best);
    }
};

std::vector<ElevationSegment> riverSegments(const TilingGeom& geometry,
                                            const std::vector<MapEdgeRef>& rivers) {
    std::vector<ElevationSegment> out;
    out.reserve(rivers.size());
    for (const MapEdgeRef& ref : rivers) {
        ElevationSegment segment;
        if (geometry.cellEdge(ref.cell, ref.edge, segment.x0, segment.y0, segment.x1, segment.y1))
            out.push_back(segment);
    }
    return out;
}

// 掩码内外的交界线段，供海岸与山地边界共用；不包含界外边，每条几何边只取一次。
std::vector<ElevationSegment> boundarySegments(const TilingGeom& geometry,
                                               const std::vector<bool>& mask) {
    std::vector<ElevationSegment> out;
    std::unordered_set<std::uint64_t> seen;
    for (int idx = 0; idx < geometry.cellCount(); ++idx) {
        const int n = geometry.neighborCount(idx);
        for (int k = 0; k < n; ++k) {
            int a = -1, b = -1;
            geometry.edgeCells(idx, k, a, b);
            if (a < 0 || b < 0) continue;
            if (mask[static_cast<size_t>(a)] == mask[static_cast<size_t>(b)]) continue;
            const std::uint64_t key = geometry.edgeKey(idx, k);
            if (key == 0 || !seen.insert(key).second) continue;
            ElevationSegment segment;
            if (geometry.cellEdge(idx, k, segment.x0, segment.y0, segment.x1, segment.y1))
                out.push_back(segment);
        }
    }
    return out;
}

std::vector<bool> generateSwampMask(const TilingGeom& geometry, const Config::Map& mapConfig,
                                    double swampDensity, double threshold,
                                    const std::vector<double>& height,
                                    const std::vector<bool>& land, const std::vector<bool>& mountain,
                                    const std::vector<MapEdgeRef>& rivers,
                                    const std::function<double(double, double)>& elevationAt,
                                    Rng& rng) {
    std::vector<bool> swamp(land.size(), false);
    if (!(swampDensity > 0.0)) return swamp;  // 密度 0：不构造湿润噪声、不取随机数
    const Config::Map::SwampGen& gen = mapConfig.swampGen;
    std::vector<int> candidates;
    candidates.reserve(land.size());
    for (int idx = 0; idx < geometry.cellCount(); ++idx)
        if (land[static_cast<size_t>(idx)] && !mountain[static_cast<size_t>(idx)])
            candidates.push_back(idx);
    if (candidates.empty()) return swamp;
    const double fraction = std::clamp(swampDensity, 0.0, 1.0);
    const auto landCount = std::count(land.begin(), land.end(), true);
    const auto swampCount = static_cast<std::size_t>(std::llround(fraction * landCount));
    if (swampCount == 0) return swamp;
    // 相邻格采样同一连续湿润场，无逐格独立骰子，也不依赖遍历顺序。
    const ValueNoise2D wetness(rng, mapConfig.noiseGen);
    const double patchSize = noiseBaseCell(geometry, mapConfig.noiseGen) * gen.patchScale;
    const SegmentDistanceIndex riverIndex(riverSegments(geometry, rivers));
    const SegmentDistanceIndex coastIndex(boundarySegments(geometry, land));
    const SegmentDistanceIndex mountainIndex(boundarySegments(geometry, mountain));
    const double weightSum =
        gen.riverWeight + gen.seaWeight + gen.lowWeight + gen.flatWeight + gen.mountainWeight;
    std::vector<double> scores(land.size(), 0.0);
    const double denom = 1.0 - threshold;
    // 连续最终高度场的世界空间坡度：中心差分（步长远小于格尺寸，包含海岸衰减）。
    constexpr double kSlopeStepU = 0.05;
    for (const int idx : candidates) {
        double cx = 0.0, cy = 0.0;
        geometry.cellCenter(idx, cx, cy);
        const double dRiver = riverIndex.distance(cx, cy);
        const double dSea = coastIndex.distance(cx, cy);
        const double riverScore =
            std::isfinite(dRiver) ? std::exp(-dRiver / gen.riverRangeU) : 0.0;
        const double seaScore = std::isfinite(dSea) ? std::exp(-dSea / gen.seaRangeU) : 0.0;
        const double dMountain = mountainIndex.distance(cx, cy);
        // 无山时最近距离为无穷大，得满分；山脚低分，随距离平滑升至 1。
        const double mountainScore = -std::expm1(-dMountain / gen.mountainRangeU);
        const double relativeHeight =
            denom > 1e-9
                ? std::clamp((height[static_cast<size_t>(idx)] - threshold) / denom, 0.0, 1.0)
                : 0.0;
        const double lowScore = 1.0 - relativeHeight;
        const double dhdx = (elevationAt(cx + kSlopeStepU, cy)
                             - elevationAt(cx - kSlopeStepU, cy))
                            / (2.0 * kSlopeStepU);
        const double dhdy = (elevationAt(cx, cy + kSlopeStepU)
                             - elevationAt(cx, cy - kSlopeStepU))
                            / (2.0 * kSlopeStepU);
        const double slope = std::hypot(dhdx, dhdy);
        const double flatScore = std::exp(-slope / gen.slopeScale);
        const double environment =
            weightSum > 0.0
                ? (gen.riverWeight * riverScore + gen.seaWeight * seaScore
                   + gen.lowWeight * lowScore + gen.flatWeight * flatScore
                   + gen.mountainWeight * mountainScore)
                      / weightSum
                : 0.0;
        double nx = cx, ny = cy;
        if (geometry.hasSkewedPeriod()) geometry.gridCenter(idx, nx, ny);
        scores[static_cast<size_t>(idx)] = wetness.fbm(nx / patchSize, ny / patchSize)
                                          + gen.environmentWeight * environment;
    }
    // 名额按全部陆地计算；山格已从候选中跳过。平分按格下标，增密保留已有沼泽。
    std::sort(candidates.begin(), candidates.end(), [&](int a, int b) {
        if (scores[static_cast<size_t>(a)] != scores[static_cast<size_t>(b)])
            return scores[static_cast<size_t>(a)] > scores[static_cast<size_t>(b)];
        return a < b;
    });
    for (std::size_t i = 0; i < swampCount && i < candidates.size(); ++i)
        swamp[static_cast<size_t>(candidates[i])] = true;
    return swamp;
}

static bool finishGeneratedTerrain(MapDefinition& out, const MapGenParams& p,
                                   const Config::City& cityConfig,
                                   const Config::River::Gen& riverGen,
                                   const Config::Map& mapConfig, const TilingGeom& geometry,
                                   std::vector<double>& height,
                                   const std::vector<double>& ridge,
                                   const std::vector<GradVec>& gradVec,
                                   const std::vector<GradVec>& riverGradVec, bool gridCoordinates,
                                   const std::function<double(double, double)>& elevationAt,
                                   Rng& riverRng, Rng& cityRng, Rng& swampRng) {
    applyCoastElevationFalloff(height, p.forceCoast, geometry, p.forceCoastRangeMultiplier,
                               p.forceCoastStrengthMultiplier);

    // ② 海/陆阈值：升序分位（seaRatio = 海占**格数**比，滑条语义不变）。
    std::vector<double> sorted = height;
    std::sort(sorted.begin(), sorted.end());
    const size_t thresholdIndex =
        std::min(static_cast<size_t>(static_cast<double>(sorted.size()) * p.seaRatio),
                 sorted.size() - 1);
    const double threshold = sorted[thresholdIndex];
    std::vector<bool> land(height.size(), false);
    for (size_t i = 0; i < land.size(); ++i) land[i] = height[i] >= threshold;
    if (p.forceCoast) {
        for (int index = 0; index < geometry.cellCount(); ++index)
            if (hasOutsidePointNeighbor(geometry, index)) land[static_cast<size_t>(index)] = false;
    }

    // 内陆格 = 陆地里"点邻无海"的格（山只能长在内陆，规格/长期思路不变）。
    std::vector<size_t> inland;
    for (int index = 0; index < geometry.cellCount(); ++index) {
        if (!land[static_cast<size_t>(index)]) continue;
        bool adjacentSea = false;
        for (int k = 0; k < geometry.pointNeighborCount(index) && !adjacentSea; ++k) {
            const int neighbor = geometry.pointNeighbor(index, k);
            adjacentSea = neighbor >= 0 && !land[static_cast<size_t>(neighbor)];
        }
        if (!adjacentSea) inland.push_back(static_cast<size_t>(index));
    }

    // ③ 山 = **高地 + 山脊**（不是"最陡的坡"）。
    // 做法（地形生成的经典路子）：先把脊线场按比例叠加到基准场得到**合成地形**
    //     H = ĥ + w · r̂        （ĥ/r̂ = 两个场各自 min-max 归一化到 [0,1]）
    // 再在内陆格里取 H 的前 mountainDensity 比例。为什么这样对：
    //   · 脊线场让高地**沿脊线蜿蜒**（山脉形状），而不是等高线细带；
    //   · 两个场是**相加**后再排序（不是各排各的再拼），所以选出来的是同一个光滑场的
    //     高值集 → 天然连成片、且落在高处（常识：山脉长在高地上）；
    //   · 特征尺度 ≥ baseCell/2 ≈ 3~5 格（两个场都只用 2 octave）→ 不会有格级碎点。
    // 说明：不用 |∇h| 排名 —— 坡度的高值集是"最陡的那条等值线"，形状必然是细带（成条），
    // 孤山是同一机制的另一面（切点附近的局部极大）。378b763 曾用 |∇h| 前 60% 顶替，
    // 2026-10-07 由用户指出"判定要符合常识"后改回地形合成口径。
    const auto normalize01 = [](const std::vector<double>& field) {
        double lo = field.empty() ? 0.0 : field.front();
        double hi = lo;
        for (double value : field) {
            lo = std::min(lo, value);
            hi = std::max(hi, value);
        }
        const double span = hi - lo;
        std::vector<double> out(field.size(), 0.0);
        if (span <= 0.0) return out;
        for (size_t i = 0; i < field.size(); ++i)
            out[i] = (field[i] - lo) / span;
        return out;
    };
    // 脊线场轻度平滑（1 环平均）：让山脊有 2~3 格宽度。不加这一步时，"合成地形"的极大值
    // 骑在 1 格宽的尖脊上，取前 K 会切出一串彼此不相邻的单格山（实测孤山占比 10%~37%）。
    // 平滑后山脊仍是"线"，但沿线有连续的格一起进选（孤山降下来，形状仍是山脉）。
    std::vector<double> ridgeSmooth = ridge;
    for (int pass = 0; pass < mapConfig.mountainGen.ridgeSmoothPasses; ++pass) {
        std::vector<double> buf = ridgeSmooth;
        for (int index = 0; index < geometry.cellCount(); ++index) {
            double sum = ridgeSmooth[static_cast<size_t>(index)];
            int count = 1;
            for (int k = 0; k < geometry.neighborCount(index); ++k) {
                const int nb = geometry.neighbor(index, k);
                if (nb < 0) continue;
                sum += ridgeSmooth[static_cast<size_t>(nb)];
                ++count;
            }
            buf[static_cast<size_t>(index)] = sum / static_cast<double>(count);
        }
        ridgeSmooth.swap(buf);
    }
    const std::vector<double> heightN = normalize01(height);
    const std::vector<double> ridgeN = normalize01(ridgeSmooth);
    std::vector<double> terrainH(height.size(), 0.0);
    for (size_t i = 0; i < terrainH.size(); ++i)
        terrainH[i] = heightN[i] + mapConfig.mountainGen.ridgeWeight * ridgeN[i];

    std::vector<size_t> orderM = inland;
    std::sort(orderM.begin(), orderM.end(), [&](size_t a, size_t b) {
        if (terrainH[a] != terrainH[b]) return terrainH[a] > terrainH[b];
        return a < b;  // 平手按格下标（确定性）
    });
    std::vector<bool> isMountain(land.size(), false);
    const size_t mountainCount =
        static_cast<size_t>(std::llround(p.mountainDensity * orderM.size()));
    for (size_t i = 0; i < mountainCount && i < orderM.size(); ++i) isMountain[orderM[i]] = true;
    // 河流系统 §9.2（R6）：**山地之后、建城之前**；各阶段用**独立子流**（kStageRiver /
    // kStageCity），故河流阶段的存在/参数变化都不再挪动城市阶段的随机数。
    // 密度 0 时不进入生成器、不消耗任何 RNG（§9.9）；此时 riverGradVec 为空 → 回退 gradVec
    //（生成器已在消耗 RNG 前早退，回退只为尺寸安全）。
    const std::vector<GradVec>& riverGrad =
        riverGradVec.size() == gradVec.size() ? riverGradVec : gradVec;
    const std::vector<MapEdgeRef> rivers =
        generateRivers(geometry, land, isMountain, riverGrad, p.riverDensity, riverGen,
                       gridCoordinates, riverRng);
    // 沼泽必须最后（城市之前），因为它用"靠河距离"与最终海陆/山地结果。
    const std::vector<bool> swamp =
        generateSwampMask(geometry, mapConfig, p.swampDensity, threshold, height, land,
                          isMountain, rivers, elevationAt, swampRng);
    return finishDefinition(out, p, cityConfig, mapConfig, land, isMountain, swamp, rivers,
                            cityRng);
}

MapGenParams normalizedParams(const MapGenParams& raw) {
    MapGenParams p = raw;
    p.width = std::clamp(p.width, 32, 200);
    p.height = std::clamp(p.height, 32, 200);
    p.seaRatio = std::clamp(p.seaRatio, 0.0, 0.90);
    p.mountainDensity = std::clamp(p.mountainDensity, 0.0, 0.9);
    p.cityDensity = std::clamp(p.cityDensity, 0.0, 0.9);
    p.riverDensity = std::clamp(p.riverDensity, 0.0, 0.9);
    p.swampDensity = std::clamp(p.swampDensity, 0.0, 1.0);
    const auto normalizeMultiplier = [](double value) {
        return std::isfinite(value) && value >= 0.0 ? value : 1.0;
    };
    p.forceCoastRangeMultiplier = normalizeMultiplier(p.forceCoastRangeMultiplier);
    p.forceCoastStrengthMultiplier = normalizeMultiplier(p.forceCoastStrengthMultiplier);
    int cols = p.width, rows = p.height;
    chooseTableDomain(static_cast<int>(p.tiling), p.width, p.height, cols, rows);
    p.width = cols;
    p.height = rows;
    return p;
}

std::string MapGenerator::defaultPath(std::uint32_t seed, const MapGenParams& p,
                                      const Config::River::Gen& riverGen,
                                      const Config::Map& mapConfig) {
    const MapGenParams n = normalizedParams(p);
    Config generationConfig;
    generationConfig.map = mapConfig;
    generationConfig.river.gen = riverGen;
    std::ostringstream key;
    key << kMapDataDir << "/gen_" << seed << "_" << tilingName(n.tiling) << "_"
        << n.width << "x" << n.height << "_sea" << std::fixed << std::setprecision(9)
         << n.seaRatio << "_mtn" << n.mountainDensity << "_city" << n.cityDensity
         << "_river" << n.riverDensity << "_swamp" << n.swampDensity
         << "_coast" << (n.forceCoast ? 1 : 0)
         << "_coastRange" << n.forceCoastRangeMultiplier
         << "_coastStrength" << n.forceCoastStrengthMultiplier
         << "_cfg" << std::hex << fnv1a64(generationConfig.toJson()) << ".landmap";
    return key.str();
}

bool MapGenerator::generate(std::uint32_t seed, const MapGenParams& raw, MapDefinition& out,
                            const Config::City& cityConfig, const Config::River::Gen& riverGen,
                            const Config::Map& mapConfig) {
    const MapGenParams p = normalizedParams(raw);
    out = MapDefinition{};
    // 全密铺统一走同一生成器（方/六/三/半正/Laves）；square 的 chooseTableDomain 是恒等映射。
    return generateTiled(out, seed, p, cityConfig, riverGen, mapConfig);
}

bool MapGenerator::generate(const std::string& path, std::uint32_t seed, const MapGenParams& raw,
                            const Config::City& cityConfig,
                            const Config::River::Gen& riverGen,
                            const Config::Map& mapConfig) {
    const std::size_t slash = path.find_last_of("/\\");
    const std::string dir =
        (slash == std::string::npos) ? std::string(".") : path.substr(0, slash);
    if (!ensureDirExists(dir)) {
        spdlog::error("map generate: cannot create dir '{}'", dir);
        return false;
    }
    MapDefinition definition;
    if (!generate(seed, raw, definition, cityConfig, riverGen, mapConfig)) return false;
    std::string error;
    if (!definition.saveToFile(path, &error)) {
        spdlog::error("MapGenerator: '{}' write failed: {}", path, error);
        return false;
    }
    return true;
}

// 地形生成（全密铺统一；方/六/三/半正/Laves 同一条路径）：海拔场按**格中心**直接采样 fbm
//（无任何平滑/平均/插值后处理；2026-08-15 用户拍板回退，先以纯净基线定位"横纹/同向三角"现象），
// 后续统一为分位数切海陆 + 内陆山 + 城权重 + 河，输出 native terrain records。
static bool generateTiled(MapDefinition& out, std::uint32_t seed, const MapGenParams& p,
                          const Config::City& cityConfig, const Config::River::Gen& riverGen,
                          const Config::Map& mapConfig) {
    const TilingGeom g{p.tiling, p.width, p.height};
    const int cellCount = g.cellCount();
    Rng noiseRng(Rng::deriveSeed(seed, kStageNoise));
    ValueNoise2D noise(noiseRng, mapConfig.noiseGen);
    Rng riverRng(Rng::deriveSeed(seed, kStageRiver));
    Rng cityRng(Rng::deriveSeed(seed, kStageCity));
    Rng swampRng(Rng::deriveSeed(seed, kStageSwamp));
    // 斜周期在周期基坐标中采样，避免世界坐标剪切噪声；gridCenter 保留块内基础格位置。
    const bool skew = g.hasSkewedPeriod();
    const double baseCell = noiseBaseCell(g, mapConfig.noiseGen);

    // ① 海拔场（skew：周期坐标中的格中心；否则：世界坐标中的格中心）。
    std::vector<double> height(static_cast<size_t>(cellCount), 0.0);
    std::vector<double> ridge(static_cast<size_t>(cellCount), 0.0);  // 山脊场（山脉形状用）
    std::vector<GradVec> gradVec(static_cast<size_t>(cellCount));
    for (int idx = 0; idx < cellCount; ++idx) {
        double gx, gy;
        if (skew)
            g.gridCenter(idx, gx, gy);
        else
            g.cellCenter(idx, gx, gy);
        height[static_cast<size_t>(idx)] = noise.fbm(gx / baseCell, gy / baseCell);
        ridge[static_cast<size_t>(idx)] = noise.ridgeFbm(gx / baseCell, gy / baseCell);
        double dx = 0.0, dy = 0.0;
        noise.gradient(gx / baseCell, gy / baseCell, kGradientBaseStep, dx, dy);
        gradVec[static_cast<size_t>(idx)] = {dx, dy};
    }
    // 河流专用梯度（二期反馈：更大采样面积；山脉仍用上面的 gradVec）。斜周期用同一格坐标帧。
    std::vector<GradVec> riverGradVec;
    if (p.riverDensity > 0.0) {
        riverGradVec.resize(static_cast<size_t>(cellCount));
        const double step = riverSampleStep(riverGen);
        for (int idx = 0; idx < cellCount; ++idx) {
            double gx, gy;
            if (skew)
                g.gridCenter(idx, gx, gy);
            else
                g.cellCenter(idx, gx, gy);
            double dx = 0.0, dy = 0.0;
            noise.gradient(gx / baseCell, gy / baseCell, step, dx, dy);
            riverGradVec[static_cast<size_t>(idx)] = {dx, dy};
        }
    }
    // 连续最终高度场（含强制海岸衰减）：供沼泽评分的相对高度与**世界空间**坡度使用。
    // 与 applyCoastElevationFalloff 使用同一 band/strength；格心处的值与 height 数组一致。
    constexpr double kBaseEdgeBand = 3.0;
    constexpr double kBaseEdgeStrength = 0.5;
    const double edgeBand = kBaseEdgeBand * p.forceCoastRangeMultiplier;
    const double edgeStrength = kBaseEdgeStrength * p.forceCoastStrengthMultiplier;
    const auto elevationAt = [&](double wx, double wy) {
        double gx = 0.0, gy = 0.0;
        g.gridPointAt(wx, wy, gx, gy);
        double value = noise.fbm(gx / baseCell, gy / baseCell);
        if (p.forceCoast && edgeBand > 0.0 && edgeStrength > 0.0) {
            const double distance = g.boundaryDistanceAt(wx, wy);
            if (distance < edgeBand) {
                const double u = 1.0 - distance / edgeBand;
                const double smooth = u * u * (3.0 - 2.0 * u);
                value = std::max(0.0, value - edgeStrength * smooth);
            }
        }
        return value;
    };
    return finishGeneratedTerrain(out, p, cityConfig, riverGen, mapConfig, g, height, ridge,
                                  gradVec, riverGradVec, skew, elevationAt, riverRng, cityRng,
                                  swampRng);
}

}  // namespace lw
