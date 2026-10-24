#include <gtest/gtest.h>

#include <cstdio>
#include <vector>

#include "editor/MapEditorModel.h"
#include "TestUtil.h"
#include "world/Map.h"

namespace {

std::vector<int> directShapeCells(const lw::TilingGeom& geometry,
                                  const lw::Config::City::Shape& shape, int anchor) {
    double ax = 0.0, ay = 0.0;
    geometry.cellCenter(anchor, ax, ay);
    std::vector<int> cells;
    cells.reserve(shape.cells.size());
    for (const auto& offset : shape.cells)
        cells.push_back(geometry.worldToCell(ax + offset.dx, ay + offset.dy));
    return cells;
}

TEST(MapEditorModel, PaintFillResolveAndUndoAreOperationLevel) {
    lw::editor::MapEditorModel model(lw::TilingType::Square, 4, 4, lwtest::loadCfg().city);
    EXPECT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), 16);
    EXPECT_EQ(model.floodFillCityMarks(0, true), 16);
    EXPECT_EQ(model.resolvedCities().size(), 6u);
    EXPECT_FALSE(model.hasUnresolvedMarks());
    EXPECT_TRUE(model.undo());
    EXPECT_FALSE(model.cityMarked(0));
    EXPECT_EQ(model.terrainAt(0), lw::MapTerrain::Land);
    EXPECT_EQ(model.resolvedCities().size(), 0u);
    EXPECT_TRUE(model.undo());
    EXPECT_EQ(model.terrainAt(0), lw::MapTerrain::Sea);

    // 海格不能直接画城市标记（地形层与城市层分离；不隐式把海改成陆地）。
    EXPECT_FALSE(model.setCityMark(0));
    ASSERT_TRUE(model.paintCell(0, lw::MapTerrain::Land));
    ASSERT_TRUE(model.setCityMark(0));
    EXPECT_EQ(model.terrainAt(0), lw::MapTerrain::Land);
    EXPECT_TRUE(model.cityMarked(0));
    EXPECT_FALSE(model.hasUnresolvedMarks());
}

TEST(MapEditorModel, ChoosesHighestFeasibleConfiguredShapeDeterministically) {
    const lw::Config cfg = lwtest::loadCfg();
    lw::editor::MapEditorModel model(lw::TilingType::Square, 3, 3, cfg.city);
    EXPECT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), 9);
    for (int i = 0; i < model.cellCount(); ++i) EXPECT_TRUE(model.setCityMark(i, true));
    ASSERT_FALSE(model.resolvedCities().empty());
    EXPECT_DOUBLE_EQ(model.resolvedCities().front().level, 9.0);
    EXPECT_EQ(model.resolvedCities().front().baseIndex, 4);
    EXPECT_FALSE(model.hasUnresolvedMarks());
}

TEST(MapEditorModel, NativeExportContainsTerrainAndResolvedCities) {
    lw::editor::MapEditorModel model(lw::TilingType::Square, 2, 2);
    ASSERT_TRUE(model.paintCell(0, lw::MapTerrain::Land));
    ASSERT_TRUE(model.setCityMark(0));
    const std::string path = lwtest::testArtifactPath("editor_export.landmap");
    ASSERT_TRUE(model.saveToFile(path));
    lw::MapDefinition loaded;
    std::string error;
    ASSERT_TRUE(lw::MapDefinition::loadFromFile(path, loaded, &error)) << error;
    EXPECT_EQ(loaded.terrain, model.toDefinition().terrain);
    EXPECT_EQ(loaded.cities.size(), model.resolvedCities().size());
    std::remove(path.c_str());
}

