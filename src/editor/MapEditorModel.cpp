#include "editor/MapEditorModel.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <utility>
#include <unordered_map>
#include <unordered_set>

#include "editor/RiverTrunkSolver.h"

namespace lw::editor {

namespace {

// 单主干求解限时：超时就用多项式可解的"最短距离最大点对之间的最短路"兜底。
constexpr int kRiverTrunkTimeLimitMs = 2000;

MapEditorCell paintedCell(const MapEditorCell& current, MapTerrain terrain) {
    MapEditorCell next = current;
    switch (terrain) {
        case MapTerrain::Sea:
        case MapTerrain::Land:
            next.terrain = terrain;
            next.mountain = false;
            break;
        case MapTerrain::Mountain:
            next.mountain = true;
            if (next.terrain != MapTerrain::City) next.terrain = MapTerrain::Mountain;
            break;
        case MapTerrain::City:
            next.terrain = MapTerrain::City;
            break;
    }
    return next;
}

bool lessEdgeRef(const MapEdgeRef& a, const MapEdgeRef& b) {
    return a.cell != b.cell ? a.cell < b.cell : a.edge < b.edge;
}

bool sameEdgeRef(const MapEdgeRef& a, const MapEdgeRef& b) {
    return a.cell == b.cell && a.edge == b.edge;
}

// 点到线段距离（世界单位）。
double pointSegmentDistance(double px, double py, double x0, double y0, double x1, double y1) {
    const double dx = x1 - x0, dy = y1 - y0;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 1e-18) return std::hypot(px - x0, py - y0);
    const double t = std::clamp(((px - x0) * dx + (py - y0) * dy) / len2, 0.0, 1.0);
    return std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
}

}  // namespace

MapEditorModel::MapEditorModel(TilingType tiling, int cols, int rows,
                               const Config::City& cityConfig)
    : cityConfig_(cityConfig) {
    configureCanonical(tiling, cols, rows);
}

bool MapEditorModel::configureCanonical(TilingType tiling, int cols, int rows, std::string* err) {
    if (static_cast<int>(tiling) < 0 || static_cast<int>(tiling) >= kTilingTypeCount || cols <= 0 ||
        rows <= 0) {
        if (err) *err = "editor dimensions must be positive";
        return false;
    }
    const TilingGeom geometry{tiling, cols, rows};
    if (geometry.cellCount() <= 0) {
        if (err) *err = "editor geometry has no cells";
        return false;
    }
    geometry_ = geometry;
    cells_.assign(static_cast<std::size_t>(geometry_.cellCount()), MapEditorCell{});
    resolvedCities_.clear();
    resolvedCityIds_.assign(cells_.size(), -1);
    unresolvedMarks_.clear();
    mountainCoastViolations_.clear();
    mountainCoastViolationsDirty_ = true;
    warnings_.clear();
    undo_.clear();
    lastCityMarkIncrease_ = 0;
    batchBefore_ = State{};
    batchActive_ = false;
    batchChanged_ = false;
    batchCityMarkIncrease_ = 0;
    shapeOffsetCache_.clear();
    resolutionCache_.clear();
    rivers_.clear();
    discardRiverStroke();  // 几何变了，旧的规范键与新增边集都不再有效
    return true;
}

bool MapEditorModel::loadDefinition(const MapDefinition& definition, std::string* err) {
    // 严格校验：validate() 会拒绝越界/地图边界/临海/重复的河，所以载入后 rivers_ 必然全合法。
    if (!definition.validate(err)) return false;
    if (!configureCanonical(definition.tiling, definition.cols, definition.rows, err)) return false;
    for (std::size_t i = 0; i < definition.terrain.size(); ++i) {
        cells_[i].terrain = definition.terrain[i];
        cells_[i].mountain = definition.terrain[i] == MapTerrain::Mountain;
    }

    // Native cities become marks by expanding their configured shape. The
    // imported resolved records are retained only when they can be expanded.
    for (const auto& city : definition.cities) {
        const std::vector<int> occupied = shapeCells(city.level, city.baseIndex, city.shapeVariant);
        if (occupied.empty()) {
            warnings_.push_back("city record could not be converted to editor marks");
            continue;
        }
        bool valid = true;
        for (int index : occupied) {
            if (!validIndex(index)) {
                valid = false;
                break;
            }
            cells_[static_cast<std::size_t>(index)].terrain = MapTerrain::City;
        }
        if (!valid) warnings_.push_back("city record has cells outside the editor geometry");
    }
    // 河：validate() 已保证全部合法；这里只折到规范侧并保持升序去重。
    rivers_.clear();
    rivers_.reserve(definition.rivers.size());
    for (const MapEdgeRef& ref : definition.rivers) rivers_.push_back(canonicalRiverRef(ref));
    std::sort(rivers_.begin(), rivers_.end(), lessEdgeRef);
    rivers_.erase(std::unique(rivers_.begin(), rivers_.end(), sameEdgeRef), rivers_.end());
    mountainCoastViolationsDirty_ = true;
    rebuildResolution();
    return true;
}

