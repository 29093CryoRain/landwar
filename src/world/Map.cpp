#include "world/Map.h"

#include <cassert>

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <unordered_set>

#include "core/MathUtil.h"
#include "world/MapDefinition.h"

namespace lw {

double Map::sampleCityLevel(const Config::City& cc, const Config::City::TilingSet& set, Rng& rng) {
    // 等级采样（.docs/临时文本.txt 修正幂律）：
    //   S = 形状表展开的可重等级集合（同一级多个形状变体 = 多个元素，n_x 即重复次数）；
    //   P(x) ∝ n_x * (x + beta)^{-s}
    //   s = levelIncomeExponent + levelRankExponent（沿用旧配置 alpha+gamma）。
    //   beta = (1 - min(S)) / 2，min(S) 为当前密铺最小城市等级。
    // 用 unit() 而非 get()：unit() 是 virtual，测试可用 mock 固定分支。
    if (set.levels.empty()) return 1.0;
    std::vector<double> elems;
    elems.reserve(set.shapes.size());
    for (std::size_t si = 0; si < set.shapes.size(); ++si) {
        int li = (si < set.shapeLevelIndex.size())
                     ? set.shapeLevelIndex[si]
                     : static_cast<int>(std::min<std::size_t>(si, set.levels.size() - 1));
        if (li < 0 || li >= static_cast<int>(set.levels.size())) continue;
        elems.push_back(set.levels[static_cast<size_t>(li)]);
    }
    if (elems.empty()) return set.levels.front();
    const double minLevel = *std::min_element(elems.begin(), elems.end());
    const double beta = (1.0 - minLevel) * 0.5;
    const double alpha = cc.rankExponent() > 0.0 ? cc.rankExponent() : 1.5;
    double total = 0.0;
    std::vector<double> weights;
    weights.reserve(elems.size());
    for (double x : elems) {
        const double base = x + beta;
        if (base <= 0.0) {  // 数值防御：极低等级导致非正底数时按均匀处理
            weights.assign(elems.size(), 1.0);
            total = static_cast<double>(elems.size());
            break;
        }
        const double w = std::pow(base, -alpha);
        weights.push_back(w);
        total += w;
    }
    if (total <= 0.0) {
        const int n = static_cast<int>(elems.size());
        return elems[static_cast<size_t>(std::min(n - 1, static_cast<int>(rng.unit() * n)))];
    }
    double r = rng.unit() * total;
    for (std::size_t i = 0; i < elems.size(); ++i) {
        if (r < weights[i] || i + 1 == elems.size())
            return elems[i];
        r -= weights[i];
    }
    return elems.back();
}

void Map::clear() {
    cells_.assign(static_cast<size_t>(cellCount()), MapCell{});
    capitalX_.clear();
    capitalY_.clear();
    capitalB_.clear();
    cities_.clear();
    buildings_.clear();
    edgeFeatures_.clear();
    riverEdges_.clear();
}

// ---- 建筑注册表（建筑系统规格 §2）----
namespace {
// 无效建筑 id 的墓碑（注册表下标不回收 → remove 只把该条置墓碑，id 保持 -1）。
constexpr int kNoBuilding = -1;

// buildingId 是否指向注册表里一条**存活**的建筑记录（悬垂 id = 测试/调试手工状态）。
bool isValidBuildingId(const std::vector<Building>& buildings, int id) {
    return id >= 0 && id < static_cast<int>(buildings.size())
           && buildings[static_cast<size_t>(id)].id == id;
}
}  // namespace

int Map::addBuilding(BuildingType type, int ownerId, int cellIndex, double facingRad) {
    if (cellIndex < 0 || cellIndex >= cellCount()) return kNoBuilding;
    // 不变量：一格一个建筑（调用方放置校验后仍在此硬拦，避免双簿记漂移）。
    // 防御：单测/调试会手工构造 MapCell 状态，可能留下指向已弃用 id 的 buildingId。
    // 双簿记的唯一权威是**注册表**；这里把悬垂引用就地清掉，否则对账扫描会误报漏记。
    if (cells_[static_cast<size_t>(cellIndex)].buildingId >= 0
        && !isValidBuildingId(buildings_, cells_[static_cast<size_t>(cellIndex)].buildingId)) {
        cells_[static_cast<size_t>(cellIndex)].buildingId = kNoBuilding;
    }
    // 不变量：一格一个建筑（调用方放置校验后仍在此硬拦，避免双簿记漂移）。
    if (cells_[static_cast<size_t>(cellIndex)].buildingId >= 0) return kNoBuilding;
    const int id = static_cast<int>(buildings_.size());
    Building b;
    b.id = id;
    b.type = type;
    b.ownerId = ownerId;
    b.cellIndex = cellIndex;
    b.facingRad = facingRad;
    buildings_.push_back(b);
    cells_[static_cast<size_t>(cellIndex)].buildingId = id;
    // 双簿记不变量（规格 §2）：buildingAt(b.cellIndex) == b.id。
    assert(buildingAt(cellIndex) == id);
    return id;
}

void Map::removeBuilding(int id) {
    if (id < 0 || id >= static_cast<int>(buildings_.size())) return;
    Building& b = buildings_[static_cast<size_t>(id)];
    if (b.id < 0) return;  // 已是墓碑
    const int cellIndex = b.cellIndex;
    if (cellIndex >= 0 && cellIndex < cellCount()
        && cells_[static_cast<size_t>(cellIndex)].buildingId == id) {
        cells_[static_cast<size_t>(cellIndex)].buildingId = kNoBuilding;
    }
    b.id = kNoBuilding;  // 墓碑：下标保留，id 失效（不回收策略）
    b.cellIndex = -1;
    b.ownerId = 0;
    b.facingRad = 0.0;
}

void Map::configure(const Config::Map& cfg) {
    // 所有密铺统一先把用户长宽映射到周期块列/行；square 为恒等映射。
    int cols = cfg.width;
    int rows = cfg.height;
    chooseTableDomain(static_cast<int>(cfg.tilingType()), cfg.width, cfg.height, cols, rows);
    cols = std::max(1, cols);
    rows = std::max(1, rows);
    width_ = cols;
    height_ = rows;
    capitalMinDistance_ = cfg.capitalMinDistance;
    geom_ = TilingGeom{cfg.tilingType(), cols, rows};
    clear();
}

void Map::configureCanonical(TilingType tiling, int cols, int rows) {
    width_ = std::max(1, cols);
    height_ = std::max(1, rows);
    geom_ = TilingGeom{tiling, width_, height_};
    clear();
}

bool Map::loadFromDefinition(const MapDefinition& definition, std::string* err) {
    if (!definition.validate(err)) return false;
    if (definition.tiling != geom_.type || definition.cols != geom_.cols ||
        definition.rows != geom_.rows) {
        // A native file stores canonical domain dimensions. Do not pass them
        // through configure(), which interprets dimensions as user-facing
        // dimensions and applies table-domain normalization again.
        configureCanonical(definition.tiling, definition.cols, definition.rows);
    }
    if (definition.terrain.size() != static_cast<size_t>(cellCount())) {
        if (err) *err = "map definition terrain size does not match geometry";
        return false;
    }
    clear();
    for (int idx = 0; idx < cellCount(); ++idx) {
        MapCell& cell = atIndex(idx);
        cell.terrain = definition.terrain[static_cast<size_t>(idx)];
    }
    // 河（§5.2）：地形已就绪（land 已知）→ 建边要素索引与规范边列表。
    if (!setRiversFromDefinition(definition.rivers, err)) return false;
    for (const auto& record : definition.cities) {
        if (record.baseIndex < 0 || record.baseIndex >= cellCount()) {
            if (err) *err = "map definition city baseIndex is out of range";
            return false;
        }
        const auto& set = cityConfig_.setFor(geom_.type);
        const Config::City::Shape* shape = set.shapeFor(record.level, record.shapeVariant);
        if (!shape) {
            if (err) *err = "map definition city level or shapeVariant is unknown";
            return false;
        }
        if (shape->anchorBaseMask != 0) {
            const int base = record.baseIndex % std::max(1, geom_.baseCount());
            if (base >= 32 || (shape->anchorBaseMask & (1u << base)) == 0) {
                spdlog::error("city anchor base invalid: baseIndex={} base={} mask=0x{:x} level={} variant={}",
                              record.baseIndex, base, shape->anchorBaseMask, record.level,
                              record.shapeVariant);
                if (err) *err = "map definition city anchor base is invalid";
                return false;
            }
        }
        const std::vector<int> occupied = shapeCells(record.level, record.baseIndex,
                                                      record.shapeVariant);
        std::unordered_set<int> unique;
        if (occupied.size() != shape->cells.size()) {
            if (err) *err = "map definition city shape is incomplete";
            return false;
        }
        for (int idx : occupied) {
            if (idx < 0 || !unique.insert(idx).second || !isLandCell(atIndex(idx)) ||
                atIndex(idx).cityId != -1) {
                if (err) *err = "map definition city occupied cells are invalid";
                return false;
            }
        }
        City city;
        city.id = static_cast<int>(cities_.size());
        city.level = record.level;
        city.area = record.level;
        city.baseIndex = record.baseIndex;
        city.shapeVariant = record.shapeVariant;
        int row = 0, col = 0, base = 0;
        geom_.indexToRowCol(record.baseIndex, row, col, base);
        city.baseX = col;
        city.baseY = row;
        for (int idx : occupied) atIndex(idx).cityId = city.id;
        cities_.push_back(std::move(city));
        updateCityGeometry(cities_.back());
    }
    // 未解析城市标记：不产生运行时城市；下标/地形已在 MapDefinition::validate 校验，
    // 这里再拒绝与已解析城市基建格重叠的标记（形状信息只有 Map 有）。载入时告警数量。
    for (const int mark : definition.cityMarks) {
        if (mark < 0 || mark >= cellCount() || !isLandCell(atIndex(mark)) ||
            atIndex(mark).cityId != -1) {
            if (err) *err = "map definition cityMark overlaps a city or lies on sea";
            return false;
        }
    }
    if (!definition.cityMarks.empty()) {
        spdlog::warn("map has {} unresolved city mark(s); they are ignored at runtime",
                     definition.cityMarks.size());
    }
    return true;
}

bool Map::loadFromLandmap(const std::string& path, std::string* err) {
    MapDefinition definition;
    if (!MapDefinition::loadFromFile(path, definition, err)) return false;
    return loadFromDefinition(definition, err);
}

// 城市落点（地形系统 §5.3）：目标座数 = round(cityDensity × 陆地格数)，不按地形折减；
// 每个锚点按地形权重加权抽样（只读锚点格 terrain，不连乘形状覆盖格）。修复旧实现：
// 旧代码只判断权重 > 0，0.3 与 1.0 没有不同概率。
void Map::populateRandomCities(Rng& rng, double cityDensity, const Config::Map& mapConfig) {
    const auto& set = cityConfig_.setFor(geom_.type);
    if (set.levels.empty()) return;
    struct Candidate {
        int index = -1;
        double weight = 0.0;
    };
    std::vector<Candidate> cells;
    cells.reserve(static_cast<size_t>(cellCount()));
    double totalWeight = 0.0;
    int landCount = 0;
    for (int idx = 0; idx < cellCount(); ++idx) {
        const MapCell& cell = atIndex(idx);
        if (!isLandCell(cell)) continue;
        ++landCount;
        double weight = mapConfig.cityTerrainWeight.land;
        switch (cell.terrain) {
            case MapTerrain::Mountain: weight = mapConfig.cityTerrainWeight.mountain; break;
            case MapTerrain::Swamp: weight = mapConfig.cityTerrainWeight.swamp; break;
            case MapTerrain::Land: break;
            case MapTerrain::Sea: continue;
        }
        weight = std::max(0.0, weight);
        if (weight <= 0.0) continue;
        cells.push_back({idx, weight});
        totalWeight += weight;
    }
    if (cells.empty() || totalWeight <= 0.0) return;
    // 目标座数按**全部陆地格**（含权重 0 的地形）计算；权重只偏置落点，不折减目标。
    const int target = std::clamp(static_cast<int>(std::lround(
                                       std::clamp(cityDensity, 0.0, 1.0) * landCount)),
                                  0, landCount);
    std::vector<double> levels;
    levels.reserve(static_cast<size_t>(target));
    for (int i = 0; i < target; ++i) levels.push_back(sampleCityLevel(cityConfig_, set, rng));
    std::sort(levels.begin(), levels.end(), std::greater<double>());

    // 按权重抽一个候选格（O(n) 累积；只在一次放置内用，非热路径）。
    const auto sampleCandidate = [&]() -> const Candidate& {
        double r = rng.unit() * totalWeight;
        for (const Candidate& candidate : cells) {
            if (r < candidate.weight || &candidate == &cells.back()) return candidate;
            r -= candidate.weight;
        }
        return cells.back();
    };
    for (const double level : levels) {
        const int tries = std::min(256, static_cast<int>(cells.size()));
        bool placed = false;
        for (int attempt = 0; attempt < tries && !placed; ++attempt) {
            const Candidate& candidate = sampleCandidate();
            if (!canPlaceCity(level, candidate.index)) continue;
            addCity(level, candidate.index, &rng);
            placed = true;
        }
        if (placed) continue;
        // 有界尝试失败后回查也必须按权重选择可行锚点，不能退化成"扫描第一个能放的"。
        std::vector<int> feasible;
        std::vector<double> feasibleWeights;
        double feasibleTotal = 0.0;
        for (const Candidate& candidate : cells) {
            if (!canPlaceCity(level, candidate.index)) continue;
            feasible.push_back(candidate.index);
            feasibleWeights.push_back(candidate.weight);
            feasibleTotal += candidate.weight;
        }
        if (feasible.empty() || feasibleTotal <= 0.0) continue;
        double r = rng.unit() * feasibleTotal;
        int chosen = feasible.back();
        for (size_t i = 0; i < feasible.size(); ++i) {
            if (r < feasibleWeights[i] || i + 1 == feasible.size()) {
                chosen = feasible[i];
                break;
            }
            r -= feasibleWeights[i];
        }
        addCity(level, chosen, &rng);
    }
}

bool Map::placeCapitals(Rng& rng, int factionCount) {
    // 全 17 密铺统一：首都只能落在**已有城市**上（用户 2026-10-04：取消"空位新塞 1 级城"的补填，
    // 城市真的不够时只告警、不伪造城市）。
    //
    // 选位 = 分层均匀 + 局部最优（替代旧的两种做法）：
    //   ① 候选 = 已有城市（按 id 升序，与势力列表无关）；
    //   ② 把全图包围盒按"长宽比最接近地图"切成 >= factionCount 个格子，每格算重心；
    //      城市按"离哪个重心最近"归类 → 分层保证铺满全图，而不是全挤在边角或全挤在中间；
    //   ③ 层心加 ≤20% 格宽/格高的随机抖动（每局不同的主来源；旋钮见 .docs/首都落位方案.md §5.2），
    //      每层候选按"离本层重心距离"排序，按洗牌后的层序各取第一个满足 capitalMinDistance 的城市；
    //   ④ 层不够/被距离约束挡掉的名额，从剩余城市里按"离已选首都最远"补齐（局部最优兜底）；
    //   ⑤ 每座首都再走 2 轮"交换改良"：若它与最近的已选首都 < capitalMinDistance，尝试换成
    //      未用的城市（代价是离本层重心更远）——只在能提高"最小两两间距"时才接受。
    // 旧实现已删：表驱动密铺"只从城市里做最远点贪心、完全不用 RNG"（同一张图永远同样 8 个城）、
    // 规则密铺"抽样拒绝 + attempts 跨首都共享导致最后一个首都把 minDist 永久减半"。
    factionCount = std::clamp(factionCount, 0, kMaxFactionCount - 1);
    capitalX_.assign(static_cast<size_t>(factionCount), -9961);
    capitalY_.assign(static_cast<size_t>(factionCount), -9961);
    capitalB_.assign(static_cast<size_t>(factionCount), 0);
    if (factionCount <= 0) return true;

    // ① 候选：已有城市的"记录格"（该城任一占格；形状无标记格时退回锚点格）。
    std::vector<int> cities;   // cities[i] = 第 i 个候选城市的记录格下标
    cities.reserve(cities_.size());
    for (const City& city : cities_) {
        if (city.baseIndex < 0 || city.baseIndex >= cellCount()) continue;
        int hit = -1;
        for (int cell : cityCells(city))
            if (cell >= 0 && atIndex(cell).cityId == city.id) { hit = cell; break; }
        cities.push_back(hit >= 0 ? hit : city.baseIndex);
    }
    if (static_cast<int>(cities.size()) < factionCount) {
        spdlog::warn("placeCapitals: 城市不足（需要 {} 座，地图只有 {} 座）——不补填城市，"
                     "只放置能放置的首都",
                     factionCount, cities.size());
    }
    if (cities.empty()) {
        spdlog::error("placeCapitals: 地图上没有城市，无法放置首都");
        return false;
    }

    // 城市世界坐标 + 全图包围盒（按格心）。
    std::vector<double> cityX(cities.size()), cityY(cities.size());
    for (size_t i = 0; i < cities.size(); ++i) cellCenter(cities[i], cityX[i], cityY[i]);
    double minX = 1e18, maxX = -1e18, minY = 1e18, maxY = -1e18;
    for (int index = 0; index < cellCount(); ++index) {
        double x = 0.0, y = 0.0;
        cellCenter(index, x, y);
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
        minY = std::min(minY, y);
        maxY = std::max(maxY, y);
    }

    // ② 分层：选 (cols, rows) 使 cols*rows >= factionCount 且格子的长宽比最接近地图长宽比。
    const double worldW = std::max(1e-9, maxX - minX);
    const double worldH = std::max(1e-9, maxY - minY);
    int cols = 1, rows = 1;
    double bestAspect = 1e18;
    for (int c = 1; c <= factionCount; ++c) {
        const int r = (factionCount + c - 1) / c;
        const double cellAspect = (worldW / c) / (worldH / r);
        const double penalty = std::abs(std::log(cellAspect / (worldW / worldH)));
        if (penalty < bestAspect) {
            bestAspect = penalty;
            cols = c;
            rows = r;
        }
    }
    const int strata = cols * rows;
    std::vector<double> centerX(static_cast<size_t>(strata)), centerY(static_cast<size_t>(strata));
    const double cellW = worldW / cols, cellH = worldH / rows;
    // 层心抖动（可调旋钮）：每局给各层重心加一个 ≤20% 格宽/格高的随机偏移。这是"每局不同"的
    // 主来源——只洗牌层序时，60 局只出 9 种布局（分层是按固定几何切出来的）；加抖动后每局都不同，
    // 且实测 12 局最小间距仍 ≥28.4 U（> capitalMinDistance 28）。取 0 = 关掉抖动（回到
    // "几何完全固定的分层"）；想更规矩调小、更随机调大到 0.25（实测 mean 间距 34→32 U）。
    constexpr double kJitterFraction = 0.20;
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
            const size_t i = static_cast<size_t>(r * cols + c);
            const double jx = (rng.unit() * 2.0 - 1.0) * kJitterFraction * cellW;
            const double jy = (rng.unit() * 2.0 - 1.0) * kJitterFraction * cellH;
            centerX[i] = minX + cellW * (c + 0.5) + jx;
            centerY[i] = minY + cellH * (r + 0.5) + jy;
        }