TEST(MapEditorModel, LargeCityOperationIsMeasuredAndCityTerrainIsExported) {
    lw::editor::MapEditorModel model(lw::TilingType::Square, 8, 4, lwtest::loadCfg().city);
    ASSERT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), 32);
    ASSERT_EQ(model.floodFillCityMarks(0, true), 32);
    EXPECT_EQ(model.lastCityMarkIncrease(), 32);
    EXPECT_FALSE(model.hasUnresolvedMarks());

    const lw::MapDefinition definition = model.toDefinition();
    ASSERT_EQ(definition.terrain.size(), 32u);
    for (const auto terrain : definition.terrain) EXPECT_EQ(terrain, lw::MapTerrain::Land);
    EXPECT_FALSE(definition.cities.empty());
    EXPECT_TRUE(definition.cityMarks.empty());
}

TEST(MapEditorModel, CoastalMountainsAreReportedAndRemainMountainOnExport) {
    lw::editor::MapEditorModel model(lw::TilingType::Square, 3, 3);
    ASSERT_TRUE(model.paintCell(4, lw::MapTerrain::Mountain));
    EXPECT_EQ(model.mountainCoastViolationCount(), 1);
    const lw::MapDefinition definition = model.toDefinition();
    EXPECT_EQ(definition.terrain[4], lw::MapTerrain::Mountain);
}

TEST(MapEditorModel, UnresolvedCityMarksRemainCityOnExport) {
    lw::Config::City cityConfig;
    auto& squareSet = cityConfig.sets[static_cast<std::size_t>(lw::TilingType::Square)];
    squareSet.levels = {2.0};
    squareSet.shapes.resize(1);
    squareSet.shapes[0].cells = {{0.0, 0.0}, {1.0, 0.0}};
    squareSet.shapeLevelIndex = {0};

    lw::editor::MapEditorModel model(lw::TilingType::Square, 2, 2, cityConfig);
    ASSERT_TRUE(model.paintCell(0, lw::MapTerrain::Land));
    ASSERT_TRUE(model.setCityMark(0));
    ASSERT_TRUE(model.hasUnresolvedMarks());
    EXPECT_EQ(model.toDefinition().terrain[0], lw::MapTerrain::Land);
    ASSERT_EQ(model.toDefinition().cityMarks.size(), 1u);
    EXPECT_EQ(model.toDefinition().cityMarks[0], 0);
}

TEST(MapEditorModel, CityAndMountainShareCellAndSurviveExport) {
    const lw::Config cfg = lwtest::loadCfg();
    lw::editor::MapEditorModel model(lw::TilingType::Square, 2, 2, cfg.city);
    ASSERT_TRUE(model.paintCell(0, lw::MapTerrain::Mountain));
    ASSERT_TRUE(model.setCityMark(0));
    EXPECT_EQ(model.terrainAt(0), lw::MapTerrain::Mountain);
    EXPECT_TRUE(model.mountainMarked(0));
    EXPECT_TRUE(model.cityMarked(0));
    ASSERT_GE(model.resolvedCityIdAt(0), 0);

    const lw::MapDefinition definition = model.toDefinition();
    EXPECT_EQ(definition.terrain[0], lw::MapTerrain::Mountain);
    ASSERT_EQ(definition.cities.size(), 1u);

    lw::Map map;
    map.configureCanonical(lw::TilingType::Square, 2, 2);
    map.setCityConfig(cfg.city);
    std::string error;
    ASSERT_TRUE(map.loadFromDefinition(definition, &error)) << error;
    EXPECT_TRUE(lwtest::cellIsMountain(map.atIndex(0)));
    EXPECT_GE(map.atIndex(0).cityId, 0);
}

// 新建/切换密铺后的空白状态统一为全海（编辑器启动路径依赖这条不变量，不再出现"方格全陆"）。
TEST(MapEditorModel, FreshModelIsAllSeaForEveryTiling) {
    for (const lw::TilingType tiling :
         {lw::TilingType::Square, lw::TilingType::Hex, lw::TilingType::Tri}) {
        lw::editor::MapEditorModel model(tiling, 4, 4);
        ASSERT_GT(model.cellCount(), 0) << "tiling " << static_cast<int>(tiling);
        for (int index = 0; index < model.cellCount(); ++index)
            ASSERT_EQ(model.terrainAt(index), lw::MapTerrain::Sea)
                << "tiling " << static_cast<int>(tiling) << " cell " << index;
        EXPECT_TRUE(model.rivers().empty());
    }
}