bool MapEditorModel::loadFromFile(const std::string& path, std::string* err) {
    MapDefinition definition;
    if (!MapDefinition::loadFromFile(path, definition, err)) return false;
    return loadDefinition(definition, err);
}

void MapEditorModel::setCityConfig(const Config::City& cityConfig) {
    cityConfig_ = cityConfig;
    shapeOffsetCache_.clear();
    resolutionCache_.clear();
    discardRiverStroke();
    undo_.clear();
    if (!cells_.empty()) rebuildResolution();
}

const MapEditorCell& MapEditorModel::cell(int index) const {
    static const MapEditorCell invalid{};
    return validIndex(index) ? cells_[static_cast<std::size_t>(index)] : invalid;
}

MapTerrain MapEditorModel::terrainAt(int index) const { return cell(index).terrain; }

bool MapEditorModel::cityMarked(int index) const {
    return validIndex(index) && cell(index).terrain == MapTerrain::City;
}

bool MapEditorModel::mountainMarked(int index) const {
    return validIndex(index) && cell(index).mountain;
}

int MapEditorModel::resolvedCityIdAt(int index) const {
    return validIndex(index) ? resolvedCityIds_[static_cast<std::size_t>(index)] : -1;
}

bool MapEditorModel::validIndex(int index) const { return index >= 0 && index < cellCount(); }

bool MapEditorModel::applyCell(int index, const MapEditorCell& next) {
    if (!validIndex(index)) return false;
    MapEditorCell& current = cells_[static_cast<std::size_t>(index)];
    if (current == next) return false;
    const State before = batchActive_ ? State{} : snapshot();
    const MapTerrain previousTerrain = current.terrain;
    const bool cityStateAffected = (current.terrain == MapTerrain::City) !=
                                   (next.terrain == MapTerrain::City);
    const bool addingCity = current.terrain != MapTerrain::City &&
                            next.terrain == MapTerrain::City;
    current = next;
    mountainCoastViolationsDirty_ = true;
    // 陆地改海 → 该格上的河会临海，必须一并删除（河里不允许出现非法项）。
    if (next.terrain == MapTerrain::Sea && previousTerrain != MapTerrain::Sea)
        removeRiversAtCell(index);
    if (cityStateAffected) rebuildResolution({index});
    if (batchActive_) {
        batchChanged_ = true;
        if (addingCity) ++batchCityMarkIncrease_;
    } else {
        lastCityMarkIncrease_ = addingCity ? 1 : 0;
        beginOperation(before);
    }
    return true;
}

MapEditorModel::State MapEditorModel::snapshot() const {
    ensureMountainCoastViolations();
    return {cells_,          resolvedCities_,          resolvedCityIds_,
            unresolvedMarks_, mountainCoastViolations_, warnings_,
            rivers_};
}

void MapEditorModel::restore(State state) {
    cells_ = std::move(state.cells);
    resolvedCities_ = std::move(state.cities);
    resolvedCityIds_ = std::move(state.cityIds);
    unresolvedMarks_ = std::move(state.unresolved);
    mountainCoastViolations_ = std::move(state.mountainCoastViolations);
    mountainCoastViolationsDirty_ = false;
    warnings_ = std::move(state.warnings);
    rivers_ = std::move(state.rivers);
    resolutionCache_.clear();
    rebuildResolution();
}

void MapEditorModel::beginOperation(const State& before) { undo_.push_back(before); }

void MapEditorModel::rebuildMountainCoastViolations() const {
    mountainCoastViolations_.clear();
    for (int index = 0; index < cellCount(); ++index) {
        if (!mountainMarked(index)) continue;
        bool nearSea = false;
        for (int k = 0; k < geometry_.pointNeighborCount(index); ++k) {
            const int neighbor = geometry_.pointNeighbor(index, k);
            if (neighbor >= 0 && terrainAt(neighbor) == MapTerrain::Sea) {
                nearSea = true;
                break;
            }
        }
        if (nearSea) mountainCoastViolations_.push_back(index);
    }
    mountainCoastViolationsDirty_ = false;
}

void MapEditorModel::ensureMountainCoastViolations() const {
    if (mountainCoastViolationsDirty_) rebuildMountainCoastViolations();
}