    // ③ 每层候选（按"离本层重心距离 + 占用惩罚"升序）。占用惩罚用"该层内城市数"归一化。
    std::vector<std::vector<int>> stratumCities(static_cast<size_t>(strata));
    for (size_t i = 0; i < cities.size(); ++i) {
        int best = 0;
        double bestD = 1e18;
        for (int j = 0; j < strata; ++j) {
            const double d = math::distance(cityX[i], cityY[i], centerX[static_cast<size_t>(j)],
                                            centerY[static_cast<size_t>(j)]);
            if (d < bestD) {
                bestD = d;
                best = j;
            }
        }
        stratumCities[static_cast<size_t>(best)].push_back(static_cast<int>(i));
    }
    for (int j = 0; j < strata; ++j) {
        auto& list = stratumCities[static_cast<size_t>(j)];
        std::sort(list.begin(), list.end(), [&](int a, int b) {
            const double da = math::distance(cityX[static_cast<size_t>(a)], cityY[static_cast<size_t>(a)],
                                             centerX[static_cast<size_t>(j)], centerY[static_cast<size_t>(j)]);
            const double db = math::distance(cityX[static_cast<size_t>(b)], cityY[static_cast<size_t>(b)],
                                             centerX[static_cast<size_t>(j)], centerY[static_cast<size_t>(j)]);
            if (da != db) return da < db;
            return cities[static_cast<size_t>(a)] < cities[static_cast<size_t>(b)];  // 确定性平局
        });
    }

