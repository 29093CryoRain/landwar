// MapRenderer.h — 地图网格渲染（翻新计划 Phase 7，§3.1 render/；P5 山地/城市改版）。
// 逐格：海 = 背景黑（原版零宽 DrawBox 空操作 → 直接跳过，靠清黑兜底）；
// 陆地（含山/城）基色 = 双色调色板 `tileColor(id)`（主:副:白 加权平均，视觉工程改进 ⑫）；
// 再叠画山地线稿（按格面积缩放）与沼泽/海洋波纹：沼泽静态、世界坐标正弦线；海洋按模拟 tick
// 动态推进。两者都经凸格多边形裁剪，画在河流/城市/建筑之下。
// P13：城市绘制（基建格 city 贴图 + 等级图标 + 高缩放细线围区）迁出到 render/CityRenderer
// （在 MapRenderer 之后绘制 → 山地基建格山贴图在下、城市贴图在上，顺序不变）。
// 贴图经 TintCache（白底透明 → 目标色，与玩家指示贴图同管线）。纯渲染层，不碰模拟。
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include <SDL.h>

#include "core/GameDefs.h"
#include "render/Camera.h"
#include "render/Renderer.h"
#include "render/TintCache.h"
#include "world/Map.h"

namespace lw::render {

class MapRenderer {
public:
    MapRenderer(SDL_Renderer* ren, const Camera& cam, const Config::Render::Mountain& config,
                Config::Render::River riverConfig = {},
                Config::Render::Swamp swampConfig = {}, Config::Render::Sea seaConfig = {})
        : ren_(ren),
          cam_(cam),
          mountainConfig_(config),
          riverConfig_(riverConfig),
          swampConfig_(swampConfig),
          seaConfig_(seaConfig) {}

    // 设置山纹颜色（colors 下标即势力 id，含中立 0 共 9 项）；面积变体在首次绘制地图时烘焙。
    // 可重复调用（F5/F6 重烘焙）。
    void bake(const std::vector<std::array<int, 3>>& colors);
    void reloadColors(const std::vector<std::array<int, 3>>& colors) { bake(colors); }

    // 丢弃山纹档位表（下次绘制按当前地图重烘）：bake() 会调用；换图由渲染器自失效覆盖。
    void releaseMountainScales();
    // 地图地形/颜色变化后调用（编辑器改图）；相机/缩放变化由内部 key 自动失效。
    void invalidateWaveCache() {
        swampCacheValid_ = false;
    }
    // 单测钩子：当前已烘焙的山纹档位（升序缩放值 = sqrt(格面积 / areaReference)）；空 = 未烘焙。
    std::vector<double> debugMountainScales() const;

    // 逐格绘制整张地图（经 Camera 缩放/平移，含视野剔除）。tileColors 下标即势力 id
    // （含中立 0 共 9 项）= 双色调色板地块填色（主:副:白 加权，= 渐变中点 t=0.5）。
    // gradeColors（2026-08 双色密铺分档；arch/laves 叠加分档着色）：下标 = 档位 j，
    // 每项下标即势力 id = 该档配色（t = j/(paletteSize-1)）。仅 arch/laves 非空
    // （paletteSize>=2）；方/六/三与单色情形传空 → 用 tileColors 中点色。
    // simTick = 模拟时间（tick）；海洋波浪只依赖世界坐标、配置与该时间（暂停冻结、倍速同步）。
    // 编辑器/测试不传 → 固定时间切片 0。
    void draw(const Map& map, const std::vector<std::array<int, 3>>& tileColors,
              const std::vector<std::vector<std::array<int, 3>>>& gradeColors = {},
              double simTick = 0.0);
    // Developer-tool grid layer. The regular game draw path keeps only the
    // outer boundary; editor callers can omit this at low zoom.
    // 2026-09-28 细节改进 ③：有河的格边不画（河线不被白线盖住）。
    void drawGrid(const Map& map, const SDL_Color& color = {235, 235, 235, 255});
    // 河流覆盖层（2026-09-29）：用指定颜色重画给定河边。线宽/LOD/圆角与正式河**同一实现**，
    // 只为换色；编辑器用它把"本次单主干笔画采样到的边（接下来要参与计算的河）"标成靛蓝。
    void drawRiverOverlay(const Map& map, const std::vector<MapEdgeRef>& edges,
                          const SDL_Color& color);

private:
    struct MountainScale {
        TintCache textures;
        double scale = 1.0;
    };

    // Per-cell world-space polygon cache for drawTiled.  Rebuilt only when
    // the map geometry (tiling type / cols / rows) changes; camera changes
    // only re-transform to screen space, avoiding repeated cellPolygon calls.
    struct CellPolyCache {
        TilingType tiling = TilingType::Square;
        int cols = 0;
        int rows = 0;
        int cellCount = 0;
        std::vector<std::uint8_t> vertCount;   // per cell: polygon vertex count
        std::vector<std::size_t> cellOffset;   // per cell: flat index into wx/wy arrays
        std::vector<double> wx;                // flattened world x coords
        std::vector<double> wy;                // flattened world y coords
    };