bool MapEditorModel::paintCell(int index, MapTerrain terrain) {
    if (!validIndex(index)) return false;
    discardRiverStroke();  // 画地形是"其它编辑操作"：作废待合并笔迹
    return applyCell(index, paintedCell(cells_[static_cast<std::size_t>(index)], terrain));
}

bool MapEditorModel::setCityMark(int index, bool marked) {
    if (!validIndex(index) || cityMarked(index) == marked) return false;
    discardRiverStroke();
    MapEditorCell next = cells_[static_cast<std::size_t>(index)];
    next.terrain = marked ? MapTerrain::City
                           : (next.mountain ? MapTerrain::Mountain : MapTerrain::Land);
    return applyCell(index, next);
}

int MapEditorModel::floodFillTerrain(int index, MapTerrain terrain) {
    if (!validIndex(index)) return 0;
    discardRiverStroke();
    const MapTerrain original = terrainAt(index);
    if (original == terrain) return 0;
    const State before = batchActive_ ? State{} : snapshot();
    std::vector<int> todo{index};
    std::vector<bool> seen(cells_.size(), false);
    std::vector<int> changedIndices;
    bool cityStateAffected = false;
    int changed = 0;
    while (!todo.empty()) {
        const int current = todo.back();
        todo.pop_back();
        if (!validIndex(current) || seen[static_cast<std::size_t>(current)] ||
            terrainAt(current) != original)
            continue;
        seen[static_cast<std::size_t>(current)] = true;
        MapEditorCell& cell = cells_[static_cast<std::size_t>(current)];
        const MapEditorCell next = paintedCell(cell, terrain);
        const bool cityChanged = (cell.terrain == MapTerrain::City) !=
                                 (next.terrain == MapTerrain::City);
        if (cell != next) {
            cell = next;
            changedIndices.push_back(current);
            ++changed;
        }
        if (cityChanged) cityStateAffected = true;
        for (int k = 0; k < geometry_.neighborCount(current); ++k) {
            const int next = geometry_.neighbor(current, k);
            if (validIndex(next) && !seen[static_cast<std::size_t>(next)]) todo.push_back(next);
        }
    }
    if (changed > 0) {
        mountainCoastViolationsDirty_ = true;
        if (cityStateAffected) rebuildResolution(changedIndices);
        if (batchActive_) {
            batchChanged_ = true;
            if (terrain == MapTerrain::City) batchCityMarkIncrease_ += changed;
        } else {
            lastCityMarkIncrease_ = terrain == MapTerrain::City ? changed : 0;
            beginOperation(before);
        }
    }
    return changed;
}

int MapEditorModel::floodFillCityMarks(int index, bool marked) {
    if (!validIndex(index)) return 0;
    if (cityMarked(index) == marked) return 0;
    discardRiverStroke();
    if (marked) return floodFillTerrain(index, MapTerrain::City);

    const MapTerrain original = terrainAt(index);
    const State before = batchActive_ ? State{} : snapshot();
    std::vector<int> todo{index};
    std::vector<bool> seen(cells_.size(), false);
    std::vector<int> changedIndices;
    int changed = 0;
    while (!todo.empty()) {
        const int current = todo.back();
        todo.pop_back();
        if (!validIndex(current) || seen[static_cast<std::size_t>(current)] ||
            terrainAt(current) != original)
            continue;
        seen[static_cast<std::size_t>(current)] = true;
        MapEditorCell& cell = cells_[static_cast<std::size_t>(current)];
        cell.terrain = cell.mountain ? MapTerrain::Mountain : MapTerrain::Land;
        changedIndices.push_back(current);
        ++changed;
        for (int k = 0; k < geometry_.neighborCount(current); ++k) {
            const int next = geometry_.neighbor(current, k);
            if (validIndex(next) && !seen[static_cast<std::size_t>(next)]) todo.push_back(next);
        }
    }
    if (changed == 0) return 0;
    mountainCoastViolationsDirty_ = true;
    rebuildResolution(changedIndices);
    if (batchActive_) {
        batchChanged_ = true;
    } else {
        lastCityMarkIncrease_ = 0;
        beginOperation(before);
    }
    return changed;
}

void MapEditorModel::beginBatch() {
    if (batchActive_) return;
    batchBefore_ = snapshot();
    batchActive_ = true;
    batchChanged_ = false;
    batchCityMarkIncrease_ = 0;
    lastCityMarkIncrease_ = 0;
}