    // 洗牌"层序"与"层内候选序"：随机但确定（RNG 消耗只与城市数/层数有关，与势力列表无关）。
    std::vector<int> strataOrder(static_cast<size_t>(strata));
    for (int i = 0; i < strata; ++i) strataOrder[static_cast<size_t>(i)] = i;
    for (size_t i = strataOrder.size(); i > 1; --i) {
        const size_t j = static_cast<size_t>(rng.get(static_cast<int>(i) - 1));
        std::swap(strataOrder[i - 1], strataOrder[j]);
    }

    std::vector<int> chosen;      // 已选首都（候选下标）
    std::vector<char> used(cities.size(), 0);
    const auto minDistToChosen = [&](int cand) {
        double best = 1e18;
        for (int s : chosen)
            best = std::min(best, math::distance(cityX[static_cast<size_t>(cand)],
                                                 cityY[static_cast<size_t>(cand)],
                                                 cityX[static_cast<size_t>(s)],
                                                 cityY[static_cast<size_t>(s)]));
        return best;
    };

    for (int si : strataOrder) {
        if (static_cast<int>(chosen.size()) >= factionCount) break;
        const auto& list = stratumCities[static_cast<size_t>(si)];
        for (int cand : list) {
            if (used[static_cast<size_t>(cand)]) continue;
            if (minDistToChosen(cand) < static_cast<double>(capitalMinDistance_)) continue;
            chosen.push_back(cand);
            used[static_cast<size_t>(cand)] = 1;
            break;
        }
    }
    // ④ 兜底：名额还差 → 从剩余城市里取"离已选首都最远"的（铺得最开）。
    while (static_cast<int>(chosen.size()) < factionCount) {
        int best = -1;
        double bestD = -1.0;
        for (size_t i = 0; i < cities.size(); ++i) {
            if (used[i]) continue;
            const double d = minDistToChosen(static_cast<int>(i));
            if (d > bestD) {
                bestD = d;
                best = static_cast<int>(i);
            }
        }
        if (best < 0) break;
        chosen.push_back(best);
        used[static_cast<size_t>(best)] = 1;
    }

