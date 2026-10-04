#pragma once

#include <string>
#include <vector>

#include "core/Config.h"
#include "world/MapDefinition.h"
#include "world/tiling/Tiling.h"

namespace lw::editor {

// Editable terrain. City is a first-class terrain value; resolved city ids are
// derived records for preview/export and never become runtime Map ids.
struct MapEditorCell {
    MapTerrain terrain = MapTerrain::Sea;
    bool mountain = false;

    bool operator==(const MapEditorCell&) const = default;
};

class MapEditorModel {
public:
    MapEditorModel() = default;
    MapEditorModel(TilingType tiling, int cols, int rows,
                   const Config::City& cityConfig = Config::City{});

    // Dimensions here are already the native/canonical domain dimensions.
    bool configureCanonical(TilingType tiling, int cols, int rows,
                            std::string* err = nullptr);
    bool loadDefinition(const MapDefinition& definition, std::string* err = nullptr);
    bool loadFromFile(const std::string& path, std::string* err = nullptr);
    void setCityConfig(const Config::City& cityConfig);
    const Config::City& cityConfig() const { return cityConfig_; }

    const TilingGeom& geometry() const { return geometry_; }
    TilingType tiling() const { return geometry_.type; }
    int cols() const { return geometry_.cols; }
    int rows() const { return geometry_.rows; }
    int cellCount() const { return geometry_.cellCount(); }

    const MapEditorCell& cell(int index) const;
    MapTerrain terrainAt(int index) const;
    bool cityMarked(int index) const;
    bool mountainMarked(int index) const;
    int resolvedCityIdAt(int index) const;
    const std::vector<MapCityDefinition>& resolvedCities() const { return resolvedCities_; }
    const std::vector<std::string>& warnings() const { return warnings_; }
    bool hasUnresolvedMarks() const { return !unresolvedMarks_.empty(); }
    int unresolvedMarkCount() const { return static_cast<int>(unresolvedMarks_.size()); }
    bool hasMountainCoastViolations() const {
        ensureMountainCoastViolations();
        return !mountainCoastViolations_.empty();
    }
    int mountainCoastViolationCount() const {
        ensureMountainCoastViolations();
        return static_cast<int>(mountainCoastViolations_.size());
    }

