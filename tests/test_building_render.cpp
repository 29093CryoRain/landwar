// test_building_render.cpp — 建筑渲染纯几何单测（render/BuildingRenderer::compute，mock 相机）。
// 覆盖 `.docs/建筑系统开发规格.md` §7 的渲染口径：尺寸公式（scale × cellPx，高按源纵横比）、
// 中心（格中心 + yOffset 经连续版 toScreenX/Y 投影）、幽灵与 ❌ 标记、方向箭头、视野剔除。
// 无需 SDL 渲染器（相机-only 构造；源图尺寸用 setSourceSizeForTest 模拟）。
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include "core/Config.h"
#include "render/BuildingRenderer.h"
#include "render/Camera.h"
#include "world/Map.h"
#include "TestUtil.h"

namespace {

using namespace lw;

struct BuildingRenderFixture {
    Config cfg;
    Map map;
    render::Camera cam;
    render::BuildingRenderer renderer;

    BuildingRenderFixture() : renderer(cam) {  // 相机-only 构造（无 SDL 渲染器）
        map.configure(cfg.map);
        cam.configure(math::ScreenTransform{15.0, 600, 95}, 2175, 1425, 105, 95);
        // 模拟贴图源尺寸（无 SDL 时 bake 不加载，compute 需要纵横比 → 用测试钩子）。
        for (int t = 0; t < kBuildingTypeCount; ++t)
            renderer.setSourceSizeForTest(t, 84, 84);  // 临时资产 84×84 方图
        renderer.setInvalidSourceSizeForTest(128, 128);
    }
    int cell(int x, int y) { return lwtest::cellIndex(map, x, y); }
};

// 尺寸与中心：dstW = scale × cellPx（scale=1 → 正好一格），中心 = 格中心（scale 1、yOffset 0）。
TEST(BuildingRender, SizeAndCenterFollowCellPx) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const double cellPx = f.cam.cellPx();
    const int c = f.cell(50, 50);
    ASSERT_GE(f.map.addBuilding(BuildingType::turret, 1, c, 0.0), 0);
    const auto frame = f.renderer.compute(f.map, f.cfg);
    ASSERT_EQ(frame.sprites.size(), 1u);
    const auto& s = frame.sprites[0];
    EXPECT_EQ(s.type, static_cast<int>(BuildingType::turret));
    EXPECT_EQ(s.colorIndex, 1);
    EXPECT_EQ(s.dstW, static_cast<int>(std::lround(1.0 * cellPx)));
    EXPECT_EQ(s.dstH, s.dstW) << "84×84 源图 → 方形；纵横比 1";
    double wx = 0.0, wy = 0.0;
    f.map.cellCenter(c, wx, wy);
    EXPECT_EQ(s.cx, static_cast<int>(std::lround(f.cam.toScreenX(wx))));
    EXPECT_EQ(s.cy, static_cast<int>(std::lround(f.cam.toScreenY(wy))));
}

// yOffset 与 scale：世界单位；yOffset 正 = 向上（世界 y 增大 = 屏幕 y 减小）。
TEST(BuildingRender, ScaleAndYOffsetAreWorldUnits) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    f.cfg.buildings[static_cast<size_t>(BuildingType::harbor)].scale = 0.5;
    f.cfg.buildings[static_cast<size_t>(BuildingType::harbor)].yOffset = 1.0;
    const int c = f.cell(50, 50);
    ASSERT_GE(f.map.addBuilding(BuildingType::harbor, 2, c, 0.0), 0);
    const auto frame = f.renderer.compute(f.map, f.cfg);
    ASSERT_EQ(frame.sprites.size(), 1u);
    const auto& s = frame.sprites[0];
    EXPECT_EQ(s.dstW, static_cast<int>(std::lround(0.5 * f.cam.cellPx())));
    double wx = 0.0, wy = 0.0;
    f.map.cellCenter(c, wx, wy);
    EXPECT_EQ(s.cy, static_cast<int>(std::lround(f.cam.toScreenY(wy + 1.0))));
}

// 幽灵 + ❌：幽灵按"玩家预放置"给半透明绘制项；invalidFlags=1 时叠一张 ❌（不 tint）。
TEST(BuildingRender, GhostAndInvalidMark) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const int ok = f.cell(50, 50);
    const int bad = f.cell(52, 50);
    const auto frame = f.renderer.compute(
        f.map, f.cfg, /*ghostCells=*/{ok, bad},
        /*ghostTypes=*/{static_cast<int>(BuildingType::turret), static_cast<int>(BuildingType::turret)},
        /*invalidFlags=*/{0, 1});
    EXPECT_EQ(frame.ghosts.size(), 2u);
    EXPECT_EQ(frame.invalidMarks.size(), 1u) << "只有不可建造的幽灵叠 ❌";
    // ❌ 中心 = 与幽灵同格中心（同 yOffset）；尺寸随 scale/cellPx（128×128 源图 → 方形）。
    EXPECT_EQ(frame.invalidMarks[0].cx, frame.ghosts[1].cx);
    EXPECT_EQ(frame.invalidMarks[0].cy, frame.ghosts[1].cy);
    EXPECT_EQ(frame.invalidMarks[0].type, -1);
}