    // ⑤ 交换改良（2 轮）：把"与最近已选首都过近"的首都换成未用城市，只在提高最小间距时接受。
    for (int pass = 0; pass < 2; ++pass) {
        bool improved = false;
        for (size_t slot = 0; slot < chosen.size(); ++slot) {
            double curNearest = 1e18;
            for (size_t other = 0; other < chosen.size(); ++other)
                if (other != slot)
                    curNearest = std::min(curNearest,
                                          math::distance(cityX[static_cast<size_t>(chosen[slot])],
                                                         cityY[static_cast<size_t>(chosen[slot])],
                                                         cityX[static_cast<size_t>(chosen[other])],
                                                         cityY[static_cast<size_t>(chosen[other])]));
            if (curNearest >= static_cast<double>(capitalMinDistance_)) continue;
            int bestSwap = -1;
            double bestNearest = curNearest;
            for (size_t i = 0; i < cities.size(); ++i) {
                if (used[i]) continue;
                double nearest = 1e18;
                for (size_t other = 0; other < chosen.size(); ++other)
                    if (other != slot)
                        nearest = std::min(nearest, math::distance(cityX[i], cityY[i],
                                                                   cityX[static_cast<size_t>(chosen[other])],
                                                                   cityY[static_cast<size_t>(chosen[other])]));
                if (nearest > bestNearest) {
                    bestNearest = nearest;
                    bestSwap = static_cast<int>(i);
                }
            }
            if (bestSwap >= 0) {
                used[static_cast<size_t>(chosen[slot])] = 0;
                chosen[slot] = bestSwap;
                used[static_cast<size_t>(bestSwap)] = 1;
                improved = true;
            }
        }
        if (!improved) break;
    }