    // ---- 河流（河流系统 §8.1）：河是**边**属性，用"离点击位置最近的边"落笔 ----
    bool riverMarked(int cell, int edge) const;
    // 一次可撤销操作：置/清一条河边。置河要求"界内 + 非地图边界边 + 两侧地形都不是海"，
    // 不合法时拒绝并写入 warnings（不产生 undo 记录）。
    bool setRiver(int cell, int edge, bool marked = true);
    // 画/擦"离世界点 (wx,wy) 最近的边"：返回 0/1（是否改变）。取边在前、判合法在后。
    int paintRiverNearest(int cell, double wx, double wy);
    int eraseRiverNearest(int cell, double wx, double wy);
    // ---- 单主干笔画（2026-09-29 重做，旧"沿延伸端前进"实现整体替换）----
    // 适用范围不变：只在"河 + 画（非擦除）"下生效，选边口径仍是"鼠标落点所在格内离鼠标最近
    // 的那**唯一**一条边（无距离阈值、先取边后判合法、不合法不退到更远的边）"。实现改为
    // "按下只采样、松手才结算"：
    //   按下期间  每个落点取边，把**采样到的边**（新画的，或被重新描到的旧河边）实时画上并计入
    //             本次采样集（重复边去重）；交互前就存在、本次也描到的边不算"新画"。
    //   松手时    把采样集当成图。连通 → 求最长简单路径（限时 2s，超时退回多项式兜底路径）作为
    //             单主干，删掉**本次新画、但不在主干上**的边；不连通 → 返回 Disconnected，由界面
    //             弹窗让用户选"再画一轮合并"或"按分量分别求"。
    // 交互前就存在的河边：被重新描到的只参与建图/主干计算、**永不删除**；没描到的完全不参与。
    enum class RiverStrokeStatus {
        None,          // 本次交互没画出任何新边
        Resolved,      // 已结算（timedOut 表示用了限时兜底路径）
        Disconnected,  // 新增边集不连通：未结算，等用户选择
    };
    struct RiverStrokeOutcome {
        RiverStrokeStatus status = RiverStrokeStatus::None;
        bool timedOut = false;
        int components = 0;
        int removed = 0;
    };
    // 开始新一轮采样：上一轮不连通且用户选了"再画一轮"时保留采样集，与这一轮合并计算。
    void beginRiverStroke();
    // 一个落点的采样：返回 1 = 本次新画上一条边（旧河边被重新描到时返回 0，但同样计入采样集）。
    int paintRiverSample(int cell, double wx, double wy);
    // 松手结算。必须在 endBatch() 之前调用，这样"删枝"和本次笔画同属一次撤销。
    RiverStrokeOutcome finishRiverStroke();
    // 不连通弹窗里选"按分量分别求"：立即结算（每个连通分量各求一条主干）。
    RiverStrokeOutcome resolveRiverStrokePerComponent();
    // 不连通弹窗里选"再画一轮"：保留采样集，等下一次按下合并。
    void continueRiverStroke();
    // 其它编辑操作 / 撤销 / 读图 / 换图时调用：作废待合并笔迹（已画上的边保留）。
    void discardRiverStroke();
    bool riverStrokePending() const { return !riverStrokeEdges_.empty(); }
    // 本次采样到的边（升序去重）：它们接下来会参与主干计算，编辑器用靛蓝标出。
    const std::vector<MapEdgeRef>& riverStrokeEdges() const { return riverStrokeEdges_; }
    // 规范 (cell,edge)、升序、去重。**恒为合法河**：画河只落在两侧都是陆地的边上，且把某格改成
    // 海时会连带删掉该格上的河，因此不存在非法河。
    const std::vector<MapEdgeRef>& rivers() const { return rivers_; }

    // Each successful call is one undoable operation. No-op calls do not add history.
    bool paintCell(int index, MapTerrain terrain);
    bool setCityMark(int index, bool marked = true);
    int floodFillTerrain(int index, MapTerrain terrain);
    int floodFillCityMarks(int index, bool marked = true);
    // Group a drag stroke into one undoable operation. City resolution remains
    // immediate for every mutation inside the batch.
    void beginBatch();
    bool endBatch();
    bool batchActive() const { return batchActive_; }
    bool undo();
    bool canUndo() const { return !undo_.empty(); }
    // Number of city marks added by the most recent successful operation.
    // The editor uses this for the accidental large-operation confirmation.
    int lastCityMarkIncrease() const { return lastCityMarkIncrease_; }

    // Re-resolve all marks using the configured city shape table. This is useful
    // after changing a configuration and is also called by every edit operation.
    void resolveCities();

    // Returns fully native data. Unresolved city marks remain city terrain and
    // are reported through warnings(), so the editor's visible intent is kept.
    MapDefinition toDefinition() const;
    MapDefinition exportDefinition() const { return toDefinition(); }
    bool saveToFile(const std::string& path, std::string* err = nullptr) const;

private:
    struct State {
        std::vector<MapEditorCell> cells;
        std::vector<MapCityDefinition> cities;
        std::vector<int> cityIds;
        std::vector<int> unresolved;
        std::vector<int> mountainCoastViolations;
        std::vector<std::string> warnings;
        std::vector<MapEdgeRef> rivers;
    };

    struct ShapeCellOffset {
        int dr = 0;
        int dc = 0;
        int base = 0;
    };

    struct ShapeOffsetCacheEntry {
        double level = 0.0;
        int variant = 0;
        int anchorBase = 0;
        std::vector<ShapeCellOffset> cells;
    };

    struct ResolvedComponent {
        std::vector<int> cells;
        std::vector<MapCityDefinition> cities;
        std::vector<std::vector<int>> cityCells;
        std::vector<int> unresolved;
    };

