// test_mountain_render.cpp — 按格面积缩放山纹的 SDL 软件渲染回归。
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include <SDL.h>

#include "core/Config.h"
#include "render/Camera.h"
#include "render/MapRenderer.h"
#include "world/Map.h"

namespace {

TEST(MountainRender, BakesAndDrawsAllTilingScales) {
    ASSERT_EQ(SDL_Init(0), 0) << SDL_GetError();
    SDL_Surface* target = SDL_CreateRGBSurfaceWithFormat(0, 800, 600, 32, SDL_PIXELFORMAT_RGBA32);
    ASSERT_NE(target, nullptr) << SDL_GetError();
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(target);
    ASSERT_NE(renderer, nullptr) << SDL_GetError();

    const lw::Config cfg = lw::Config::loadFromJson("{}");
    const lw::TilingType types[] = {
        lw::TilingType::Square,    lw::TilingType::Hex,       lw::TilingType::Tri,
        lw::TilingType::Arch33336, lw::TilingType::Arch33434, lw::TilingType::Arch3464,
        lw::TilingType::Arch3636,  lw::TilingType::Arch31212, lw::TilingType::Arch4612,
        lw::TilingType::Arch488,   lw::TilingType::Laves3636, lw::TilingType::Laves31212,
        lw::TilingType::Laves4612, lw::TilingType::Laves488,   lw::TilingType::Laves33434,
        lw::TilingType::Laves33336, lw::TilingType::Laves3464};
    std::vector<std::array<int, 3>> colors(9, {100, 100, 100});
    std::vector<std::array<int, 3>> tileColors(lw::kFactionTotal, {0, 0, 0});
    for (auto& color : tileColors) color = {160, 160, 160};

    for (const lw::TilingType type : types) {
        lw::Config::Map mapConfig = cfg.map;
        mapConfig.width = 48;
        mapConfig.height = 48;
        mapConfig.tiling = lw::tilingName(type);
        lw::Map map;
        map.configure(mapConfig);
        for (int idx = 0; idx < map.cellCount(); ++idx) {
            map.atIndex(idx).terrain = lw::MapTerrain::Land;
            map.atIndex(idx).terrain = lw::MapTerrain::Mountain;
            map.atIndex(idx).belongi = 1;
        }
        lw::render::Camera camera;
        camera.configure(lw::math::ScreenTransform{15.0, 0, map.worldHeight()}, 800, 600,
                         map.worldWidth(), map.worldHeight());
        {
            lw::render::MapRenderer mapRenderer(renderer, camera, cfg.render.mountain, cfg.render.river);
            mapRenderer.bake(colors);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            mapRenderer.draw(map, tileColors);
            SDL_RenderPresent(renderer);
        }
        EXPECT_EQ(SDL_GetError(), std::string()) << lw::tilingName(type);
        SDL_ClearError();
    }

    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(target);
    SDL_Quit();
}

// 回归（用户实测"按格面积平方根缩放，但现在有的不能生效"）：**同一个渲染器**先画一张图、
// 再画另一张图，档位表必须按新图的格面积集合重烘。旧实现只在首次绘制时烘焙、之后永久早退 →
// 换图（尤其换密铺）后沿用上一张图的档位，新图上的缩放看着像没生效。
TEST(MountainRender, RebakesScalesWhenMapChanges) {
    ASSERT_EQ(SDL_Init(0), 0) << SDL_GetError();
    SDL_Surface* target = SDL_CreateRGBSurfaceWithFormat(0, 800, 600, 32, SDL_PIXELFORMAT_RGBA32);
    ASSERT_NE(target, nullptr) << SDL_GetError();
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(target);
    ASSERT_NE(renderer, nullptr) << SDL_GetError();
    const lw::Config cfg = lw::Config::loadFromJson("{}");
    const std::vector<std::array<int, 3>> colors(9, {100, 100, 100});
    std::vector<std::array<int, 3>> tileColors(lw::kFactionTotal, {160, 160, 160});

    // 造一张该密铺的图：全陆地、每格都是山（绘制尺寸只由档位表 + cellPx 决定）。
    const auto makeMap = [&](lw::TilingType type, lw::render::Camera& camera) {
        lw::Config::Map mapConfig = cfg.map;
        mapConfig.width = 48;
        mapConfig.height = 48;
        mapConfig.tiling = lw::tilingName(type);
        lw::Map map;
        map.configure(mapConfig);
        for (int idx = 0; idx < map.cellCount(); ++idx) {
            map.atIndex(idx).terrain = lw::MapTerrain::Land;
            map.atIndex(idx).terrain = lw::MapTerrain::Mountain;
            map.atIndex(idx).belongi = 1;
        }
        camera.configure(lw::math::ScreenTransform{15.0, 0, map.worldHeight()}, 800, 600,
                         map.worldWidth(), map.worldHeight());
        return map;
    };

    lw::render::Camera camSquare;
    lw::Map square = makeMap(lw::TilingType::Square, camSquare);
    lw::render::MapRenderer mapRenderer(renderer, camSquare, cfg.render.mountain, cfg.render.river);
    mapRenderer.bake(colors);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    mapRenderer.draw(square, tileColors);
    SDL_RenderPresent(renderer);

    // 1) square：格面积恒 1 → 唯一档位 1.0。
    const std::vector<double> squareScales = mapRenderer.debugMountainScales();
    ASSERT_EQ(squareScales.size(), 1u);
    EXPECT_NEAR(squareScales[0], 1.0, 1e-9);

    // 2) 同一个渲染器换 arch_33434（三角 0.696 / 方 1.608）→ 必须重烘成两档，且口径不变。
    lw::render::Camera camArch;
    lw::Map arch = makeMap(lw::TilingType::Arch33434, camArch);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    mapRenderer.draw(arch, tileColors);
    SDL_RenderPresent(renderer);
    const std::vector<double> archScales = mapRenderer.debugMountainScales();
    // 期望值 = 图上所有格的 sqrt(格面积 / areaReference) 去重升序（口径由本用例锁死）。
    std::vector<double> expectedScales;
    for (int idx = 0; idx < arch.cellCount(); ++idx) {
        const double scale = std::sqrt(arch.geom().cellArea(idx) / cfg.render.mountain.areaReference);
        if (std::find_if(expectedScales.begin(), expectedScales.end(), [&](double v) {
                return std::fabs(v - scale) <= 1e-6;
            }) == expectedScales.end())
            expectedScales.push_back(scale);
    }
    std::sort(expectedScales.begin(), expectedScales.end());
    ASSERT_EQ(expectedScales.size(), 2u) << "arch_33434 应是两档（三角 / 方）";
    ASSERT_EQ(archScales.size(), expectedScales.size())
        << "换图后必须重烘档位表（旧实现会仍停在 square 的唯一档位）";
    for (std::size_t i = 0; i < archScales.size(); ++i)
        EXPECT_NEAR(archScales[i], expectedScales[i], 1e-9) << "第 " << i << " 档";

    // 3) 换回 square：同样要重烘（不是"只认第一次"）。
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    mapRenderer.draw(square, tileColors);
    SDL_RenderPresent(renderer);
    EXPECT_EQ(mapRenderer.debugMountainScales().size(), 1u);

    // 4) bake()（F5/F7 的势力色重烘路径）也要清掉档位表 → 下次绘制重烘。
    mapRenderer.releaseMountainScales();
    EXPECT_TRUE(mapRenderer.debugMountainScales().empty());

    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(target);
    SDL_Quit();
}

}  // namespace