    const int placeCount = std::min<int>(factionCount, static_cast<int>(chosen.size()));
    for (int i = 0; i < placeCount; ++i) {
        const int index = cities[static_cast<size_t>(chosen[static_cast<size_t>(i)])];
        int row = 0, col = 0, base = 0;
        geom_.indexToRowCol(index, row, col, base);
        capitalX_[static_cast<size_t>(i)] = col;
        capitalY_[static_cast<size_t>(i)] = row;
        capitalB_[static_cast<size_t>(i)] = base;
    }
    if (placeCount < factionCount) {
        spdlog::warn("placeCapitals: 只放置了 {}/{} 个首都（城市不足）", placeCount, factionCount);
        return false;
    }
    return true;
}

// 格坐标 (c, r) → 格下标（统一委托 TilingGeom；b=0 为正方/六边形唯一格或三角正格）。
int Map::cellIndexAt(int c, int r) const {
    return geom_.cellIndexAt(r, c, 0);
}

int Map::cellIndexAt(int c, int r, int b) const {
    return geom_.cellIndexAt(r, c, b);
}

// 形状 → 基建格下标（level 查密铺形状表；锚点 index 为形状原点；variant 必须显式给出）。
// P12。渲染/放置统一用 City::shapeVariant（放置时选定、快照持久化），
// 保证同级多形状（Laves/部分半正）的锚朝向/局部拓扑匹配不因 anchorIndex 取模漂移。
std::vector<int> Map::shapeCells(double level, int anchorIndex, int variant) const {
    std::vector<int> out;
    const auto& set = cityConfig_.setFor(geom_.type);
    const Config::City::Shape* sh = set.shapeFor(level, variant);
    if (!sh || anchorIndex < 0 || anchorIndex >= cellCount()) return out;
    out.reserve(sh->cells.size());
    return resolveShapeCells(*sh, anchorIndex);
}