// ---- 河流工具（河流系统 §8.1/§8.2，R5）----

// 4×4 全陆地：格 0=(0,0)，边 3=右邻格 1，边 0=上邻格 4，边 1/2 是地图边界边。
lw::editor::MapEditorModel riverModel() {
    lw::editor::MapEditorModel model(lw::TilingType::Square, 4, 4);
    EXPECT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), 16);
    return model;
}

TEST(MapEditorModel, RiverSetRejectsBoundarySeaAndOutOfRange) {
    lw::editor::MapEditorModel model = riverModel();
    // 合法：内部边
    EXPECT_TRUE(model.setRiver(0, 3));
    EXPECT_TRUE(model.riverMarked(0, 3));
    EXPECT_TRUE(model.riverMarked(1, 2));  // 对侧格同一条边
    EXPECT_FALSE(model.setRiver(0, 3));    // 重复置 → no-op
    EXPECT_EQ(model.rivers().size(), 1u);
    // 地图边界边（格 0 的下边/左边）拒绝
    EXPECT_FALSE(model.setRiver(0, 1));
    EXPECT_FALSE(model.setRiver(0, 2));
    // 越界拒绝
    EXPECT_FALSE(model.setRiver(-1, 0));
    EXPECT_FALSE(model.setRiver(0, 99));
    EXPECT_FALSE(model.setRiver(model.cellCount(), 0));
    // 把格 1 改成海 → 该格上的河 (0,3) 被一并删除（不留下非法河）
    ASSERT_TRUE(model.paintCell(1, lw::MapTerrain::Sea));
    EXPECT_FALSE(model.riverMarked(0, 3));
    EXPECT_TRUE(model.rivers().empty());
    EXPECT_FALSE(model.setRiver(0, 3));  // (0,3) 现在临海 → 拒绝
    EXPECT_FALSE(model.setRiver(1, 0));  // 格 1 自身是海 → 它的边一律临海
    EXPECT_TRUE(model.setRiver(0, 0));   // 另一条内部边（邻格 4）仍合法
    EXPECT_EQ(model.rivers().size(), 1u);
}

TEST(MapEditorModel, LandToSeaDeletesItsRivers) {
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.setRiver(0, 3));  // 与格 1 相邻
    ASSERT_TRUE(model.setRiver(0, 0));  // 与格 4 相邻
    ASSERT_TRUE(model.paintCell(1, lw::MapTerrain::Sea));
    EXPECT_FALSE(model.riverMarked(0, 3));  // 格 1 上的河被删
    EXPECT_TRUE(model.riverMarked(0, 0));   // 不相邻的河保留
    ASSERT_EQ(model.toDefinition().rivers.size(), 1u);
    EXPECT_EQ(model.toDefinition().rivers.front(), (lw::MapEdgeRef{0, 0}));
    // 改回陆地不会凭空恢复被删的河。
    ASSERT_TRUE(model.paintCell(1, lw::MapTerrain::Land));
    EXPECT_FALSE(model.riverMarked(0, 3));
    EXPECT_EQ(model.rivers().size(), 1u);
}

TEST(MapEditorModel, RiverUndoRestoresPreviousEdgeSet) {
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.setRiver(0, 3));
    ASSERT_TRUE(model.setRiver(0, 0));
    EXPECT_EQ(model.rivers().size(), 2u);
    ASSERT_TRUE(model.undo());
    EXPECT_EQ(model.rivers().size(), 1u);
    EXPECT_TRUE(model.riverMarked(0, 3));
    EXPECT_FALSE(model.riverMarked(0, 0));
    ASSERT_TRUE(model.undo());
    EXPECT_TRUE(model.rivers().empty());
    // 陆地改海时连带删除的河随 undo 一起复原（地形也复原）。
    ASSERT_TRUE(model.setRiver(0, 3));
    ASSERT_TRUE(model.paintCell(1, lw::MapTerrain::Sea));
    EXPECT_FALSE(model.riverMarked(0, 3));
    ASSERT_TRUE(model.undo());
    EXPECT_TRUE(model.riverMarked(0, 3));
    EXPECT_EQ(model.terrainAt(1), lw::MapTerrain::Land);
}

