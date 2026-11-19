#include <gtest/gtest.h>

#include <memory>

#include <SDL.h>

#include "TestUtil.h"
#include "render/MapPreview.h"
#include "world/Map.h"

TEST(MapPreviewColors, OnePixelCityKeepsItsTerritoryColor) {
    const lw::Config config = lwtest::loadCfg();
    constexpr int size = 12;
    constexpr int cityX = 2;
    constexpr int cityY = 1;
    constexpr int anchor = cityY * size + cityX;
    lw::MapDefinition definition;
    definition.cols = size;
    definition.rows = size;
    definition.terrain.assign(size * size, lw::MapTerrain::Land);
    definition.cities = {{1.0, anchor, 0}};

    lw::Map map;
    map.configureCanonical(definition.tiling, definition.cols, definition.rows);
    map.setCityConfig(config.city);
    ASSERT_TRUE(map.loadFromDefinition(definition));
    ASSERT_GE(map.atIndex(anchor).cityId, 0);

    const auto owned = config.factionTileColor(1);
    const auto neutral = config.factionTileColor(0);
    ASSERT_NE(owned, neutral);
    lw::render::PreviewCellColors colors(map.cellCount());
    colors[anchor] = {static_cast<Uint8>(owned[0]), static_cast<Uint8>(owned[1]),
                      static_cast<Uint8>(owned[2]), 255};
    const std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)> preview(
        lw::render::renderMapPreviewSurface(map, size, config, config.render.river, &colors),
        SDL_FreeSurface);
    ASSERT_NE(preview, nullptr);
    ASSERT_EQ(preview->w, size);
    ASSERT_EQ(preview->h, size);

    const auto* pixels = static_cast<const Uint32*>(preview->pixels);
    const auto* row = pixels + (size - 1 - cityY) * (preview->pitch / sizeof(Uint32));
    EXPECT_EQ(row[cityX], SDL_MapRGB(preview->format, owned[0], owned[1], owned[2]));
    EXPECT_EQ(row[cityX - 1], SDL_MapRGB(preview->format, neutral[0], neutral[1], neutral[2]));
    EXPECT_EQ(row[cityX + 1], SDL_MapRGB(preview->format, neutral[0], neutral[1], neutral[2]));
}