// P1.2：统一形状解析。所有密铺 cells 都是相对锚格中心的世界单位 U 偏移；
// 不在运行时变换朝向；形状表通过 anchorBases 明确限制基础格。
std::vector<int> Map::resolveShapeCells(const Config::City::Shape& sh, int anchorIndex) const {
    std::vector<int> out;
    if (anchorIndex < 0 || anchorIndex >= cellCount()) return out;
    out.reserve(sh.cells.size());
    double ax, ay;
    cellCenter(anchorIndex, ax, ay);
    for (const auto& sc : sh.cells) {
        const double wx = ax + sc.dx;
        out.push_back(geom_.worldToCell(wx, ay + sc.dy));
    }
    return out;
}

std::vector<int> Map::cityCells(const City& c) const { return shapeCells(c.level, c.baseIndex, c.shapeVariant); }

void Map::cityCenter(const City& c, double& wx, double& wy) const {
    const std::vector<int> cells = cityCells(c);
    double sx = 0.0, sy = 0.0;
    int n = 0;
    for (int idx : cells) {
        if (idx < 0) continue;
        double cx0, cy0;
        cellCenter(idx, cx0, cy0);
        sx += cx0;
        sy += cy0;
        ++n;
    }
    if (n > 0) {
        wx = sx / n;
        wy = sy / n;
    } else {
        wx = c.baseX + 0.5;
        wy = c.baseY + 0.5;
    }
}