bool MapEditorModel::endBatch() {
    if (!batchActive_) return false;
    const bool changed = batchChanged_;
    if (changed) undo_.push_back(std::move(batchBefore_));
    batchBefore_ = State{};
    batchActive_ = false;
    batchChanged_ = false;
    lastCityMarkIncrease_ = batchCityMarkIncrease_;
    batchCityMarkIncrease_ = 0;
    return changed;
}

bool MapEditorModel::undo() {
    discardRiverStroke();  // 撤销后待合并笔迹的规范键可能已失效
    if (batchActive_) endBatch();
    if (undo_.empty()) return false;
    State previous = std::move(undo_.back());
    undo_.pop_back();
    restore(std::move(previous));
    lastCityMarkIncrease_ = 0;
    return true;
}

std::vector<int> MapEditorModel::markedComponent(int start, std::vector<bool>& seen) const {
    std::vector<int> component;
    if (!validIndex(start) || !cityMarked(start) || seen[static_cast<std::size_t>(start)]) return component;
    std::vector<int> todo{start};
    seen[static_cast<std::size_t>(start)] = true;
    while (!todo.empty()) {
        const int current = todo.back();
        todo.pop_back();
        component.push_back(current);
        for (int k = 0; k < geometry_.neighborCount(current); ++k) {
            const int next = geometry_.neighbor(current, k);
            if (validIndex(next) && cityMarked(next) && !seen[static_cast<std::size_t>(next)]) {
                seen[static_cast<std::size_t>(next)] = true;
                todo.push_back(next);
            }
        }
    }
    std::sort(component.begin(), component.end());
    return component;
}

std::vector<int> MapEditorModel::shapeCells(double level, int anchor, int variant) const {
    std::vector<int> out;
    if (!validIndex(anchor)) return out;
    const auto& set = cityConfig_.setFor(geometry_.type);
    const Config::City::Shape* shape = set.shapeFor(level, variant);
    if (!shape) return out;
    int anchorRow = 0, anchorCol = 0, anchorBase = 0;
    geometry_.indexToRowCol(anchor, anchorRow, anchorCol, anchorBase);
    const auto cached = std::find_if(
        shapeOffsetCache_.begin(), shapeOffsetCache_.end(), [&](const ShapeOffsetCacheEntry& entry) {
            return entry.level == level && entry.variant == variant
                   && entry.anchorBase == anchorBase;
        });
    if (cached == shapeOffsetCache_.end()) {
        ShapeOffsetCacheEntry entry;
        entry.level = level;
        entry.variant = variant;
        entry.anchorBase = anchorBase;

        // Resolve each configured world offset once at a central anchor. The
        // resulting row/column/base offsets are translation-invariant within a
        // periodic tiling and avoid repeated worldToCell fallback scans while
        // the editor searches city candidates.
        const int sampleRow = geometry_.rows / 2;
        const int sampleCol = geometry_.cols / 2;
        const int sampleAnchor = geometry_.cellIndexAt(sampleRow, sampleCol, anchorBase);
        double ax = 0.0, ay = 0.0;
        geometry_.cellCenter(sampleAnchor, ax, ay);
        bool valid = sampleAnchor >= 0;
        for (const auto& cell : shape->cells) {
            if (!valid) break;
            const int target = geometry_.worldToCell(ax + cell.dx, ay + cell.dy);
            if (target < 0) {
                valid = false;
                break;
            }
            int targetRow = 0, targetCol = 0, targetBase = 0;
            geometry_.indexToRowCol(target, targetRow, targetCol, targetBase);
            entry.cells.push_back({targetRow - sampleRow, targetCol - sampleCol, targetBase});
        }
        if (valid && entry.cells.size() == shape->cells.size()) {
            shapeOffsetCache_.push_back(std::move(entry));
        }
    }

    const auto resolved = std::find_if(
        shapeOffsetCache_.begin(), shapeOffsetCache_.end(), [&](const ShapeOffsetCacheEntry& entry) {
            return entry.level == level && entry.variant == variant
                   && entry.anchorBase == anchorBase;
        });
    if (resolved != shapeOffsetCache_.end()) {
        out.reserve(resolved->cells.size());
        for (const auto& offset : resolved->cells)
            out.push_back(geometry_.cellIndexAt(anchorRow + offset.dr, anchorCol + offset.dc,
                                                offset.base));
        return out;
    }

    // Small or malformed geometries may not have a usable central sample.
    // Preserve the exact geometric path as a defensive fallback.
    double ax = 0.0, ay = 0.0;
    geometry_.cellCenter(anchor, ax, ay);
    out.reserve(shape->cells.size());
    for (const auto& cell : shape->cells) {
        out.push_back(geometry_.worldToCell(ax + cell.dx, ay + cell.dy));
    }
    return out;
}

