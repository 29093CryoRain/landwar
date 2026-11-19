// MapPreview.h — 地图缩略预览渲染（开发计划 P6：菜单「选择地图」页）。
// 把已加载 Map 光栅化成一张小纹理：海/陆/山/城保留地形细节，可叠加逐格领土色，
// 供 ImGui::Image 直接显示。CPU 光栅（无 SDL_SetRenderTarget 依赖），全在渲染层，不影响模拟确定性。
#pragma once

#include <array>
#include <vector>

#include <SDL.h>

#include "core/Config.h"

namespace lw {
class Map;
}

namespace lw::render {

// 逐格领土底色（RGBA）。alpha=0 表示沿用中立领土底色；地图缩略图的势力归属着色用此接口，
// 避免在 UI 层复制密铺光栅化逻辑。陆地格使用该底色，山/沼会与其地形色混合，
// 城市格保留底色，只在预览分辨率足够时另画高亮中心点。
using PreviewCellColors = std::vector<std::array<Uint8, 4>>;

// 把 map 渲染成地形预览纹理。
//   config    — 提供中立/势力地块的主副色混合规则（Config::factionTileColor）。
//   previewW  — 期望预览宽度（像素）；cell = max(1, round(previewW / map.width))，
//               实际纹理尺寸 = cell×width × cell×height（整数倍，无拉伸）。
//   river     — 河流线宽规则（与 MapRenderer::drawRivers 同一公式：max(minPx, widthU×cell)）。
//   返回纹理由调用方释放（须先于 SDL_DestroyRenderer）；失败返回 nullptr（spdlog 记错）。
SDL_Texture* renderMapPreview(SDL_Renderer* ren, const Map& map, int previewW, const Config& config,
                              const Config::Render::River& river = {},
                              const PreviewCellColors* cellColors = nullptr);

// 同上，但只光栅化成 RGBA32 表面（不建纹理、不需要 renderer）——单测/工具直接读像素用。
// 调用方负责 SDL_FreeSurface；失败返回 nullptr。
SDL_Surface* renderMapPreviewSurface(const Map& map, int previewW, const Config& config,
                                     const Config::Render::River& river = {},
                                     const PreviewCellColors* cellColors = nullptr);

}  // namespace lw::render