TEST(MapEditorModel, RiverPaintNearestPicksClosestEdgeAndBatches) {
    lw::editor::MapEditorModel model = riverModel();
    const lw::TilingGeom& g = model.geometry();
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
    ASSERT_TRUE(g.cellEdge(0, 3, x0, y0, x1, y1));  // 格 0 的右边 x=1，y∈[0,1]
    // 靠近该边 → 命中"最近边"并画上（两条格谁持有都折到同一条规范边）
    EXPECT_EQ(model.paintRiverNearest(0, 0.98, 0.5), 1);
    EXPECT_TRUE(model.riverMarked(0, 3));
    EXPECT_EQ(model.paintRiverNearest(0, 0.98, 0.5), 0);  // 已存在 → no-op
    // 从对侧格、靠近同一条边 → 仍是同一条规范边（no-op）
    EXPECT_EQ(model.paintRiverNearest(1, 1.02, 0.5), 0);
    EXPECT_TRUE(model.riverMarked(1, 2));
    // 擦河：靠近同一条边 → 擦掉
    EXPECT_EQ(model.eraseRiverNearest(1, 1.02, 0.5), 1);
    EXPECT_FALSE(model.riverMarked(0, 3));
    // 拖拽 batch：一条拖拽 = 一次撤销
    model.beginBatch();
    model.paintRiverNearest(1, 2.02, 0.5);  // 格 1 右边（邻格 2）
    model.paintRiverNearest(2, 3.02, 0.5);  // 格 2 右边（邻格 3）
    ASSERT_TRUE(model.endBatch());
    EXPECT_EQ(model.rivers().size(), 2u);
    ASSERT_TRUE(model.undo());
    EXPECT_TRUE(model.rivers().empty());
}

TEST(MapEditorModel, RiverPaintNearestHasNoDistanceThreshold) {
    // 取消距离阈值（2026-09-28）：格内任意落点都给出该格唯一一条"最近边"，包括格心。
    lw::editor::MapEditorModel model(lw::TilingType::Hex, 4, 4);
    ASSERT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), model.cellCount());
    const int cell = model.geometry().cellIndexAt(2, 2, 0);
    ASSERT_GE(cell, 0);
    double cx = 0.0, cy = 0.0;
    model.geometry().cellCenter(cell, cx, cy);
    // 格心仍能命中（阈值取消后不再区分"太远"）；具体命中哪条边由最近距离决定。
    EXPECT_EQ(model.paintRiverNearest(cell, cx, cy), 1);
    EXPECT_EQ(model.rivers().size(), 1u);
}

TEST(MapEditorModel, RiverHitOnIllegalEdgeDoesNotFallBack) {
    // 先取边、后判合法（2026-09-28）：取到的是鼠标落点唯一一条边；不合法就丢弃，不退到更远的边。
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.paintCell(1, lw::MapTerrain::Sea));  // 格 0 的右边 (0,3) 变临海
    // 鼠标压在 (0,3) 中点附近：取边得到 (0,3)，合法性判定拒绝，且不改画到更远的 (0,0)。
    EXPECT_EQ(model.paintRiverNearest(0, 0.98, 0.5), 0);
    EXPECT_FALSE(model.riverMarked(0, 3));
    EXPECT_FALSE(model.riverMarked(0, 0));
    EXPECT_TRUE(model.rivers().empty());
    // 地图边界边同理：压在边界边附近不会退到内边。
    EXPECT_EQ(model.paintRiverNearest(0, 0.5, 0.02), 0);
    EXPECT_TRUE(model.rivers().empty());
}