void MapEditorModel::resolveCities() { rebuildResolution(); }

MapEditorModel::ResolvedComponent MapEditorModel::resolveComponent(
    const std::vector<int>& component) const {
    ResolvedComponent resolved;
    resolved.cells = component;
    const auto& set = cityConfig_.setFor(geometry_.type);

    // Keep the remaining set local to this component. The previous version
    // allocated a full-map bitmap for every component resolution.
    std::unordered_set<int> remaining;
    remaining.reserve(component.size());
    for (int index : component) remaining.insert(index);

    // Shape candidates are considered by highest configured level, then
    // variant and anchor index. This makes edits and exports byte-stable.
    std::vector<int> levelOrder(set.levels.size());
    for (std::size_t i = 0; i < set.levels.size(); ++i)
        levelOrder[i] = static_cast<int>(i);
    std::sort(levelOrder.begin(), levelOrder.end(), [&](int a, int b) {
        if (set.levels[static_cast<std::size_t>(a)] != set.levels[static_cast<std::size_t>(b)])
            return set.levels[static_cast<std::size_t>(a)] > set.levels[static_cast<std::size_t>(b)];
        return a < b;
    });

    while (true) {
        bool found = false;
        for (int li : levelOrder) {
            const double level = set.levels[static_cast<std::size_t>(li)];
            const int variants = set.variantCount(level);
            for (int variant = 0; variant < variants && !found; ++variant) {
                const Config::City::Shape* shape = set.shapeFor(level, variant);
                if (!shape) continue;
                for (int anchor : component) {
                    const int baseCount = std::max(1, geometry_.baseCount());
                    const int base = anchor % baseCount;
                    if (shape->anchorBaseMask != 0 &&
                        (base >= 31 || (shape->anchorBaseMask & (1u << base)) == 0))
                        continue;
                    const std::vector<int> occupied = shapeCells(level, anchor, variant);
                    if (occupied.size() != shape->cells.size()) continue;
                    std::unordered_set<int> unique;
                    bool feasible = true;
                    for (int occupiedIndex : occupied) {
                        if (!validIndex(occupiedIndex) ||
                            remaining.find(occupiedIndex) == remaining.end() ||
                            cells_[static_cast<std::size_t>(occupiedIndex)].terrain == MapTerrain::Sea ||
                            !unique.insert(occupiedIndex).second) {
                            feasible = false;
                            break;
                        }
                    }
                    if (!feasible) continue;
                    resolved.cities.push_back({level, anchor, variant});
                    resolved.cityCells.push_back(occupied);
                    for (int occupiedIndex : occupied) remaining.erase(occupiedIndex);
                    found = true;
                    break;
                }
            }
            if (found) break;
        }
        if (!found) break;
    }

    for (int index : component)
        if (remaining.find(index) != remaining.end()) resolved.unresolved.push_back(index);
    return resolved;
}

void MapEditorModel::rebuildResolvedViews() {
    std::sort(resolutionCache_.begin(), resolutionCache_.end(),
              [](const ResolvedComponent& a, const ResolvedComponent& b) {
                  return a.cells < b.cells;
              });
    resolvedCities_.clear();
    resolvedCityIds_.assign(cells_.size(), -1);
    unresolvedMarks_.clear();
    warnings_.clear();

    for (const auto& resolved : resolutionCache_) {
        const int cityBase = static_cast<int>(resolvedCities_.size());
        resolvedCities_.insert(resolvedCities_.end(), resolved.cities.begin(),
                               resolved.cities.end());
        for (std::size_t i = 0; i < resolved.cityCells.size(); ++i) {
            const int cityId = cityBase + static_cast<int>(i);
            for (const int index : resolved.cityCells[i])
                resolvedCityIds_[static_cast<std::size_t>(index)] = cityId;
        }
        unresolvedMarks_.insert(unresolvedMarks_.end(), resolved.unresolved.begin(),
                                resolved.unresolved.end());
        if (!resolved.unresolved.empty())
            warnings_.push_back("unresolved city marks in edge-connected component: " +
                                std::to_string(resolved.unresolved.size()));
    }
}

void MapEditorModel::rebuildResolution() {
    resolutionCache_.clear();
    std::vector<bool> seen(cells_.size(), false);
    for (int start = 0; start < cellCount(); ++start) {
        if (!cityMarked(start) || seen[static_cast<std::size_t>(start)]) continue;
        resolutionCache_.push_back(resolveComponent(markedComponent(start, seen)));
    }
    rebuildResolvedViews();
}