// P12：重算城市的 baseIndex/几何中心/AABB（全密铺统一；**baseIndex 为权威**，baseX/baseY 为派生）。
// addCity 与快照读档共用同一规则。
void Map::updateCityGeometry(City& c) {
    int row = 0, col = 0, base = 0;
    geom_.indexToRowCol(c.baseIndex, row, col, base);
    c.baseX = col;
    c.baseY = row;
    double cx0, cy0;
    cityCenter(c, cx0, cy0);
    c.centerX_ = cx0;
    c.centerY_ = cy0;
    // AABB（显示用）：形状格中心的世界包围盒 + 1 格。方/六/三/半正/Laves 同一条路径。
    const std::vector<int> cells = cityCells(c);
    double minX = 1e18, maxX = -1e18, minY = 1e18, maxY = -1e18;
    for (int idx : cells) {
        if (idx < 0) continue;
        double ccx, ccy;
        cellCenter(idx, ccx, ccy);
        minX = std::min(minX, ccx);
        maxX = std::max(maxX, ccx);
        minY = std::min(minY, ccy);
        maxY = std::max(maxY, ccy);
    }
    if (minX <= maxX && minY <= maxY) {  // 无有效格（异常）→ 保留原 w/h
        c.w = std::max(1, static_cast<int>(std::lround((maxX - minX) + 1.0)));
        c.h = std::max(1, static_cast<int>(std::lround((maxY - minY) + 1.0)));
    }
}

void Map::recomputeCityGeometry() {
    for (City& c : cities_) updateCityGeometry(c);
}

int Map::addCity(double level, int index, Rng* rng) {
    const auto& set = cityConfig_.setFor(geom_.type);
    const int vc = set.variantCount(level);
    // 同级多形状：选"能放下"的变体（与 canPlaceCityImpl 判定一致），保证锚朝向/局部
    // 拓扑匹配；持久化到 City::shapeVariant，渲染/读档用同一变体（2026-08-16 修复：
    // 旧逻辑 abs(index)%vc 盲选，会选中放不下的变体导致城市形状错乱/重叠）。
    // 2026-08-17：rng 非空且变体>1 时**随机**选一个能放下的变体——否则固定选第一个
    // 能放下的，同级其他形状永不出现（如 Laves31212 的菱形 6 级城、Arch31212 正反）。
    int variant = 0;
    if (vc > 1) {
        const std::vector<int> vs = placeableVariants(level, index, /*requireAllowed=*/true);
        if (!vs.empty()) {
            variant = (rng != nullptr) ? vs[static_cast<size_t>(rng->get(static_cast<int>(vs.size()) - 1))]
                                       : vs.front();
        } else {
            variant = 0;  // 调用方已 canPlaceCity 保证可放，防御兜底
        }
    }
    const Config::City::Shape* sh = set.shapeFor(level, variant);
    if (!sh || index < 0 || index >= cellCount()) return -1;
    const int id = static_cast<int>(cities_.size());
    City c;
    c.id = id;
    c.level = level;
    c.area = level;
    c.baseIndex = index;
    c.shapeVariant = variant;
    int row = 0, col = 0, base = 0;
    geom_.indexToRowCol(index, row, col, base);
    c.baseX = col;
    c.baseY = row;
    const std::vector<int> cells = shapeCells(level, index, variant);
    for (int idx : cells)
        if (idx >= 0) atIndex(idx).cityId = id;
    // 几何中心/AABB 由新城与读档共用同一套规则。
    City& city = cities_.emplace_back(std::move(c));
    updateCityGeometry(city);
    return id;
}

