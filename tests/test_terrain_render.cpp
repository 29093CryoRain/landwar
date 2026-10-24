// test_terrain_render.cpp — 地形波纹渲染（沼泽静态 / 海洋动态）的软件渲染回归。
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include <SDL.h>

#include "core/Config.h"
#include "render/Camera.h"
#include "render/MapRenderer.h"
#include "world/Map.h"

namespace {

using namespace lw;

struct Surface {
    SDL_Surface* surface = nullptr;
    ~Surface() {
        if (surface) SDL_FreeSurface(surface);
    }
};

bool anyPixelWithRedIn(const SDL_Surface* surface, int lo, int hi) {
    for (int y = 0; y < surface->h; ++y) {
        const auto* row = static_cast<const Uint8*>(surface->pixels)
                          + static_cast<std::size_t>(y) * surface->pitch;
        for (int x = 0; x < surface->w; ++x) {
            const auto* px = row + static_cast<std::size_t>(x) * 4;
            if (px[0] >= lo && px[0] <= hi && px[1] >= lo && px[1] <= hi && px[2] >= lo
                && px[2] <= hi)
                return true;
        }
    }
    return false;
}

bool anySeaWavePixel(const SDL_Surface* surface) {
    for (int y = 0; y < surface->h; ++y) {
        const auto* row = static_cast<const Uint8*>(surface->pixels)
                          + static_cast<std::size_t>(y) * surface->pitch;
        for (int x = 0; x < surface->w; ++x) {
            const auto* px = row + static_cast<std::size_t>(x) * 4;
            if (px[0] > 5 && px[1] > px[0] && px[2] > px[1]) return true;
        }
    }
    return false;
}

TEST(TerrainRender, SwampAndSeaWavesDrawAndSeaAnimates) {
    ASSERT_EQ(SDL_Init(0), 0) << SDL_GetError();
    Surface target;
    target.surface =
        SDL_CreateRGBSurfaceWithFormat(0, 480, 360, 32, SDL_PIXELFORMAT_RGBA32);
    ASSERT_NE(target.surface, nullptr) << SDL_GetError();
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(target.surface);
    ASSERT_NE(renderer, nullptr) << SDL_GetError();

    const Config cfg = Config::loadFromJson("{}");
    Map map;
    map.configureCanonical(TilingType::Square, 8, 8);
    for (int idx = 0; idx < map.cellCount(); ++idx) map.atIndex(idx).terrain = MapTerrain::Sea;
    for (int y = 2; y <= 4; ++y)
        for (int x = 2; x <= 4; ++x) {
            const int idx = y * map.width() + x;
            map.atIndex(idx).terrain = MapTerrain::Swamp;
            map.atIndex(idx).belongi = 1;
        }

    render::Camera camera;
    camera.configure(math::ScreenTransform{36.0, 0, map.worldHeight()}, 480, 360,
                     map.worldWidth(), map.worldHeight());
    std::vector<std::array<int, 3>> factionColors(9, {255, 255, 255});
    std::vector<std::array<int, 3>> tileColors(9, {40, 40, 40});
    tileColors[1] = {210, 210, 210};

    render::MapRenderer mapRenderer(renderer, camera, cfg.render.mountain, cfg.render.river,
                            cfg.render.swamp, cfg.render.sea);
    mapRenderer.bake(factionColors);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    mapRenderer.draw(map, tileColors, {}, 0.0);
    SDL_RenderPresent(renderer);

    // 沼泽格填色 210，波纹线 = 势力色 × colorDarken ≈ 20 → 必然同时存在亮/暗像素。
    EXPECT_TRUE(anyPixelWithRedIn(target.surface, 180, 240)) << "沼泽填色/波纹未绘制";
    EXPECT_TRUE(anyPixelWithRedIn(target.surface, 5, 60)) << "沼泽波纹线未绘制";
    // 海洋背景黑，半透明波纹仍保留灰蓝色的通道比例。
    EXPECT_TRUE(anySeaWavePixel(target.surface)) << "海洋波浪未绘制";

    // 动画只依赖模拟 tick：不同时刻的图案必须不同，且不消耗 RNG（渲染层不取 RNG）。
    std::vector<Uint32> first(static_cast<std::size_t>(target.surface->w * target.surface->h));
    const auto* pixels = static_cast<const Uint32*>(target.surface->pixels);
    std::copy(pixels, pixels + first.size(), first.begin());
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    mapRenderer.draw(map, tileColors, {}, 800.0);
    SDL_RenderPresent(renderer);
    const auto* after = static_cast<const Uint32*>(target.surface->pixels);
    bool changed = false;
    for (std::size_t i = 0; i < first.size() && !changed; ++i)
        changed = first[i] != after[i];
    EXPECT_TRUE(changed) << "海洋波浪应随模拟 tick 移动";

    // B(t) 取负向极值时，可见区域仍有波纹；局部留白是有限波纹的正常表现。
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    mapRenderer.draw(map, tileColors, {}, 1030.0);
    SDL_RenderPresent(renderer);
    EXPECT_TRUE(anySeaWavePixel(target.surface))
        << "B(t) 极小值时海洋波浪消失";

    SDL_DestroyRenderer(renderer);
    SDL_Quit();
}

TEST(TerrainRender, SeaWavesRenderForAllTilings) {
    ASSERT_EQ(SDL_Init(0), 0) << SDL_GetError();
    Surface target;
    target.surface = SDL_CreateRGBSurfaceWithFormat(0, 1024, 1024, 32, SDL_PIXELFORMAT_RGBA32);
    ASSERT_NE(target.surface, nullptr) << SDL_GetError();
    SDL_Renderer* renderer = SDL_CreateSoftwareRenderer(target.surface);
    ASSERT_NE(renderer, nullptr) << SDL_GetError();
    const Config cfg = Config::loadFromJson("{}");
    std::vector<std::array<int, 3>> factionColors(9, {255, 255, 255});
    std::vector<std::array<int, 3>> tileColors(9, {40, 40, 40});
    for (int i = 0; i < kTilingTypeCount; ++i) {
        const TilingType type = static_cast<TilingType>(i);
        Config::Map mapConfig = cfg.map;
        mapConfig.width = 48;
        mapConfig.height = 48;
        mapConfig.tiling = tilingName(type);
        Map map;
        map.configure(mapConfig);
        for (int idx = 0; idx < map.cellCount(); ++idx) {
            map.atIndex(idx).terrain = MapTerrain::Sea;
            map.atIndex(idx).belongi = 0;
        }
        render::Camera camera;
        camera.configure(math::ScreenTransform{8.0, 0, map.worldHeight()}, 1024, 1024,
                         map.worldWidth(), map.worldHeight());
        render::MapRenderer mapRenderer(renderer, camera, cfg.render.mountain, cfg.render.river,
                                        cfg.render.swamp, cfg.render.sea);
        mapRenderer.bake(factionColors);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        mapRenderer.draw(map, tileColors, {}, 0.0);
        SDL_RenderPresent(renderer);
        EXPECT_TRUE(anySeaWavePixel(target.surface))
            << "海洋波浪未绘制：" << tilingName(type);
    }
    SDL_DestroyRenderer(renderer);
    SDL_Quit();
}

class SeaPacketRender : public ::testing::Test {
protected:
    static constexpr int kSize = 640;
    Config cfg = Config::loadFromJson("{}");
    Surface target;
    SDL_Renderer* renderer = nullptr;
    render::Camera camera;
    Map map;