TEST(MapEditorModel, RiverLoadExportRoundTripKeepsLegalEdges) {
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.setRiver(0, 3));
    ASSERT_TRUE(model.setRiver(0, 0));
    const lw::MapDefinition definition = model.toDefinition();

    lw::editor::MapEditorModel reloaded(lw::TilingType::Square, 4, 4);
    std::string error;
    ASSERT_TRUE(reloaded.loadDefinition(definition, &error)) << error;
    EXPECT_TRUE(reloaded.riverMarked(0, 3));
    EXPECT_TRUE(reloaded.riverMarked(0, 0));
    EXPECT_EQ(reloaded.toDefinition().rivers, definition.rivers);
}

TEST(MapEditorModel, RiverLoadRejectsIllegalRiverDefinition) {
    // 编辑器不再宽松载入非法河：含临海河的 MapDefinition 直接被 validate() 拒绝。
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.setRiver(0, 3));
    lw::MapDefinition definition = model.toDefinition();
    definition.terrain[1] = lw::MapTerrain::Sea;  // 让该河临海（终态非法）
    lw::editor::MapEditorModel reloaded(lw::TilingType::Square, 4, 4);
    std::string error;
    EXPECT_FALSE(reloaded.loadDefinition(definition, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(reloaded.rivers().empty());  // 失败不改动模型
}

// ---- 单主干笔画（2026-09-29 重做：按下只采样、松手才结算成最长简单路径）----
// 4×4 方格 (r,c)：格 index = r*4+c；k0 = 下边(y=r+1)、k1 = 上边(y=r)、k2 = 左边(x=c)、
// k3 = 右边(x=c+1)。
namespace trunk {

// 用"格内离鼠标最近的边"命中指定 (cell, edge)：取该边中点当落点，必命中且唯一。
int sampleEdge(lw::editor::MapEditorModel& model, int cell, int edge) {
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
    if (!model.geometry().cellEdge(cell, edge, x0, y0, x1, y1)) return 0;
    return model.paintRiverSample(cell, (x0 + x1) * 0.5, (y0 + y1) * 0.5);
}

// T 形：y=2 上 x∈[0,3] 的三条边组成主干，格 9 的右边（x=2, y∈[2,3]）是挂在中间顶点上的分支。
constexpr int kTrunkLeft = 4;    // cell(1,0) k0：y=2, x∈[0,1]
constexpr int kTrunkMid = 5;     // cell(1,1) k0：y=2, x∈[1,2]
constexpr int kTrunkRight = 6;   // cell(1,2) k0：y=2, x∈[2,3]
constexpr int kBranch = 9;       // cell(2,1) k3：x=2, y∈[2,3]

}  // namespace trunk

TEST(MapEditorModel, RiverStrokeKeepsLongestTrunkAndDropsBranches) {
    lw::editor::MapEditorModel model = riverModel();
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, trunk::kTrunkLeft, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, trunk::kTrunkMid, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, trunk::kTrunkRight, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, trunk::kBranch, 3), 1);
    EXPECT_EQ(model.rivers().size(), 4u);  // 按下期间全部实时画上

    const auto outcome = model.finishRiverStroke();
    EXPECT_EQ(outcome.status, lw::editor::MapEditorModel::RiverStrokeStatus::Resolved);
    EXPECT_FALSE(outcome.timedOut);
    EXPECT_EQ(outcome.components, 1);
    EXPECT_EQ(outcome.removed, 1);  // 分支不在最长简单路径上
    EXPECT_EQ(model.rivers().size(), 3u);
    EXPECT_TRUE(model.riverMarked(trunk::kTrunkLeft, 0));
    EXPECT_TRUE(model.riverMarked(trunk::kTrunkMid, 0));
    EXPECT_TRUE(model.riverMarked(trunk::kTrunkRight, 0));
    EXPECT_FALSE(model.riverMarked(trunk::kBranch, 3));
    EXPECT_FALSE(model.riverStrokePending());
    model.endBatch();
    // 整轮（采样 + 删枝）是一次撤销。
    ASSERT_TRUE(model.undo());
    EXPECT_TRUE(model.rivers().empty());
}