void MapEditorModel::rebuildResolution(const std::vector<int>& changedIndices) {
    if (changedIndices.empty()) return;

    // A changed cell can merge or split a component, so include its immediate
    // neighbors when invalidating the old component and discovering the new one.
    std::vector<int> seeds;
    for (const int index : changedIndices) {
        if (!validIndex(index)) continue;
        seeds.push_back(index);
        for (int k = 0; k < geometry_.neighborCount(index); ++k) {
            const int neighbor = geometry_.neighbor(index, k);
            if (validIndex(neighbor)) seeds.push_back(neighbor);
        }
    }
    std::sort(seeds.begin(), seeds.end());
    seeds.erase(std::unique(seeds.begin(), seeds.end()), seeds.end());

    std::vector<bool> affected(resolutionCache_.size(), false);
    for (std::size_t component = 0; component < resolutionCache_.size(); ++component) {
        for (const int seed : seeds) {
            if (std::binary_search(resolutionCache_[component].cells.begin(),
                                  resolutionCache_[component].cells.end(), seed)) {
                affected[component] = true;
                break;
            }
        }
    }

    std::vector<ResolvedComponent> nextCache;
    nextCache.reserve(resolutionCache_.size() + seeds.size());
    for (std::size_t i = 0; i < resolutionCache_.size(); ++i)
        if (!affected[i]) nextCache.push_back(std::move(resolutionCache_[i]));

    std::vector<bool> seen(cells_.size(), false);
    for (const int seed : seeds) {
        if (!cityMarked(seed) || seen[static_cast<std::size_t>(seed)]) continue;
        nextCache.push_back(resolveComponent(markedComponent(seed, seen)));
    }
    resolutionCache_ = std::move(nextCache);
    rebuildResolvedViews();
}

// ---- 河流（§8.1）----

MapEdgeRef MapEditorModel::canonicalRiverRef(const MapEdgeRef& ref) const {
    int cell = -1, edge = -1;
    const std::uint64_t key = geometry_.edgeKey(ref.cell, ref.edge);
    if (key != 0 && geometry_.edgeFromKey(key, cell, edge)) return {cell, edge};
    return ref;
}

bool MapEditorModel::riverEdgeLegal(const MapEdgeRef& ref) const {
    if (!validIndex(ref.cell) || ref.edge < 0 || ref.edge >= geometry_.neighborCount(ref.cell))
        return false;
    int a = -1, b = -1;
    geometry_.edgeCells(ref.cell, ref.edge, a, b);
    if (b < 0) return false;  // 地图边界边：河边必须有第二个邻块
    return terrainAt(a) != MapTerrain::Sea && terrainAt(b) != MapTerrain::Sea;
}

void MapEditorModel::removeRiversAtCell(int cell) {
    std::vector<MapEdgeRef> kept;
    kept.reserve(rivers_.size());
    for (const MapEdgeRef& ref : rivers_) {
        int a = -1, b = -1;
        geometry_.edgeCells(ref.cell, ref.edge, a, b);
        if (a == cell || b == cell) continue;  // 该格变海 → 这条河会临海
        kept.push_back(ref);
    }
    rivers_ = std::move(kept);
}

bool MapEditorModel::riverMarked(int cell, int edge) const {
    if (!validIndex(cell) || edge < 0 || edge >= geometry_.neighborCount(cell)) return false;
    const MapEdgeRef ref = canonicalRiverRef({cell, edge});
    return std::binary_search(rivers_.begin(), rivers_.end(), ref, lessEdgeRef);
}

bool MapEditorModel::setRiver(int cell, int edge, bool marked) {
    discardRiverStroke();  // 直接置/清一条边是"其它编辑操作"
    return applyRiverEdge(cell, edge, marked);
}

bool MapEditorModel::applyRiverEdge(int cell, int edge, bool marked) {
    if (!validIndex(cell) || edge < 0 || edge >= geometry_.neighborCount(cell)) return false;
    const MapEdgeRef ref = canonicalRiverRef({cell, edge});
    const auto it = std::lower_bound(rivers_.begin(), rivers_.end(), ref, lessEdgeRef);
    const bool present = it != rivers_.end() && sameEdgeRef(*it, ref);
    if (present == marked) return false;
    if (marked && !riverEdgeLegal(ref)) {
        int a = -1, b = -1;
        geometry_.edgeCells(ref.cell, ref.edge, a, b);
        warnings_.push_back(b < 0 ? "河不能落在地图边界边上（已拒绝）"
                                  : "河边两侧必须都是陆地（已拒绝临海河）");
        return false;
    }
    const State before = batchActive_ ? State{} : snapshot();
    if (marked)
        rivers_.insert(it, ref);
    else
        rivers_.erase(it);
    if (batchActive_) {
        batchChanged_ = true;
    } else {
        lastCityMarkIncrease_ = 0;
        beginOperation(before);
    }
    return true;
}