    void SetUp() override {
        ASSERT_EQ(SDL_Init(0), 0) << SDL_GetError();
        target.surface = SDL_CreateRGBSurfaceWithFormat(0, kSize, kSize, 32, SDL_PIXELFORMAT_RGBA32);
        ASSERT_NE(target.surface, nullptr) << SDL_GetError();
        renderer = SDL_CreateSoftwareRenderer(target.surface);
        ASSERT_NE(renderer, nullptr) << SDL_GetError();
        setTiling(TilingType::Square);
        camera.configure(math::ScreenTransform{20.0, 0, 32.0}, kSize, kSize, 32.0, 32.0);
    }
    void TearDown() override {
        SDL_DestroyRenderer(renderer);
        SDL_Quit();
    }
    void setTiling(TilingType type) {
        map.configureCanonical(type, 32, 32);
        for (int idx = 0; idx < map.cellCount(); ++idx) {
            map.atIndex(idx).terrain = MapTerrain::Sea;
            map.atIndex(idx).belongi = 0;
        }
    }
    std::vector<Uint32> renderSea(const Config::Render::Sea& sea, double tick = 0.0,
                                  const Map* reference = nullptr) {
        render::MapRenderer mapRenderer(renderer, camera, cfg.render.mountain, cfg.render.river,
                                        cfg.render.swamp, sea);
        const std::vector<std::array<int, 3>> colors(9, {80, 80, 80});
        mapRenderer.bake(colors);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);
        mapRenderer.draw(reference ? *reference : map, colors, {}, tick);
        SDL_RenderPresent(renderer);
        const auto* pixels = static_cast<const Uint32*>(target.surface->pixels);
        return {pixels, pixels + kSize * kSize};
    }
    int red(const std::vector<Uint32>& pixels, double x, double y) const {
        Uint8 r, g, b, a;
        SDL_GetRGBA(pixels[static_cast<std::size_t>(camera.toScreenYi(y) * kSize
                                                   + camera.toScreenXi(x))],
                    target.surface->format, &r, &g, &b, &a);
        return r;
    }
    std::vector<std::pair<int, int>> waveRuns(const std::vector<Uint32>& image, double y) const {
        std::vector<std::pair<int, int>> runs;
        int begin = -1;
        for (int x = 1; x < kSize - 1; ++x) {
            if (red(image, x / 20.0, y) > 0) {
                if (begin < 0) begin = x;
            } else if (begin >= 0) {
                // 软件光栅在跨格裁剪边可能留下 1–2 像素误差；它们不是波纹的天然端点。
                if (begin > 1) {
                    if (!runs.empty() && begin - runs.back().second <= 2)
                        runs.back().second = x;
                    else
                        runs.emplace_back(begin, x);
                }
                begin = -1;
            }
        }
        return runs;
    }
    int bodyBrightness(const std::vector<Uint32>& image, int begin, int end, double y) const {
        std::vector<int> values;
        const int margin = (end - begin) / 3;
        for (int x = begin + margin; x < end - margin; ++x)
            values.push_back(red(image, x / 20.0, y));
        std::sort(values.begin(), values.end());
        return values[values.size() / 2];
    }
    Config::Render::Sea straightWaves() const {
        auto sea = cfg.render.sea;
        sea.amplitudeU = 0.0;
        sea.bobAmplitudeU = 0.0;
        sea.phaseAmplitudeRad = 0.0;
        sea.rowJitterU = 0.0;
        sea.lengthMinU = sea.lengthMaxU = 4.0;
        sea.gapU = 4.0;
        sea.spacingU = 2.0;
        sea.endFadeU = 1.0;
        sea.strokeWidthU = 0.4;  // 测渐细包络时保留足够像素，避免亚像素线宽量化掩盖渐隐。
        return sea;
    }
};