TEST(MapEditorModel, RiverStrokeResampledOldEdgeJoinsGraphButIsKept) {
    // 重新描到的旧河边：计入本次采样集（参与建图/主干计算），但永不删除。
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.setRiver(trunk::kTrunkMid, 0));  // 交互前就存在的是**中间**那条边
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, trunk::kTrunkLeft, 0), 1);
    EXPECT_EQ(trunk::sampleEdge(model, trunk::kTrunkMid, 0), 0);  // 重新描到旧河：不是新画
    ASSERT_EQ(trunk::sampleEdge(model, trunk::kTrunkRight, 0), 1);
    EXPECT_TRUE(model.riverStrokePending());  // 旧河也计入采样集
    // 旧河进图 → 三条边连通成一条链；若旧河不参与，左右两条会判不连通。
    const auto outcome = model.finishRiverStroke();
    EXPECT_EQ(outcome.status, lw::editor::MapEditorModel::RiverStrokeStatus::Resolved);
    EXPECT_EQ(outcome.components, 1);
    EXPECT_EQ(outcome.removed, 0);
    EXPECT_EQ(model.rivers().size(), 3u);
    EXPECT_TRUE(model.riverMarked(trunk::kTrunkMid, 0));
    model.endBatch();
}

TEST(MapEditorModel, RiverStrokeKeepsResampledOldBranchAndDropsNewBranch) {
    // 同一次结算里：不在主干上的**新**分支被删，不在主干上的**旧**分支保留。
    // 主干 = y=2 上 x∈[0,4] 的四条边（唯一最长简单路径）；两条 1 段分支都挂在它的中间顶点上。
    lw::editor::MapEditorModel model = riverModel();
    const int chain0 = 4;  // cell(1,0) k0：y=2, x∈[0,1]
    const int chain1 = 5;  // cell(1,1) k0：y=2, x∈[1,2]
    const int chain2 = 6;  // cell(1,2) k0：y=2, x∈[2,3]
    const int chain3 = 7;  // cell(1,3) k0：y=2, x∈[3,4]
    const int oldBranch = 5;   // cell(1,1) k3：x=2, y∈[1,2]（旧分支，向上）
    const int newBranch = 9;   // cell(2,1) k3：x=2, y∈[2,3]（新分支，向下）
    ASSERT_TRUE(model.setRiver(oldBranch, 3));
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, chain0, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, chain1, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, chain2, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, chain3, 0), 1);
    EXPECT_EQ(trunk::sampleEdge(model, oldBranch, 3), 0);  // 重新描到旧分支
    ASSERT_EQ(trunk::sampleEdge(model, newBranch, 3), 1);  // 新分支

    const auto outcome = model.finishRiverStroke();
    EXPECT_EQ(outcome.status, lw::editor::MapEditorModel::RiverStrokeStatus::Resolved);
    EXPECT_EQ(outcome.components, 1);
    EXPECT_EQ(outcome.removed, 1);                      // 只删新分支
    EXPECT_TRUE(model.riverMarked(oldBranch, 3));       // 旧分支保留
    EXPECT_FALSE(model.riverMarked(newBranch, 3));      // 新分支被删
    EXPECT_EQ(model.rivers().size(), 5u);               // 主干 4 条 + 旧分支
    model.endBatch();
}