int MapEditorModel::nearestRiverEdge(int cell, double wx, double wy) const {
    if (!validIndex(cell)) return -1;
    // 纯几何：该格**全部**边里离鼠标最近的一条（不预筛合法性——先取边，再由调用方判合法）。
    int best = -1;
    double bestDistance = 0.0;
    for (int k = 0; k < geometry_.neighborCount(cell); ++k) {
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
        if (!geometry_.cellEdge(cell, k, x0, y0, x1, y1)) continue;
        const double distance = pointSegmentDistance(wx, wy, x0, y0, x1, y1);
        if (best < 0 || distance < bestDistance) {
            best = k;
            bestDistance = distance;
        }
    }
    return best;
}

int MapEditorModel::paintRiverNearest(int cell, double wx, double wy) {
    const MapEdgeRef ref = nearestRiverRef(cell, wx, wy);
    if (ref.cell < 0) return 0;
    return setRiver(ref.cell, ref.edge, true) ? 1 : 0;
}

int MapEditorModel::eraseRiverNearest(int cell, double wx, double wy) {
    const MapEdgeRef ref = nearestRiverRef(cell, wx, wy);
    if (ref.cell < 0) return 0;
    return setRiver(ref.cell, ref.edge, false) ? 1 : 0;
}

MapEdgeRef MapEditorModel::nearestRiverRef(int cell, double wx, double wy) const {
    // 无距离阈值：落点所在格内离鼠标最近的边就是这一"唯一"的边（画/擦/主干选边共用）。
    // 不预筛合法性——取边在前，合法与否由调用方判定；不合法时**不会**退到更远的边。
    const int edge = nearestRiverEdge(cell, wx, wy);
    if (edge < 0) return {-1, 0};
    return canonicalRiverRef({cell, edge});
}

bool MapEditorModel::riverEdgeVertexKeys(const MapEdgeRef& edge, std::uint64_t& k0,
                                         std::uint64_t& k1) const {
    int v0 = -1;
    int v1 = -1;
    if (!geometry_.cellEdgeVertices(edge.cell, edge.edge, v0, v1)) return false;
    k0 = geometry_.vertexKey(edge.cell, v0);
    k1 = geometry_.vertexKey(edge.cell, v1);
    return k0 != 0 && k1 != 0;
}

void MapEditorModel::beginRiverStroke() {
    if (riverStrokeWaiting_) {
        // 上一轮不连通且用户选了"再画一轮"：保留采样集，本轮与它一起合并计算。
        riverStrokeWaiting_ = false;
        return;
    }
    riverStrokeEdges_.clear();
    riverStrokeEdgeCreated_.clear();
}

int MapEditorModel::paintRiverSample(int cell, double wx, double wy) {
    // 选边与普通画河/擦河完全同一口径：鼠标落点所在格内离鼠标最近的**唯一**一条边。
    const MapEdgeRef hit = nearestRiverRef(cell, wx, wy);
    if (hit.cell < 0) return 0;
    // 取边之后才判合法性：临海/地图边界边直接忽略（**不会**退到同格内更远的合法边）。
    if (!riverEdgeLegal(hit)) return 0;
    // 本次已采样过 → 去重（采样集按 (cell,edge) 升序，二分查找）。
    if (std::binary_search(riverStrokeEdges_.begin(), riverStrokeEdges_.end(), hit, lessEdgeRef))
        return 0;
    const bool created = applyRiverEdge(hit.cell, hit.edge, true);
    const auto pos =
        std::lower_bound(riverStrokeEdges_.begin(), riverStrokeEdges_.end(), hit, lessEdgeRef);
    riverStrokeEdgeCreated_.insert(riverStrokeEdgeCreated_.begin() +
                                       (pos - riverStrokeEdges_.begin()),
                                   created ? 1 : 0);
    riverStrokeEdges_.insert(pos, hit);
    // 旧河边被重新描到：也计入本次采样集（参与建图/主干计算），但不是"新画"，返回 0。
    return created ? 1 : 0;
}

MapEditorModel::RiverStrokeOutcome MapEditorModel::finishRiverStroke() {
    return settleRiverStroke(false);
}

MapEditorModel::RiverStrokeOutcome MapEditorModel::resolveRiverStrokePerComponent() {
    return settleRiverStroke(true);
}

void MapEditorModel::continueRiverStroke() { riverStrokeWaiting_ = true; }

void MapEditorModel::discardRiverStroke() {
    riverStrokeEdges_.clear();
    riverStrokeEdgeCreated_.clear();
    riverStrokeWaiting_ = false;
}