TEST_F(SeaPacketRender, NaturalEndsFadeAndLeaveGapsWithoutCellFallback) {
    auto sea = straightWaves();
    sea.opacityMin = sea.opacityMax = 0.8;
    const auto image = renderSea(sea);
    const auto runs = waveRuns(image, 4.0);
    ASSERT_GE(runs.size(), 2u);
    const auto [begin, end] = runs[0];
    const double middleX = (begin + end) * 0.5 / 20.0;
    const int middle = bodyBrightness(image, begin, end, 4.0);
    EXPECT_GT(middle, 70);
    EXPECT_LT(red(image, (begin + 2) / 20.0, 4.0), middle / 2);
    EXPECT_LT(red(image, (end - 3) / 20.0, 4.0), middle / 2);
    // 留白横跨多个海格；不应在每个格心额外补一条。
    EXPECT_GT(runs[1].first - end, 60);
    EXPECT_EQ(red(image, (end + runs[1].first) * 0.5 / 20.0, 4.0), 0);
    EXPECT_EQ(red(image, middleX, 5.0), 0);
}

TEST_F(SeaPacketRender, OpacityVariesPerWaveAndIsStableAcrossTime) {
    const auto sea = straightWaves();
    const auto first = renderSea(sea);
    const auto later = renderSea(sea, 800.0);
    EXPECT_EQ(first, later);  // 关闭位移动画后，透明度不能随帧/tick 闪烁。
    std::set<int> brightness;
    for (int band = 1; band <= 6; ++band) {
        const auto runs = waveRuns(first, band * 2.0);
        ASSERT_GE(runs.size(), 2u);
        int fullWaves = 0;
        for (const auto& [begin, end] : runs) {
            // 地图边缘截剩的短尾不代表波纹的基础透明度。
            if (end - begin < 60) continue;
            ++fullWaves;
            const int value = bodyBrightness(first, begin, end, band * 2.0);
            EXPECT_GE(value, 35);
            EXPECT_LE(value, 98);
            brightness.insert(value);
        }
        EXPECT_GE(fullWaves, 2);
    }
    EXPECT_GT(brightness.size(), 5u);
    auto invisible = sea;
    invisible.opacityMin = invisible.opacityMax = 0.0;
    const auto transparent = renderSea(invisible);
    for (const auto& [begin, end] : waveRuns(first, 4.0))
        EXPECT_EQ(red(transparent, (begin + end) * 0.5 / 20.0, 4.0), 0);
}