TEST(MapEditorModel, RiverStrokeDisconnectedAsksAndMergesAcrossRounds) {
    lw::editor::MapEditorModel model = riverModel();
    const int firstEdge = 0;   // cell(0,0) k0：y=1, x∈[0,1]
    const int secondEdge = 10; // cell(2,2) k0：y=3, x∈[2,3]
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, firstEdge, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, secondEdge, 0), 1);

    const auto first = model.finishRiverStroke();
    EXPECT_EQ(first.status, lw::editor::MapEditorModel::RiverStrokeStatus::Disconnected);
    EXPECT_EQ(first.components, 2);
    EXPECT_EQ(first.removed, 0);
    EXPECT_EQ(model.rivers().size(), 2u);  // 不连通时先不结算，边都留着
    EXPECT_TRUE(model.riverStrokePending());
    model.endBatch();

    // 弹窗选"再画一轮"：下一次按下与上一轮合并计算。
    model.continueRiverStroke();
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, 4, 3), 1);  // x=1, y∈[1,2]
    ASSERT_EQ(trunk::sampleEdge(model, 5, 0), 1);  // y=2, x∈[1,2]
    ASSERT_EQ(trunk::sampleEdge(model, 9, 3), 1);  // x=2, y∈[2,3]
    const auto second = model.finishRiverStroke();
    EXPECT_EQ(second.status, lw::editor::MapEditorModel::RiverStrokeStatus::Resolved);
    EXPECT_EQ(second.components, 1);
    EXPECT_EQ(second.removed, 0);  // 两轮合并后正好是一条 5 段的长链
    EXPECT_EQ(model.rivers().size(), 5u);
    EXPECT_FALSE(model.riverStrokePending());
    model.endBatch();
}

TEST(MapEditorModel, RiverStrokePerComponentSettlementKeepsEachComponent) {
    lw::editor::MapEditorModel model = riverModel();
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, 0, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, 10, 0), 1);
    const auto first = model.finishRiverStroke();
    ASSERT_EQ(first.status, lw::editor::MapEditorModel::RiverStrokeStatus::Disconnected);
    model.endBatch();

    // 弹窗选"按分量分别求"：每个连通分量各求一条主干（这里各只有一条边）。
    const auto settled = model.resolveRiverStrokePerComponent();
    EXPECT_EQ(settled.status, lw::editor::MapEditorModel::RiverStrokeStatus::Resolved);
    EXPECT_EQ(settled.components, 2);
    EXPECT_EQ(settled.removed, 0);
    EXPECT_EQ(model.rivers().size(), 2u);
    EXPECT_FALSE(model.riverStrokePending());
}

TEST(MapEditorModel, RiverStrokeIllegalEdgeIsIgnoredWithoutFallback) {
    // 选边口径不变：先取落点唯一一条边，再判合法；不合法就忽略，不退到更远的边。
    lw::editor::MapEditorModel model = riverModel();
    ASSERT_TRUE(model.paintCell(1, lw::MapTerrain::Sea));  // 格 0 的右边 (0,3) 变临海
    model.beginBatch();
    model.beginRiverStroke();
    EXPECT_EQ(trunk::sampleEdge(model, 0, 3), 0);  // 临海边 → 忽略
    EXPECT_EQ(model.rivers().size(), 0u);
    const auto outcome = model.finishRiverStroke();
    EXPECT_EQ(outcome.status, lw::editor::MapEditorModel::RiverStrokeStatus::None);
    model.endBatch();
}

TEST(MapEditorModel, RiverStrokeIsDiscardedByOtherEdits) {
    lw::editor::MapEditorModel model = riverModel();
    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, 0, 0), 1);
    ASSERT_EQ(trunk::sampleEdge(model, 10, 0), 1);
    const auto first = model.finishRiverStroke();
    ASSERT_EQ(first.status, lw::editor::MapEditorModel::RiverStrokeStatus::Disconnected);
    model.endBatch();

    // 其它编辑操作 → 作废待合并笔迹（已画的边保留，但不再参与后续合并）。
    model.paintCell(15, lw::MapTerrain::Mountain);
    EXPECT_FALSE(model.riverStrokePending());
    EXPECT_EQ(model.rivers().size(), 2u);

    model.beginBatch();
    model.beginRiverStroke();
    ASSERT_EQ(trunk::sampleEdge(model, 5, 0), 1);
    const auto second = model.finishRiverStroke();  // 只剩这一条新边 → 连通
    EXPECT_EQ(second.status, lw::editor::MapEditorModel::RiverStrokeStatus::Resolved);
    EXPECT_EQ(second.components, 1);
    EXPECT_EQ(model.rivers().size(), 3u);
    model.endBatch();
}