    // 山纹档位表（每张图的格面积集合 → 缩放档）：**按地图几何自失效**（同 polyCache_ 的口径）。
    void ensureMountainScales(const Map& map);
    void drawMountain(const Map& map, int index, Renderer& renderer);
    // 地形波纹（地形系统 §8）：swamp=true 静态沼泽（逐格裁剪 + 屏幕缓存），false = 海洋动态
    // 波浪（世界坐标有限波纹，两端渐细/渐隐、每条固定随机透明度；地块仅负责裁剪）。
    void drawTerrainWaves(const Map& map, bool swamp, double simTick, Renderer& renderer);
    void drawSeaWaves(const Map& map, double simTick);
    void drawSquare(const Map& map, const std::vector<std::array<int, 3>>& tileColors,
                    double simTick);
    void drawTiled(const Map& map, const std::vector<std::array<int, 3>>& tileColors,
                   const std::vector<std::vector<std::array<int, 3>>>& gradeColors,
                   double simTick);
    void ensureTiledVertices(const Map& map);
    // 河流系统 §7.2：逐条河边画粗线段 + 拐角补圆（在 drawBoundaryOutline 之前调用）。
    void drawRivers(const Map& map);
    // drawRivers / drawRiverOverlay 的唯一实现（只有颜色/边集不同）。
    void drawRiverEdges(const Map& map, const std::vector<MapEdgeRef>& edges,
                        const SDL_Color& color);
    // P12 决策 3：一圈灰线描出地图边界（任意密铺；实心粗线段）。
    void drawBoundaryOutline(const Map& map);
    SDL_Renderer* ren_;
    const Camera& cam_;
    const Config::Render::Mountain& mountainConfig_;
    const Config::Render::River riverConfig_;
    const Config::Render::Swamp swampConfig_;
    const Config::Render::Sea seaConfig_;
    std::vector<std::array<int, 3>> mountainColors_;
    std::vector<std::array<int, 3>> swampColors_;
    SDL_Color seaWaveColor_{112, 124, 136, 255};
    std::vector<MountainScale> mountainScales_;
    // 档位表对应的地图几何（TilingType 值 + 周期块长宽）。地图一变就重烘：
    // 档位表是按"这张图的格面积集合"算的，沿用上一张图会让缩放对新图**不生效**
    //（只取最近的一档 → 用户实测"有的不能生效"）。与 polyCache_ 同一套自失效口径。
    TilingType mountainScaleTiling_ = TilingType::Square;
    int mountainScaleCols_ = 0;
    int mountainScaleRows_ = 0;
    CellPolyCache polyCache_;
    // 逐帧复用缓冲（保留容量，避免每帧重建批次容器；2026-09 性能修复）。
    std::vector<std::vector<SDL_Rect>> squareBatches_;  // drawSquare：按势力分组的格矩形
    std::vector<SDL_Color> groupColors_;                // drawSquare/drawTiled：势力→颜色
    std::vector<SDL_Vertex> vertexScratch_;             // drawGrid/drawTiled：顶点批次
    std::vector<SDL_Vertex> waveVertexScratch_;         // 海洋每帧重建的顶点批（一次/分块提交）
    // 静态沼泽的屏幕空间顶点缓存：相机/窗口/地图不变时直接复用，避免每帧重算正弦与裁剪。
    struct SwampWaveCacheKey {
        TilingType tiling = TilingType::Square;
        int cols = 0, rows = 0;
        double cellPx = 0.0, panX = 0.0, panY = 0.0;
        double originX = 0.0, originY = 0.0;  // 屏幕变换原点（含 panelWidth/mapHeight）
        int winW = 0, winH = 0, vpX = 0, vpY = 0, vpW = 0, vpH = 0;
        bool operator==(const SwampWaveCacheKey&) const = default;
    };
    std::vector<SDL_Vertex> swampScreenVertices_;
    SwampWaveCacheKey swampCacheKey_;
    bool swampCacheValid_ = false;
    struct SeaWaveSample {
        double x = 0.0, y = 0.0, fade = 0.0;
    };
    struct SeaWavePacket {
        double x0 = 0.0, x1 = 0.0, opacity = 0.0, sampleStep = 0.0;
        std::size_t firstSample = 0;
        int sampleCount = 0;
    };
    // 每帧按可见世界区域生成，保留容量；同一波纹的采样只计算一次，跨格使用同一折线。
    std::vector<SeaWavePacket> seaWavePackets_;
    std::vector<SeaWaveSample> seaWaveSamples_;
};

}  // namespace lw::render