TEST_F(SeaPacketRender, RepeatedTicksAndCameraPanPreserveWorldPattern) {
    const auto first = renderSea(cfg.render.sea, 100.0);
    EXPECT_NE(first, renderSea(cfg.render.sea, 500.0));
    EXPECT_EQ(first, renderSea(cfg.render.sea, 100.0));
    camera.pan(40.0, 0.0);
    const auto shifted = renderSea(cfg.render.sea, 100.0);
    int differences = 0;
    for (int y = 40; y < kSize - 40; ++y)
        for (int x = 40; x < kSize - 80; ++x)
            differences += first[static_cast<std::size_t>(y * kSize + x)]
                           != shifted[static_cast<std::size_t>(y * kSize + x + 40)];
    EXPECT_EQ(differences, 0) << "平移相机不应重新随机波纹或改变其端点/透明度";
}

TEST_F(SeaPacketRender, LandClipsWavesWithoutRearrangingOtherWaves) {
    const auto first = renderSea(cfg.render.sea, 100.0);
    map.atIndex(5 * map.width() + 5).terrain = MapTerrain::Land;
    const auto edited = renderSea(cfg.render.sea, 100.0);
    EXPECT_EQ(red(edited, 5.5, 5.5), 80);
    for (int y = 40; y < kSize - 40; ++y) {
        for (int x = 40; x < kSize - 40; ++x) {
            if (x >= 80 && x <= 140 && y >= 500 && y <= 560) continue;
            ASSERT_EQ(first[static_cast<std::size_t>(y * kSize + x)],
                      edited[static_cast<std::size_t>(y * kSize + x)])
                << "修改一格地形改变了远处的波纹：" << x << ',' << y;
        }
    }
    map.atIndex(5 * map.width() + 5).terrain = MapTerrain::Sea;
    EXPECT_EQ(first, renderSea(cfg.render.sea, 100.0));
}

TEST_F(SeaPacketRender, DifferentTilingsKeepTheSameInteriorWaveField) {
    auto sea = cfg.render.sea;
    sea.strokeWidthU = 0.15;
    for (int type = 1; type < kTilingTypeCount; ++type) {
        setTiling(static_cast<TilingType>(type));
        double cx, cy;
        map.geom().cellCenter((16 * map.geom().cols + 16) * map.geom().baseCount(), cx, cy);
        camera.reset();
        camera.configure(math::ScreenTransform{20.0, 0, map.worldHeight()}, kSize, kSize,
                         map.worldWidth(), map.worldHeight());
        camera.pan(kSize * 0.5 - camera.toScreenX(cx), kSize * 0.5 - camera.toScreenY(cy));
        const auto image = renderSea(sea, 100.0);
        // 斜周期域的左下角可能没有地块；在其中心选择区域，与覆盖相同世界坐标的方格图比较。
        Map reference;
        reference.configureCanonical(TilingType::Square,
                                     static_cast<int>(std::ceil(map.worldWidth())) + 2,
                                     static_cast<int>(std::ceil(map.worldHeight())) + 2);
        for (int idx = 0; idx < reference.cellCount(); ++idx)
            reference.atIndex(idx).terrain = MapTerrain::Sea;
        const auto square = renderSea(sea, 100.0, &reference);
        long long error = 0, energy = 0;
        for (int y = 96; y < kSize - 96; ++y) {
            for (int x = 96; x < kSize - 96; ++x) {
                const double wx = camera.toWorldX(x), wy = camera.toWorldY(y);
                if (map.geom().worldToCell(wx, wy) < 0
                    || map.geom().boundaryDistanceAt(wx, wy) < 0.3)
                    continue;
                const int a = red(square, wx, wy), b = red(image, wx, wy);
                error += std::abs(a - b);
                energy += a;
            }
        }
        ASSERT_GT(energy, 0) << tilingName(static_cast<TilingType>(type));
        EXPECT_LT(error, energy * 0.15) << tilingName(static_cast<TilingType>(type));
    }
}

}  // namespace