TEST(MapEditorModel, HexCityResolutionUsesPeriodicBlockCoordinates) {
    const lw::Config cfg = lwtest::loadCfg();
    lw::editor::MapEditorModel model(lw::TilingType::Hex, 24, 14, cfg.city);
    ASSERT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), model.cellCount());

    const auto* shape = cfg.city.setFor(lw::TilingType::Hex).shapeFor(3.0, 0);
    ASSERT_NE(shape, nullptr);
    const int anchor = model.geometry().cellIndexAt(6, 10, 0);
    const std::vector<int> expected = directShapeCells(model.geometry(), *shape, anchor);
    ASSERT_EQ(expected.size(), 3u);
    for (int index : expected) ASSERT_TRUE(model.setCityMark(index));

    ASSERT_EQ(model.resolvedCities().size(), 1u);
    EXPECT_EQ(model.resolvedCities()[0].baseIndex, anchor);
    EXPECT_FALSE(model.hasUnresolvedMarks());

    const std::string path = lwtest::testArtifactPath("editor_hex_city.landmap");
    std::string error;
    ASSERT_TRUE(model.saveToFile(path, &error)) << error;
    lw::Map map;
    map.setCityConfig(cfg.city);
    ASSERT_TRUE(map.loadFromLandmap(path, &error)) << error;
    EXPECT_EQ(map.totalCities(), 1);
    std::remove(path.c_str());
}

TEST(MapEditorModel, TriCityResolutionUsesPeriodicBlockCoordinates) {
    const lw::Config cfg = lwtest::loadCfg();
    lw::editor::MapEditorModel model(lw::TilingType::Tri, 24, 14, cfg.city);
    ASSERT_EQ(model.floodFillTerrain(0, lw::MapTerrain::Land), model.cellCount());

    const auto* shape = cfg.city.setFor(lw::TilingType::Tri).shapeFor(4.0, 1);
    ASSERT_NE(shape, nullptr);
    const int anchor = model.geometry().cellIndexAt(6, 10, 0);
    const std::vector<int> expected = directShapeCells(model.geometry(), *shape, anchor);
    ASSERT_EQ(expected.size(), 4u);
    for (int index : expected) ASSERT_TRUE(model.setCityMark(index));

    ASSERT_EQ(model.resolvedCities().size(), 1u);
    EXPECT_EQ(model.resolvedCities()[0].baseIndex, anchor);
    EXPECT_FALSE(model.hasUnresolvedMarks());

    const std::string path = lwtest::testArtifactPath("editor_tri_city.landmap");
    std::string error;
    ASSERT_TRUE(model.saveToFile(path, &error)) << error;
    lw::Map map;
    map.setCityConfig(cfg.city);
    ASSERT_TRUE(map.loadFromLandmap(path, &error)) << error;
    EXPECT_EQ(map.totalCities(), 1);
    std::remove(path.c_str());
}

TEST(MapEditorModel, TriShapeOrientationsUseExplicitVariants) {
    const lw::Config cfg = lwtest::loadCfg();
    lw::Map map;
    map.configureCanonical(lw::TilingType::Tri, 24, 14);
    map.setCityConfig(cfg.city);
    for (int index = 0; index < map.cellCount(); ++index) {
        map.atIndex(index).terrain = lw::MapTerrain::Land;
    }
    const int up = map.geom().cellIndexAt(6, 10, 0);
    const int down = map.geom().cellIndexAt(6, 10, 1);
    EXPECT_TRUE(map.canPlaceCity(4.0, up));
    EXPECT_TRUE(map.canPlaceCity(4.0, down));
    EXPECT_EQ(cfg.city.setFor(lw::TilingType::Tri).variantCount(4.0), 2);
}

}  // namespace