MapEditorModel::RiverStrokeOutcome MapEditorModel::settleRiverStroke(bool perComponent) {
    RiverStrokeOutcome outcome;
    if (riverStrokeEdges_.empty()) return outcome;

    // 采样集 → 图：顶点用密铺的规范顶点键，图边下标与"建了图的"采样边一一对应。
    std::vector<std::pair<int, int>> edges;
    edges.reserve(riverStrokeEdges_.size());
    std::vector<std::size_t> edgeSources;  // 图边下标 → riverStrokeEdges_ 下标
    edgeSources.reserve(riverStrokeEdges_.size());
    std::unordered_map<std::uint64_t, int> vertexIds;
    vertexIds.reserve(riverStrokeEdges_.size() * 2);
    const auto vertexId = [&](std::uint64_t key) {
        const auto it = vertexIds.find(key);
        if (it != vertexIds.end()) return it->second;
        const int id = static_cast<int>(vertexIds.size());
        vertexIds.emplace(key, id);
        return id;
    };
    for (std::size_t i = 0; i < riverStrokeEdges_.size(); ++i) {
        std::uint64_t k0 = 0;
        std::uint64_t k1 = 0;
        if (!riverEdgeVertexKeys(riverStrokeEdges_[i], k0, k1)) continue;
        edges.emplace_back(vertexId(k0), vertexId(k1));
        edgeSources.push_back(i);
    }

    const RiverTrunkGraph graph =
        buildRiverTrunkGraph(static_cast<int>(vertexIds.size()), std::move(edges));
    const RiverTrunkComponents components = findRiverTrunkComponents(graph);
    outcome.components = components.count;
    if (components.count == 0) {  // 所有采样边都取不到顶点键：不该发生，直接作废
        discardRiverStroke();
        return outcome;
    }
    if (components.count >= 2 && !perComponent) {
        // 不连通：先不结算（边都留着），由界面弹窗让用户选"再画一轮合并"或"按分量分别求"。
        riverStrokeWaiting_ = true;
        outcome.status = RiverStrokeStatus::Disconnected;
        return outcome;
    }

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(kRiverTrunkTimeLimitMs);
    std::vector<char> kept(graph.edges.size(), 0);
    for (int component = 0; component < components.count; ++component) {
        const RiverTrunkResult trunk =
            solveRiverTrunkComponent(graph, components, component, deadline);
        if (trunk.timedOut) outcome.timedOut = true;
        for (const int edge : trunk.edgeIndices) kept[static_cast<std::size_t>(edge)] = 1;
    }

    // 删掉"本次新画、但不在主干上"的边：被重新描到的旧河边只参与计算，永不删。松手时结算并入
    // 本次笔画批次（一次撤销）；弹窗里的异步结算自己开一个批次，避免每条删除各记一次撤销。
    const bool ownBatch = !batchActive_;
    if (ownBatch) beginBatch();
    for (std::size_t edge = 0; edge < graph.edges.size(); ++edge) {
        if (kept[edge]) continue;
        const std::size_t source = edgeSources[edge];
        if (!riverStrokeEdgeCreated_[source]) continue;
        const MapEdgeRef& ref = riverStrokeEdges_[source];
        if (applyRiverEdge(ref.cell, ref.edge, false)) ++outcome.removed;
    }
    if (ownBatch) endBatch();

    discardRiverStroke();
    outcome.status = RiverStrokeStatus::Resolved;
    return outcome;
}

MapDefinition MapEditorModel::toDefinition() const {
    MapDefinition definition;
    definition.cols = geometry_.cols;
    definition.rows = geometry_.rows;
    definition.tiling = geometry_.type;
    definition.terrain.reserve(cells_.size());
    for (std::size_t i = 0; i < cells_.size(); ++i) {
        const MapEditorCell& cell = cells_[i];
        // A resolved city can share its infrastructure cells with a mountain.
        // MapDefinition represents that combination as mountain terrain plus a
        // city record; unresolved marks remain city terrain for editor intent.
        if (cell.terrain == MapTerrain::City && cell.mountain && resolvedCityIds_[i] >= 0)
            definition.terrain.push_back(MapTerrain::Mountain);
        else
            definition.terrain.push_back(cell.terrain);
    }
    definition.cities = resolvedCities_;
    definition.rivers = rivers_;  // 恒为合法河（画河判合法 + 改海连带删除）
    return definition;
}

bool MapEditorModel::saveToFile(const std::string& path, std::string* err) const {
    return toDefinition().saveToFile(path, err);
}

}  // namespace lw::editor