// 方向箭头：以格中心为轴、尖端朝 angleRad；箭头长度随 cellPx（世界量 0.9 格）。
TEST(BuildingRender, DirectionArrowsAreWorldLen) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const int c = f.cell(50, 50);
    const auto frame = f.renderer.compute(f.map, f.cfg, {}, {}, {},
                                          {{c, 0.0, 3}, {c, kPi / 2.0, 3}});
    ASSERT_EQ(frame.arrows.size(), 2u);
    EXPECT_EQ(frame.arrows[0].type, -2) << "哨兵 = 方向箭头";
    EXPECT_EQ(frame.arrows[0].colorIndex, 3);
    EXPECT_EQ(frame.arrows[0].dstW, static_cast<int>(std::lround(0.9 * f.cam.cellPx())));
    EXPECT_DOUBLE_EQ(frame.arrows[1].angleRad, kPi / 2.0)
        << "箭头角度精确复现（不留量化精度损失）";
}

// 视野剔除：远处建筑不生成绘制项（MapRenderer/城市同款口径）。
TEST(BuildingRender, OffscreenBuildingsCulled) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 4.0);  // 高缩放 → 视野小
    const int near = f.cell(50, 50);
    const int far = f.cell(5, 5);
    ASSERT_GE(f.map.addBuilding(BuildingType::turret, 1, near, 0.0), 0);
    ASSERT_GE(f.map.addBuilding(BuildingType::turret, 1, far, 0.0), 0);
    const auto frame = f.renderer.compute(f.map, f.cfg);
    ASSERT_EQ(frame.sprites.size(), 1u) << "远处建筑应被剔除";
    double wx = 0.0, wy = 0.0;
    f.map.cellCenter(near, wx, wy);
    EXPECT_EQ(frame.sprites[0].cx, static_cast<int>(std::lround(f.cam.toScreenX(wx))))
        << "保留的是近处那一个";
}

// 拆除标记（规格 §6.6）：demolishMarkCells 里的每一格一张**整格大小**的白色 ❌；缺省不画。
TEST(BuildingRender, DemolishMarkIsOneCellBig) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const int c = f.cell(50, 50);
    // 默认（不传 demolishMarkCells）→ 无标记。
    EXPECT_TRUE(f.renderer.compute(f.map, f.cfg).demolishMarks.empty());
    const auto frame = f.renderer.compute(f.map, f.cfg, {}, {}, {}, {}, /*ghostOwner=*/0,
                                          /*demolishMarkCells=*/{c});
    ASSERT_EQ(frame.demolishMarks.size(), 1u);
    const auto& m = frame.demolishMarks[0];
    EXPECT_EQ(m.type, -1) << "复用 ❌ 哨兵（绘制时走红色纹理）";
    EXPECT_EQ(m.dstW, static_cast<int>(std::lround(f.cam.cellPx())));
    EXPECT_EQ(m.dstH, m.dstW) << "128×128 源图 → 方形";
    double wx = 0.0, wy = 0.0;
    f.map.cellCenter(c, wx, wy);
    EXPECT_EQ(m.cx, static_cast<int>(std::lround(f.cam.toScreenX(wx))));
    EXPECT_EQ(m.cy, static_cast<int>(std::lround(f.cam.toScreenY(wy))));
}

// 拆除标记与 ❌ 覆盖图是**两张独立列表**：拆除模式的悬停格不该被当成"不可建造的幽灵"。
TEST(BuildingRender, DemolishMarkIsSeparateFromInvalidMarks) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const int c = f.cell(50, 50);
    const auto frame = f.renderer.compute(f.map, f.cfg, {}, {}, {}, {}, 0, {c});
    EXPECT_TRUE(frame.invalidMarks.empty());
    EXPECT_TRUE(frame.ghosts.empty());
    EXPECT_EQ(frame.demolishMarks.size(), 1u);
}

// 拆除也支持拖拽多选（长期思路 §18"拆除交互与建筑一致"）：多格各一张标记。
TEST(BuildingRender, DemolishMarksForMultipleCells) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const int a = f.cell(50, 50);
    const int b = f.cell(51, 50);
    const auto frame = f.renderer.compute(f.map, f.cfg, {}, {}, {}, {}, 0, {a, b});
    ASSERT_EQ(frame.demolishMarks.size(), 2u);
    EXPECT_NE(frame.demolishMarks[0].cx, frame.demolishMarks[1].cx);
    EXPECT_EQ(frame.demolishMarks[0].dstW, frame.demolishMarks[1].dstW);
}

// 墓碑（已拆除）不生成绘制项。
TEST(BuildingRender, TombstonesSkipped) {
    BuildingRenderFixture f;
    f.cam.zoomAt(2175.0 / 2, 1425.0 / 2, 2.0);
    const int c = f.cell(50, 50);
    const int id = f.map.addBuilding(BuildingType::turret, 1, c, 0.0);
    ASSERT_GE(id, 0);
    f.map.removeBuilding(id);
    const auto frame = f.renderer.compute(f.map, f.cfg);
    EXPECT_TRUE(frame.sprites.empty());
}

}  // namespace