    bool validIndex(int index) const;
    bool applyCell(int index, const MapEditorCell& next);
    // (cell,edge) 折到规范侧（越界/无邻居时原样返回）。
    MapEdgeRef canonicalRiverRef(const MapEdgeRef& ref) const;
    // 合法河边：界内 ∧ 非地图边界边 ∧ 两侧地形都不是海。
    bool riverEdgeLegal(const MapEdgeRef& ref) const;
    // 离 (wx,wy) 最近的边序号（cell 的**全部**边，纯几何、不预筛合法）；无 → -1。
    int nearestRiverEdge(int cell, double wx, double wy) const;
    // 光标落点给出的**唯一**一条河：nearestRiverEdge 折规范侧（无距离阈值、不预筛合法）。
    // 未命中 → {-1, 0}；合法性由调用方按"先取边、后判合法"的顺序处理。
    MapEdgeRef nearestRiverRef(int cell, double wx, double wy) const;
    // 边的两个端点规范顶点键（任一为 0 = 失败）。
    bool riverEdgeVertexKeys(const MapEdgeRef& edge, std::uint64_t& k0, std::uint64_t& k1) const;
    // setRiver 的主体（不触发"作废待合并笔迹"，供单主干采样/结算使用）。
    bool applyRiverEdge(int cell, int edge, bool marked);
    // 结算待合并笔迹：perComponent=true 时不连通的每个分量各求一条主干。
    RiverStrokeOutcome settleRiverStroke(bool perComponent);
    // 某格变成海时调用：删掉该格上的全部河边（否则它们会临海 → 非法）。
    void removeRiversAtCell(int cell);
    State snapshot() const;
    void restore(State state);
    void beginOperation(const State& before);
    void rebuildResolution();
    void rebuildResolution(const std::vector<int>& changedIndices);
    ResolvedComponent resolveComponent(const std::vector<int>& component) const;
    void rebuildResolvedViews();
    void rebuildMountainCoastViolations() const;
    void ensureMountainCoastViolations() const;
    std::vector<int> markedComponent(int start, std::vector<bool>& seen) const;
    std::vector<int> shapeCells(double level, int anchor, int variant) const;

    TilingGeom geometry_;
    Config::City cityConfig_;
    std::vector<MapEditorCell> cells_;
    std::vector<MapCityDefinition> resolvedCities_;
    std::vector<int> resolvedCityIds_;
    std::vector<int> unresolvedMarks_;
    mutable std::vector<int> mountainCoastViolations_;
    mutable bool mountainCoastViolationsDirty_ = true;
    std::vector<MapEdgeRef> rivers_;  // 规范、升序、去重；恒为合法河
    // 单主干笔画（2026-09-29 重做）：本次**采样到**的边（规范、升序、去重）——含本次新画的与被
    // 重新描到的旧河边；它们一起建图求主干。riverStrokeEdgeCreated_ 与之一一对应：true = 本次
    // 新画（不在主干上时会被删），false = 交互前就存在（只参与计算，永不删）。
    std::vector<MapEdgeRef> riverStrokeEdges_;
    std::vector<char> riverStrokeEdgeCreated_;
    bool riverStrokeWaiting_ = false;  // 不连通后选了"再画一轮"：下一次按下继续合并
    std::vector<std::string> warnings_;
    std::vector<State> undo_;
    mutable std::vector<ShapeOffsetCacheEntry> shapeOffsetCache_;
    std::vector<ResolvedComponent> resolutionCache_;
    int lastCityMarkIncrease_ = 0;
    State batchBefore_;
    bool batchActive_ = false;
    bool batchChanged_ = false;
    int batchCityMarkIncrease_ = 0;
};

}  // namespace lw::editor

namespace lw {
using MapEditorCell = editor::MapEditorCell;
using MapEditorModel = editor::MapEditorModel;
}  // namespace lw