bool Map::canPlaceCity(double level, int index) const {
    return canPlaceCityImpl(level, index, /*requireAllowed=*/true);
}

bool Map::canPlaceCityImpl(double level, int index, bool requireAllowed) const {
    return !placeableVariants(level, index, requireAllowed).empty();
}

std::vector<int> Map::placeableVariants(double level, int index, bool requireAllowed) const {
    std::vector<int> out;
    if (index < 0 || index >= cellCount()) return out;
    if (requireAllowed && !isLandCell(atIndex(index)))
        return out;  // 锚点须是陆地（城市可落在任意陆地地形上）
    const auto& set = cityConfig_.setFor(geom_.type);
    const int vc = set.variantCount(level);
    if (vc <= 0) return out;  // 未注册等级 → 拒绝（旧 levelIndex<0 语义）
    for (int v = 0; v < vc; ++v) {
        const Config::City::Shape* sh = set.shapeFor(level, v);
        if (!sh || sh->cells.empty()) continue;
        // 锚点基础格限制（如 Arch3464 L1/L2 仅限横平竖直正方形；由 baseGroups/anchorBases 定义）。
        if (sh->anchorBaseMask != 0) {
            const int b = index % std::max(1, geom_.baseCount());
            if (b < 0 || b >= 31 || (sh->anchorBaseMask & (1u << b)) == 0) continue;
        }
        // 用统一解析器逐变体解析形状格（shapeCells 也走同一 helper）。
        const std::vector<int> cells = resolveShapeCells(*sh, index);
        std::unordered_set<int> unique;
        bool ok = true;
        for (int idx : cells) {
            if (idx < 0 || !unique.insert(idx).second) { ok = false; break; }
            const MapCell& c = atIndex(idx);
            if (!isLandCell(c) || c.cityId != -1) { ok = false; break; }  // 陆地且无重叠
        }
        if (ok) out.push_back(v);
    }
    return out;
}

MapCell& Map::atIndex(int idx) {
    return cells_[static_cast<size_t>(idx)];
}

const MapCell& Map::atIndex(int idx) const {
    return cells_[static_cast<size_t>(idx)];
}

// ---- 边要素：河流（§5.2）----

bool Map::setRiversFromDefinition(const std::vector<MapEdgeRef>& rivers, std::string* err) {
    std::vector<MapEdgeRef> normalized;
    if (!normalizeRiverRefs(
            geom_, rivers,
            [this](int index) {
                return index >= 0 && index < cellCount() && isLandCell(atIndex(index));
            },
            normalized, err))
        return false;
    // 索引与规范边列表同源一次构建，二者不会漂移。
    std::vector<std::pair<std::uint64_t, std::uint8_t>> features;
    features.reserve(normalized.size());
    for (const MapEdgeRef& ref : normalized) {
        const std::uint64_t key = geom_.edgeKey(ref.cell, ref.edge);
        if (key == 0) {
            if (err) *err = "river edge key is invalid";
            return false;
        }
        features.push_back({key, static_cast<std::uint8_t>(EdgeFeature::River)});
    }
    std::sort(features.begin(), features.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    edgeFeatures_ = std::move(features);
    riverEdges_ = std::move(normalized);
    return true;
}

bool Map::hasEdgeFeature(int cell, int k, EdgeFeature feature) const {
    const std::uint64_t key = geom_.edgeKey(cell, k);
    if (key == 0) return false;
    const auto it = std::lower_bound(
        edgeFeatures_.begin(), edgeFeatures_.end(), key,
        [](const std::pair<std::uint64_t, std::uint8_t>& entry, std::uint64_t wanted) {
            return entry.first < wanted;
        });
    if (it == edgeFeatures_.end() || it->first != key) return false;
    return (it->second & static_cast<std::uint8_t>(feature)) != 0;
}

bool Map::hasRiverBetween(int cellA, int cellB) const {
    const std::uint64_t key = geom_.edgeKeyBetween(cellA, cellB);
    if (key == 0) return false;
    const auto it = std::lower_bound(
        edgeFeatures_.begin(), edgeFeatures_.end(), key,
        [](const std::pair<std::uint64_t, std::uint8_t>& entry, std::uint64_t wanted) {
            return entry.first < wanted;
        });
    if (it == edgeFeatures_.end() || it->first != key) return false;
    return (it->second & static_cast<std::uint8_t>(EdgeFeature::River)) != 0;
}

}  // namespace lw
