// MapRenderer.cpp — 地图网格渲染实现（翻新计划 Phase 7 §2.9；P5 山地/城市改版）。
#include "render/MapRenderer.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <type_traits>
#include <vector>

#include "core/GameDefs.h"
#include "render/RendererUtil.h"

namespace lw::render {

namespace {

// mountain.png 是 128×128 的四段折线。预烘焙时按格面积缩放端点，
// 但 strokeWidthPx 直接使用目标 surface 像素值，因而线宽不随面积缩放。
struct Segment {
    double x0, y0, x1, y1;
};

double pointSegmentDistance(const Segment& segment, double x, double y) {
    const double dx = segment.x1 - segment.x0, dy = segment.y1 - segment.y0;
    const double length2 = dx * dx + dy * dy;
    const double t = length2 <= 1e-12
                         ? 0.0
                         : std::clamp(((x - segment.x0) * dx + (y - segment.y0) * dy) / length2,
                                      0.0, 1.0);
    return std::hypot(x - (segment.x0 + t * dx), y - (segment.y0 + t * dy));
}

void appendLineQuad(std::vector<SDL_Vertex>& vertices, double x0, double y0, double x1, double y1,
                    const Camera& camera, const SDL_Color& color) {
    const double sx0 = camera.toScreenX(x0), sy0 = camera.toScreenY(y0);
    const double sx1 = camera.toScreenX(x1), sy1 = camera.toScreenY(y1);
    const double dx = sx1 - sx0, dy = sy1 - sy0;
    const double length = std::hypot(dx, dy);
    if (length <= 1e-9) return;
    constexpr double halfWidth = 0.6;
    const double nx = -dy / length * halfWidth, ny = dx / length * halfWidth;
    const SDL_FPoint p0{static_cast<float>(sx0 + nx), static_cast<float>(sy0 + ny)};
    const SDL_FPoint p1{static_cast<float>(sx1 + nx), static_cast<float>(sy1 + ny)};
    const SDL_FPoint p2{static_cast<float>(sx1 - nx), static_cast<float>(sy1 - ny)};
    const SDL_FPoint p3{static_cast<float>(sx0 - nx), static_cast<float>(sy0 - ny)};
    vertices.push_back({p0, color, {0.0f, 0.0f}});
    vertices.push_back({p1, color, {0.0f, 0.0f}});
    vertices.push_back({p2, color, {0.0f, 0.0f}});
    vertices.push_back({p0, color, {0.0f, 0.0f}});
    vertices.push_back({p2, color, {0.0f, 0.0f}});
    vertices.push_back({p3, color, {0.0f, 0.0f}});
}

// 粗线段的屏幕半宽（逻辑像素）下限：世界线宽在低缩放下仍可见。
constexpr double kWaveMinStrokePx = 1.0;
// 波纹顶点批大小：每段 6 顶点；一批 12000 顶点 = 2000 段，显著减少 SDL_RenderGeometry 次数。
constexpr std::size_t kWaveBatchVerts = 12000;

// 线段与凸多边形裁剪（Cyrus–Beck）。多边形世界坐标顶点，任意朝向（内部自动判向）。
// 返回 false = 线段完全在多边形外；成功时把 (x0,y0)-(x1,y1) 收窄为可见子段。
bool clipSegmentToConvexPolygon(double& x0, double& y0, double& x1, double& y1,
                                const double* px, const double* py, int n) {
    if (n < 3) return false;
    double area = 0.0;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        area += px[i] * py[j] - px[j] * py[i];
    }
    const double sign = area >= 0.0 ? 1.0 : -1.0;
    const double dx = x1 - x0, dy = y1 - y0;
    double t0 = 0.0, t1 = 1.0;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const double ex = px[j] - px[i], ey = py[j] - py[i];
        // f(t) = sign * cross(edge, p(t) - a) >= 0 为内侧。
        const double f0 = sign * (ex * (y0 - py[i]) - ey * (x0 - px[i]));
        const double df = sign * (ex * dy - ey * dx);
        if (std::fabs(df) < 1e-15) {
            if (f0 < 0.0) return false;
            continue;
        }
        const double t = -f0 / df;
        if (df > 0.0) {
            t0 = std::max(t0, t);
        } else {
            t1 = std::min(t1, t);
        }
        if (t0 > t1) return false;
    }
    const double nx0 = x0 + dx * t0, ny0 = y0 + dy * t0;
    const double nx1 = x0 + dx * t1, ny1 = y0 + dy * t1;
    x0 = nx0;
    y0 = ny0;
    x1 = nx1;
    y1 = ny1;
    return true;
}

// 批量追加一条世界/屏幕空间粗线段（与 Renderer::fillThickSegmentF 同一几何，只入批不提交）。
bool appendThickSegment(std::vector<SDL_Vertex>& out, double x0, double y0, double x1, double y1,
                        double thick, const SDL_Color& color) {
    if (thick <= 0.0) return false;
    const double dx = x1 - x0, dy = y1 - y0;
    const double len = std::hypot(dx, dy);
    if (len <= 1e-12) return false;
    const double hw = thick * 0.5;
    const double nx = -dy / len * hw, ny = dx / len * hw;
    const float ax = static_cast<float>(x0 + nx), ay = static_cast<float>(y0 + ny);
    const float bx = static_cast<float>(x1 + nx), by = static_cast<float>(y1 + ny);
    const float cx = static_cast<float>(x1 - nx), cy = static_cast<float>(y1 - ny);
    const float dx2 = static_cast<float>(x0 - nx), dy2 = static_cast<float>(y0 - ny);
    out.push_back({{ax, ay}, color, {0.0f, 0.0f}});
    out.push_back({{bx, by}, color, {0.0f, 0.0f}});
    out.push_back({{cx, cy}, color, {0.0f, 0.0f}});
    out.push_back({{ax, ay}, color, {0.0f, 0.0f}});
    out.push_back({{cx, cy}, color, {0.0f, 0.0f}});
    out.push_back({{dx2, dy2}, color, {0.0f, 0.0f}});
    return true;
}

// 裁剪完整的渐细线段轮廓，避免中心线在共享格边时重复混合，也避免线宽溢出海岸。
void appendClippedSeaSegment(std::vector<SDL_Vertex>& out, const Camera& cam,
                             double x0, double y0, double x1, double y1,
                             double width0, double width1, double alpha0, double alpha1,
                             const SDL_Color& color, const double* px, const double* py, int n) {
    const double dx = x1 - x0, dy = y1 - y0;
    const double length = std::hypot(dx, dy);
    if (length <= 1e-12 || (alpha0 <= 0.0 && alpha1 <= 0.0)) return;
    const double nx = -dy / length * 0.5, ny = dx / length * 0.5;
    struct Point {
        double x, y, alpha;
    };
    std::array<Point, 20> polygon{}, scratch{};
    polygon[0] = {x0 + nx * width0, y0 + ny * width0, alpha0};
    polygon[1] = {x1 + nx * width1, y1 + ny * width1, alpha1};
    polygon[2] = {x1 - nx * width1, y1 - ny * width1, alpha1};
    polygon[3] = {x0 - nx * width0, y0 - ny * width0, alpha0};
    int count = 4;
    double area = 0.0;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        area += px[i] * py[j] - px[j] * py[i];
    }
    const double sign = area >= 0.0 ? 1.0 : -1.0;
    // Sutherland–Hodgman：凸四边形与最多 12 边凸格相交，最多 16 个顶点。
    for (int edge = 0; edge < n && count >= 3; ++edge) {
        const int next = (edge + 1) % n;
        const double ex = px[next] - px[edge], ey = py[next] - py[edge];
        const auto side = [&](const Point& p) {
            return sign * (ex * (p.y - py[edge]) - ey * (p.x - px[edge]));
        };
        int kept = 0;
        const auto keep = [&](const Point& point) {
            if (kept > 0 && scratch[static_cast<std::size_t>(kept - 1)].x == point.x
                && scratch[static_cast<std::size_t>(kept - 1)].y == point.y)
                return;
            assert(static_cast<std::size_t>(kept) < scratch.size());
            scratch[static_cast<std::size_t>(kept++)] = point;
        };
        Point previous = polygon[static_cast<std::size_t>(count - 1)];
        double previousSide = side(previous);
        for (int i = 0; i < count; ++i) {
            const Point current = polygon[static_cast<std::size_t>(i)];
            const double currentSide = side(current);
            if ((previousSide >= 0.0) != (currentSide >= 0.0)) {
                const double t = previousSide / (previousSide - currentSide);
                keep({
                    std::lerp(previous.x, current.x, t), std::lerp(previous.y, current.y, t),
                    std::lerp(previous.alpha, current.alpha, t)});
            }
            if (currentSide >= 0.0) keep(current);
            previous = current;
            previousSide = currentSide;
        }
        if (kept > 1 && scratch[0].x == scratch[static_cast<std::size_t>(kept - 1)].x
            && scratch[0].y == scratch[static_cast<std::size_t>(kept - 1)].y)
            --kept;
        polygon.swap(scratch);
        count = kept;
    }
    const auto vertex = [&](const Point& p) {
        SDL_Color tint = color;
        tint.a = static_cast<Uint8>(std::lround(std::clamp(p.alpha, 0.0, 255.0)));
        return SDL_Vertex{{static_cast<float>(cam.toScreenX(p.x)),
                           static_cast<float>(cam.toScreenY(p.y))}, tint, {0.0f, 0.0f}};
    };
    for (int i = 1; i + 1 < count; ++i) {
        out.push_back(vertex(polygon[0]));
        out.push_back(vertex(polygon[static_cast<std::size_t>(i)]));
        out.push_back(vertex(polygon[static_cast<std::size_t>(i + 1)]));
    }
}

void flushWaveBatch(SDL_Renderer* ren, std::vector<SDL_Vertex>& batch) {
    if (batch.empty()) return;
    SDL_RenderGeometry(ren, nullptr, batch.data(), static_cast<int>(batch.size()), nullptr, 0);
    batch.clear();
}

// 提交只读顶点缓存（分块，避免单次几何过大）。
void submitWaveVertices(SDL_Renderer* ren, const std::vector<SDL_Vertex>& verts) {
    constexpr std::size_t kChunk = kWaveBatchVerts;
    for (std::size_t i = 0; i < verts.size(); i += kChunk) {
        const int count = static_cast<int>(std::min(kChunk, verts.size() - i));
        SDL_RenderGeometry(ren, nullptr, verts.data() + i, count, nullptr, 0);
    }
}

// 世界区域散列：不使用地块编号、密铺、相机或模拟 RNG。
std::uint32_t waveHash(std::uint32_t rx, std::uint32_t ry) {
    std::uint32_t h =
        static_cast<std::uint32_t>(rx) * 0x9E3779B1u ^ static_cast<std::uint32_t>(ry) * 0x85EBCA77u;
    h ^= h >> 15;
    h *= 0xC2B2AE3Du;
    h ^= h >> 13;
    return h;
}

double hashUnit(std::uint32_t h) {
    return static_cast<double>(h & 0xFFFFFFu) / 16777215.0;
}

// 静态沼泽：逐格裁剪 + 顶点批。颜色仍由势力色 × colorDarken 决定。
void drawSwampWaveLayer(const Map& map, const Camera& cam, const Config::Render::Swamp& cfg,
                        const std::vector<std::array<int, 3>>& swampColors,
                        std::vector<SDL_Vertex>& batch) {
    const double cellPx = cam.cellPx();
    if (cfg.minCellPx > 0.0 && cellPx < cfg.minCellPx) return;
    const double strokePx = std::max(kWaveMinStrokePx, cfg.strokeWidthU * cellPx);
    const double sampleStep = std::max(
        1e-6, cfg.periodU / static_cast<double>(std::max(2, cfg.samplesPerPeriod)));
    const double waveNumber = 6.28318530717958647692 / cfg.periodU;
    const TilingGeom& g = map.geom();
    int r0, r1, c0, c1;
    g.rowRange(cam.viewWorldX0(), cam.viewWorldY0(), cam.viewWorldX1(), cam.viewWorldY1(), r0, r1);
    double px[12], py[12];
    for (int rr = r0; rr <= r1; ++rr) {
        g.colRange(cam.viewWorldX0(), cam.viewWorldX1(), rr, c0, c1);
        for (int cc = c0; cc <= c1; ++cc) {
            for (int b = 0; b < g.baseCount(); ++b) {
                const int idx = g.cellIndexAt(rr, cc, b);
                if (idx < 0) continue;
                const MapCell& cell = map.atIndex(idx);
                if (cell.terrain != MapTerrain::Swamp) continue;
                const int n = g.cellPolygon(idx, px, py, 12);
                if (n < 3) continue;
                SDL_Color color = SDL_Color{48, 48, 48, 255};
                if (!swampColors.empty()) {
                    const int faction = std::clamp(
                        cell.belongi, 0, static_cast<int>(swampColors.size()) - 1);
                    color = Renderer::toColor(
                        swampColors[static_cast<std::size_t>(std::max(0, faction))]);
                }
                double minX = px[0], maxX = px[0], minY = py[0], maxY = py[0];
                for (int i = 1; i < n; ++i) {
                    minX = std::min(minX, px[i]);
                    maxX = std::max(maxX, px[i]);
                    minY = std::min(minY, py[i]);
                    maxY = std::max(maxY, py[i]);
                }
                const double margin = cfg.spacingU * 2.0 + cfg.amplitudeU;
                const double firstLine =
                    std::floor((minY - margin) / cfg.spacingU) * cfg.spacingU;
                const double lastLine = maxY + margin;
                int lines = 0;
                for (double baseY = firstLine; baseY <= lastLine && lines < cfg.maxLinesPerCell;
                     baseY += cfg.spacingU) {
                    ++lines;
                    const double xStart = minX - sampleStep;
                    const double xEnd = maxX + sampleStep;
                    double prevX = xStart;
                    double prevY = baseY + cfg.amplitudeU * std::sin(waveNumber * prevX);
                    for (double x = xStart + sampleStep; x <= xEnd + 1e-12;
                         x += sampleStep) {
                        const double y = baseY + cfg.amplitudeU * std::sin(waveNumber * x);
                        double x0 = prevX, y0 = prevY, x1 = x, y1 = y;
                        if (clipSegmentToConvexPolygon(x0, y0, x1, y1, px, py, n)) {
                            appendThickSegment(batch, cam.toScreenX(x0), cam.toScreenY(y0),
                                               cam.toScreenX(x1), cam.toScreenY(y1), strokePx,
                                               color);
                        }
                        prevX = x;
                        prevY = y;
                    }
                }
            }
        }
    }
}

SDL_Surface* bakeMountainMask(const Config::Render::Mountain& config, double scale) {
    const int width = std::max(1, static_cast<int>(std::lround(config.sourceWidth * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(config.sourceHeight * scale)));
    SDL_Surface* surface =
        SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
    if (!surface) return nullptr;

    const Uint32 transparent = SDL_MapRGBA(surface->format, 255, 255, 255, 0);
    SDL_FillRect(surface, nullptr, transparent);
    const double sourceCx = config.sourceWidth * 0.5;
    const double sourceCy = config.sourceHeight * 0.5;
    std::vector<Segment> segments;
    segments.reserve(config.segments.size());
    for (const auto& raw : config.segments) {
        segments.push_back({(raw[0] - sourceCx) * scale + width * 0.5,
                            (raw[1] - sourceCy) * scale + height * 0.5,
                            (raw[2] - sourceCx) * scale + width * 0.5,
                            (raw[3] - sourceCy) * scale + height * 0.5});
    }

    const double halfStroke = config.strokeWidthPx * 0.5;
    constexpr double kAntiAliasPixels = 1.0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            double distance = std::numeric_limits<double>::max();
            for (const auto& segment : segments)
                distance = std::min(distance, pointSegmentDistance(
                                                   segment, x + 0.5, y + 0.5));
            if (distance > halfStroke + kAntiAliasPixels) continue;
            const Uint8 alpha = static_cast<Uint8>(std::clamp(
                (halfStroke + kAntiAliasPixels - distance) / kAntiAliasPixels * 255.0, 0.0,
                255.0));
            auto* pixel = static_cast<Uint32*>(static_cast<void*>(
                static_cast<Uint8*>(surface->pixels) + static_cast<std::size_t>(y) * surface->pitch +
                static_cast<std::size_t>(x) * sizeof(Uint32)));
            *pixel = SDL_MapRGBA(surface->format, 255, 255, 255, alpha);
        }
    }
    return surface;
}

}  // namespace

void MapRenderer::releaseMountainScales() {
    mountainScales_.clear();
    // 连同"已烘焙的几何"一起清掉：下次 ensure 一定会重烘。
    mountainScaleTiling_ = TilingType::Square;
    mountainScaleCols_ = 0;
    mountainScaleRows_ = 0;
}

void MapRenderer::bake(const std::vector<std::array<int, 3>>& factionColors) {
    mountainColors_.clear();
    mountainColors_.reserve(factionColors.size());
    for (const auto& color : factionColors)
        mountainColors_.push_back(scaledColor(color, mountainConfig_.colorDarken));
    swampColors_.clear();
    swampColors_.reserve(factionColors.size());
    for (const auto& color : factionColors)
        swampColors_.push_back(scaledColor(color, swampConfig_.colorDarken));
    seaWaveColor_ = Renderer::toColor(seaConfig_.color);
    swampCacheValid_ = false;
    releaseMountainScales();
}

std::vector<double> MapRenderer::debugMountainScales() const {
    std::vector<double> scales;
    scales.reserve(mountainScales_.size());
    for (const MountainScale& entry : mountainScales_) scales.push_back(entry.scale);
    return scales;
}

void MapRenderer::ensureMountainScales(const Map& map) {
    if (mountainColors_.empty()) return;
    const TilingGeom& geom = map.geom();
    const bool sameMap = !mountainScales_.empty() && mountainScaleTiling_ == geom.type
                         && mountainScaleCols_ == geom.cols && mountainScaleRows_ == geom.rows;
    if (sameMap) return;
    releaseMountainScales();
    mountainScaleTiling_ = geom.type;
    mountainScaleCols_ = geom.cols;
    mountainScaleRows_ = geom.rows;
    std::vector<double> scales;
    scales.reserve(static_cast<std::size_t>(geom.baseCount()));
    for (int index = 0; index < map.cellCount(); ++index) {
        const double area = geom.cellArea(index);
        const double scale = std::sqrt(std::max(0.0, area) / mountainConfig_.areaReference);
        bool seen = false;
        for (double existing : scales) {
            if (std::fabs(existing - scale) <= 1e-6) {
                seen = true;
                break;
            }
        }
        if (!seen) scales.push_back(scale);
    }
    std::sort(scales.begin(), scales.end());
    for (double scale : scales) {
        MountainScale target;
        target.scale = scale;
        SDL_Surface* mask = bakeMountainMask(mountainConfig_, scale);
        if (!mask) continue;
        const int halfWidth = mask->w / 2;
        const int quarterWidth = mask->w / 4;
        target.textures.loadSurface(ren_, mask, mountainColors_, TintMode::Multiply, false, 0,
                                    {halfWidth, quarterWidth});
        SDL_FreeSurface(mask);
        mountainScales_.push_back(std::move(target));
    }
}

void MapRenderer::drawMountain(const Map& map, int index, Renderer& renderer) {
    if (mountainScales_.empty()) return;
    const TilingGeom& geom = map.geom();
    const double area = geom.cellArea(index);
    const double wanted = std::sqrt(std::max(0.0, area) / mountainConfig_.areaReference);
    const MountainScale* selected = &mountainScales_.front();
    for (const auto& candidate : mountainScales_)
        if (std::fabs(candidate.scale - wanted) < std::fabs(selected->scale - wanted))
            selected = &candidate;
    if (selected->textures.count() <= 0) return;

    double cx, cy;
    geom.cellCenter(index, cx, cy);
    const int dstW = std::max(1, static_cast<int>(std::lround(
                                      mountainConfig_.sourceWidth * selected->scale * cam_.cellPx() /
                                      mountainConfig_.sourceWidth)));
    const int dstH = std::max(1, static_cast<int>(std::lround(
                                      mountainConfig_.sourceHeight * selected->scale * cam_.cellPx() /
                                      mountainConfig_.sourceWidth)));
    const int faction = std::clamp(static_cast<int>(map.atIndex(index).belongi), 0,
                                   selected->textures.count() - 1);
    const int sizeIndex = selected->textures.pickSizeIndex(dstW);
    const SDL_Rect source{0, 0, selected->textures.width(sizeIndex),
                          selected->textures.height(sizeIndex)};
    renderer.drawSpriteCenteredRect(selected->textures.texture(faction, sizeIndex), source,
                                    cam_.toScreenXi(cx), cam_.toScreenYi(cy), dstW, dstH);
}

void MapRenderer::draw(const Map& map, const std::vector<std::array<int, 3>>& tileColors,
                       const std::vector<std::vector<std::array<int, 3>>>& gradeColors,
                       double simTick) {
    ensureMountainScales(map);
    if (map.tiling() == TilingType::Square) {
        drawSquare(map, tileColors, simTick);
        return;
    }
    drawTiled(map, tileColors, gradeColors, simTick);
}

void MapRenderer::drawGrid(const Map& map, const SDL_Color& color) {
    ensureTiledVertices(map);
    const TilingGeom& g = map.geom();
    const double vx0 = cam_.viewWorldX0(), vx1 = cam_.viewWorldX1();
    const double vy0 = cam_.viewWorldY0(), vy1 = cam_.viewWorldY1();
    int r0, r1, c0, c1;
    g.rowRange(vx0, vy0, vx1, vy1, r0, r1);
    std::vector<SDL_Vertex>& vertices = vertexScratch_;
    vertices.clear();
    if (vertices.capacity() < 6000) vertices.reserve(6000);
    const auto flush = [&]() {
        if (vertices.empty()) return;
        SDL_RenderGeometry(ren_, nullptr, vertices.data(), static_cast<int>(vertices.size()), nullptr,
                           0);
        vertices.clear();
    };
    for (int r = r0; r <= r1; ++r) {
        g.colRange(vx0, vx1, r, c0, c1);
        for (int c = c0; c <= c1; ++c) {
            for (int b = 0; b < g.baseCount(); ++b) {
                const int index = g.cellIndexAt(r, c, b);
                if (index < 0) continue;
                const int n = polyCache_.vertCount[static_cast<std::size_t>(index)];
                const std::size_t base = polyCache_.cellOffset[static_cast<std::size_t>(index)];
                for (int k = 0; k < n; ++k) {
                    const int next = (k + 1) % n;
                    // 2026-09-28 细节改进 ③：有河的格边不画白线（河线在该边下方，跳过才能露出来）。
                    if (map.hasRiverEdge(index, g.cellVertexEdge(index, k, 1))) continue;
                    appendLineQuad(vertices, polyCache_.wx[base + k], polyCache_.wy[base + k],
                                   polyCache_.wx[base + next], polyCache_.wy[base + next], cam_,
                                   color);
                }
                if (static_cast<int>(vertices.size()) >= 6000) flush();
            }
        }
    }
    flush();
}

void MapRenderer::drawSquare(const Map& map, const std::vector<std::array<int, 3>>& tileColors,
                             double simTick) {
    if (tileColors.empty()) return;
    const int colorGroups = static_cast<int>(tileColors.size());
    if (squareBatches_.size() != tileColors.size()) squareBatches_.resize(tileColors.size());
    for (auto& batch : squareBatches_) batch.clear();
    groupColors_.resize(tileColors.size());
    for (int f = 0; f < colorGroups; ++f)
        groupColors_[static_cast<size_t>(f)] = Renderer::toColor(tileColors[static_cast<size_t>(f)]);
    Renderer r(ren_);
    const int i0 = std::clamp(static_cast<int>(std::floor(cam_.viewWorldX0())), 0, map.width() - 1);
    const int i1 = std::clamp(static_cast<int>(std::ceil(cam_.viewWorldX1())), 0, map.width() - 1);
    const int j0 = std::clamp(static_cast<int>(std::floor(cam_.viewWorldY0())), 0, map.height() - 1);
    const int j1 = std::clamp(static_cast<int>(std::ceil(cam_.viewWorldY1())), 0, map.height() - 1);
    for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i) {
            const MapCell& cell = map.atIndex(j * map.width() + i);
            if (!isLandCell(cell)) continue;
            const int group = std::clamp(static_cast<int>(cell.belongi), 0, colorGroups - 1);
            squareBatches_[static_cast<size_t>(group)].push_back(cam_.cellRect(i, j));
        }
    for (int group = 0; group < colorGroups; ++group)
        if (!squareBatches_[static_cast<size_t>(group)].empty())
            r.fillRects(squareBatches_[static_cast<size_t>(group)],
                        groupColors_[static_cast<size_t>(group)]);

    for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i) {
            const MapCell& cell = map.atIndex(j * map.width() + i);
            if (isMountainCell(cell)) drawMountain(map, j * map.width() + i, r);
        }
    drawTerrainWaves(map, /*swamp=*/false, simTick, r);
    drawTerrainWaves(map, /*swamp=*/true, simTick, r);
    drawRivers(map);
    drawBoundaryOutline(map);
}

void MapRenderer::ensureTiledVertices(const Map& map) {
    const TilingGeom& g = map.geom();
    const int cc = g.cellCount();
    if (polyCache_.tiling == g.type && polyCache_.cols == g.cols && polyCache_.rows == g.rows
        && polyCache_.cellCount == cc)
        return;
    polyCache_.tiling = g.type;
    polyCache_.cols = g.cols;
    polyCache_.rows = g.rows;
    polyCache_.cellCount = cc;
    polyCache_.vertCount.resize(static_cast<std::size_t>(cc));
    polyCache_.cellOffset.resize(static_cast<std::size_t>(cc + 1));
    std::size_t totalVerts = 0;
    double wxBuf[12], wyBuf[12];
    for (int idx = 0; idx < cc; ++idx) {
        const int n = g.cellPolygon(idx, wxBuf, wyBuf, 12);
        polyCache_.vertCount[static_cast<std::size_t>(idx)] = static_cast<std::uint8_t>(n);
        polyCache_.cellOffset[static_cast<std::size_t>(idx)] = totalVerts;
        totalVerts += static_cast<std::size_t>(n);
    }
    polyCache_.cellOffset[static_cast<std::size_t>(cc)] = totalVerts;
    polyCache_.wx.resize(totalVerts);
    polyCache_.wy.resize(totalVerts);
    for (int idx = 0; idx < cc; ++idx) {
        const int n = g.cellPolygon(idx, wxBuf, wyBuf, 12);
        const std::size_t base = polyCache_.cellOffset[static_cast<std::size_t>(idx)];
        for (int k = 0; k < n; ++k) {
            polyCache_.wx[base + static_cast<std::size_t>(k)] = wxBuf[k];
            polyCache_.wy[base + static_cast<std::size_t>(k)] = wyBuf[k];
        }
    }
}

void MapRenderer::drawTiled(
    const Map& map, const std::vector<std::array<int, 3>>& tileColors,
    const std::vector<std::vector<std::array<int, 3>>>& gradeColors, double simTick) {
    if (tileColors.empty()) return;
    ensureTiledVertices(map);
    const TilingGeom& g = map.geom();
    Renderer r(ren_);
    const int colorGroups = static_cast<int>(tileColors.size());
    groupColors_.resize(tileColors.size());
    for (int f = 0; f < colorGroups; ++f)
        groupColors_[static_cast<size_t>(f)] = Renderer::toColor(tileColors[static_cast<size_t>(f)]);
    const bool graded = !gradeColors.empty();
    const int paletteSize = graded ? static_cast<int>(gradeColors.size()) : 0;
    const double vx0 = cam_.viewWorldX0(), vx1 = cam_.viewWorldX1();
    const double vy0 = cam_.viewWorldY0(), vy1 = cam_.viewWorldY1();
    int r0, r1, c0, c1;
    g.rowRange(vx0, vy0, vx1, vy1, r0, r1);
    constexpr int kBatchVerts = 6000;
    std::vector<SDL_Vertex>& verts = vertexScratch_;
    verts.clear();
    if (verts.capacity() < kBatchVerts) verts.reserve(kBatchVerts);
    const auto flush = [&]() {
        if (verts.empty()) return;
        SDL_RenderGeometry(ren_, nullptr, verts.data(), static_cast<int>(verts.size()), nullptr, 0);
        verts.clear();
    };
    for (int rr = r0; rr <= r1; ++rr) {
        g.colRange(vx0, vx1, rr, c0, c1);
        for (int cc = c0; cc <= c1; ++cc) {
            const int baseCount = g.baseCount();
            for (int b = 0; b < baseCount; ++b) {
                const int idx = g.cellIndexAt(rr, cc, b);
                if (idx < 0) continue;
                const MapCell& cell = map.atIndex(idx);
                if (!isLandCell(cell)) continue;
                const int n = polyCache_.vertCount[static_cast<std::size_t>(idx)];
                const std::size_t base = polyCache_.cellOffset[static_cast<std::size_t>(idx)];
                const int faction = std::clamp(static_cast<int>(cell.belongi), 0, colorGroups - 1);
                const SDL_Color color = !graded
                                            ? groupColors_[static_cast<size_t>(faction)]
                                            : Renderer::toColor(gradeColors[static_cast<size_t>(
                                                  std::clamp(g.tileColorIndex(idx), 0, paletteSize - 1))]
                                                                      [static_cast<size_t>(faction)]);
                for (int k = 1; k + 1 < n; ++k) {
                    const int tri[3] = {0, k, k + 1};
                    for (int v = 0; v < 3; ++v) {
                        SDL_Vertex vertex;
                        vertex.position.x =
                            static_cast<float>(cam_.toScreenX(polyCache_.wx[base + tri[v]]));
                        vertex.position.y =
                            static_cast<float>(cam_.toScreenY(polyCache_.wy[base + tri[v]]));
                        vertex.color = color;
                        vertex.tex_coord = {0.0f, 0.0f};
                        verts.push_back(vertex);
                    }
                }
                if (static_cast<int>(verts.size()) >= kBatchVerts) flush();
            }
        }
    }
    flush();

    for (int rr = r0; rr <= r1; ++rr) {
        g.colRange(vx0, vx1, rr, c0, c1);
        for (int cc = c0; cc <= c1; ++cc) {
            const int baseCount = g.baseCount();
            for (int b = 0; b < baseCount; ++b) {
                const int idx = g.cellIndexAt(rr, cc, b);
                if (idx < 0) continue;
                const MapCell& cell = map.atIndex(idx);
                if (isMountainCell(cell)) drawMountain(map, idx, r);
            }
        }
    }
    drawTerrainWaves(map, /*swamp=*/false, simTick, r);
    drawTerrainWaves(map, /*swamp=*/true, simTick, r);
    drawRivers(map);
    drawBoundaryOutline(map);
}

void MapRenderer::drawSeaWaves(const Map& map, double simTick) {
    const Config::Render::Sea& cfg = seaConfig_;
    if (cfg.minCellPx > 0.0 && cam_.cellPx() < cfg.minCellPx) return;
    const double strokePx = std::max(kWaveMinStrokePx, cfg.strokeWidthU * cam_.cellPx());
    const double sampleStep = cfg.periodU / static_cast<double>(cfg.samplesPerPeriod);
    const double waveNumber = 6.28318530717958647692 / cfg.periodU;
    const double phaseTime = simTick * cfg.phaseFrequencyPerTick + cfg.phaseOffsetRad;
    const double bobTime = simTick * cfg.bobFrequencyPerTick + cfg.bobPhaseRad;
    const double slotWidth = cfg.lengthMaxU + cfg.gapU;
    const double strokeU = strokePx / cam_.cellPx();
    const double vx0 = std::max(0.0, cam_.viewWorldX0() - strokeU);
    const double vx1 = std::min(map.worldWidth(), cam_.viewWorldX1() + strokeU);
    const double vy0 = std::max(0.0, cam_.viewWorldY0() - strokeU);
    const double vy1 = std::min(map.worldHeight(), cam_.viewWorldY1() + strokeU);
    if (vx0 > vx1 || vy0 > vy1) return;
    const double marginY = cfg.rowJitterU + cfg.amplitudeU + cfg.bobAmplitudeU + strokeU;
    const int band0 = static_cast<int>(std::floor((vy0 - marginY) / cfg.spacingU));
    const int band1 = static_cast<int>(std::floor((vy1 + marginY) / cfg.spacingU));
    const int slot0 = static_cast<int>(std::floor(vx0 / slotWidth)) - 1;
    const int slot1 = static_cast<int>(std::floor(vx1 / slotWidth));
    const int slotCount = slot1 - slot0 + 1;

    // 先生成完整世界波纹，再用海格裁剪。采样起点固定在波纹自身，两端不会随相机或格边跳变。
    seaWavePackets_.clear();
    seaWaveSamples_.clear();
    for (int band = band0; band <= band1; ++band) {
        // 每行固定横向错位，避免所有行的留白纵向对齐成条带。
        const double rowOffset = hashUnit(waveHash(0xA11CEu, band)) * slotWidth;
        for (int slot = slot0; slot <= slot1; ++slot) {
            const std::uint32_t hash = waveHash(slot, band);
            const auto random = [hash](std::uint32_t salt) {
                return hashUnit(waveHash(hash ^ salt, 0));
            };
            const double length = cfg.lengthMinU
                                  + (cfg.lengthMaxU - cfg.lengthMinU) * random(0x12345u);
            SeaWavePacket packet;
            packet.x0 = slot * slotWidth + rowOffset + cfg.gapU * 0.5
                        + (cfg.lengthMaxU - length) * random(0x23456u);
            packet.x1 = packet.x0 + length;
            packet.opacity = cfg.opacityMin
                             + (cfg.opacityMax - cfg.opacityMin) * random(0x34567u);
            packet.firstSample = seaWaveSamples_.size();
            const double phaseC = cfg.phaseAmplitudeRad * std::sin(
                phaseTime + (random(0x5EEDu) * 2.0 - 1.0) * cfg.phaseOffsetJitterRad);
            const double offsetB = cfg.bobAmplitudeU * std::sin(
                bobTime + (random(0xB0B5u) * 2.0 - 1.0) * cfg.bobPhaseJitterRad);
            const double baseY = band * cfg.spacingU
                                 + (random(0x45678u) * 2.0 - 1.0) * cfg.rowJitterU + offsetB;
            const double fadeLength = std::min(cfg.endFadeU, length * 0.5);
            // 保留既有每波长采样数，最后一个点精确落在波纹末端。
            const int steps = std::max(2, static_cast<int>(std::ceil(length / sampleStep)));
            packet.sampleStep = length / steps;
            for (int sample = 0; sample <= steps; ++sample) {
                const double localX = sample == steps ? length : sample * packet.sampleStep;
                const double x = packet.x0 + localX;
                const double u = std::clamp(std::min(localX, length - localX) / fadeLength,
                                            0.0, 1.0);
                const double fade = u * u * (3.0 - 2.0 * u);
                seaWaveSamples_.push_back(
                    {x, baseY + cfg.amplitudeU * std::sin(waveNumber * x + phaseC), fade});
            }
            packet.sampleCount = steps + 1;
            seaWavePackets_.push_back(packet);
        }
    }

    ensureTiledVertices(map);
    const TilingGeom& g = map.geom();
    std::vector<SDL_Vertex>& batch = waveVertexScratch_;
    batch.clear();
    if (batch.capacity() < kWaveBatchVerts) batch.reserve(kWaveBatchVerts);
    // SDL_RenderGeometry 的纯色顶点也必须启用混合，软件渲染/编辑器与游戏使用同一透明度。
    SDL_BlendMode previousBlend;
    SDL_GetRenderDrawBlendMode(ren_, &previousBlend);
    SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
    int r0, r1, c0, c1;
    g.rowRange(vx0, vy0, vx1, vy1, r0, r1);
    for (int rr = r0; rr <= r1; ++rr) {
        g.colRange(vx0, vx1, rr, c0, c1);
        for (int cc = c0; cc <= c1; ++cc) {
            for (int b = 0; b < g.baseCount(); ++b) {
                const int idx = g.cellIndexAt(rr, cc, b);
                if (idx < 0 || map.atIndex(idx).terrain != MapTerrain::Sea) continue;
                const int n = polyCache_.vertCount[static_cast<std::size_t>(idx)];
                if (n < 3) continue;
                const std::size_t base = polyCache_.cellOffset[static_cast<std::size_t>(idx)];
                const double* px = polyCache_.wx.data() + base;
                const double* py = polyCache_.wy.data() + base;
                double minX = px[0], maxX = px[0], minY = py[0], maxY = py[0];
                for (int i = 1; i < n; ++i) {
                    minX = std::min(minX, px[i]);
                    maxX = std::max(maxX, px[i]);
                    minY = std::min(minY, py[i]);
                    maxY = std::max(maxY, py[i]);
                }
                const int firstBand = std::max(band0, static_cast<int>(
                    std::floor((minY - marginY) / cfg.spacingU)));
                const int lastBand = std::min(band1, static_cast<int>(
                    std::floor((maxY + marginY) / cfg.spacingU)));
                for (int band = firstBand; band <= lastBand; ++band) {
                    const double rowOffset = hashUnit(waveHash(0xA11CEu, band)) * slotWidth;
                    const int firstSlot = std::max(slot0, static_cast<int>(
                        std::floor((minX - strokeU - rowOffset) / slotWidth)));
                    const int lastSlot = std::min(slot1, static_cast<int>(
                        std::floor((maxX + strokeU - rowOffset) / slotWidth)));
                    for (int slot = firstSlot; slot <= lastSlot; ++slot) {
                        const SeaWavePacket& packet = seaWavePackets_[static_cast<std::size_t>(
                            (band - band0) * slotCount + slot - slot0)];
                        if (packet.x1 + strokeU < minX || packet.x0 - strokeU > maxX) continue;
                        const int firstSample = std::clamp(static_cast<int>(
                            std::floor((minX - strokeU - packet.x0) / packet.sampleStep)), 0,
                            packet.sampleCount - 2);
                        for (int sample = firstSample; sample + 1 < packet.sampleCount; ++sample) {
                            const SeaWaveSample& a = seaWaveSamples_[packet.firstSample + sample];
                            const SeaWaveSample& z = seaWaveSamples_[packet.firstSample + sample + 1];
                            if (a.x > maxX + strokeU) break;
                            if (std::max(a.y, z.y) + strokeU < minY
                                || std::min(a.y, z.y) - strokeU > maxY)
                                continue;
                            appendClippedSeaSegment(batch, cam_, a.x, a.y, z.x, z.y,
                                                    strokeU * a.fade, strokeU * z.fade,
                                                    255.0 * packet.opacity * a.fade,
                                                    255.0 * packet.opacity * z.fade,
                                                    seaWaveColor_, px, py, n);
                            if (batch.size() >= kWaveBatchVerts) flushWaveBatch(ren_, batch);
                        }
                    }
                }
            }
        }
    }
    flushWaveBatch(ren_, batch);
    SDL_SetRenderDrawBlendMode(ren_, previousBlend);
}

void MapRenderer::drawTerrainWaves(const Map& map, bool swamp, double simTick,
                                   Renderer& /*renderer*/) {
    if (!swamp) {
        drawSeaWaves(map, simTick);
        return;
    }
    // 静态沼泽缓存：相机/窗口/地图几何不变时直接提交上一帧的屏幕顶点。
    SwampWaveCacheKey key;
    key.tiling = map.tiling();
    key.cols = map.geom().cols;
    key.rows = map.geom().rows;
    key.cellPx = cam_.cellPx();
    key.panX = cam_.panX();
    key.panY = cam_.panY();
    key.originX = cam_.toScreenX(0.0);
    key.originY = cam_.toScreenY(0.0);
    key.winW = cam_.windowWidth();
    key.winH = cam_.windowHeight();
    key.vpX = cam_.viewportX();
    key.vpY = cam_.viewportY();
    key.vpW = cam_.viewportWidth();
    key.vpH = cam_.viewportHeight();
    if (swampCacheValid_ && swampCacheKey_ == key) {
        submitWaveVertices(ren_, swampScreenVertices_);
        return;
    }
    swampScreenVertices_.clear();
    drawSwampWaveLayer(map, cam_, swampConfig_, swampColors_, swampScreenVertices_);
    swampCacheKey_ = key;
    swampCacheValid_ = true;
    submitWaveVertices(ren_, swampScreenVertices_);
}

// 河流系统 §7.2：逐条规范河边画粗线段，再对每个河顶点补画一次实心圆（圆角连接）。
// **线宽是世界量**：屏幕线宽 px = max(minPx, widthU × cellPx())，故随缩放同比变化（放大变粗、
// 缩小变细）但永不细于 minPx。几何全用双精度屏幕坐标 + 端点外扩 + 半径恰为 px/2 的圆盘，
// 消除整数取整导致的"毛刺/粗细不均"。纯渲染，不消耗任何 RNG。
// drawRivers / drawRiverOverlay 只差"边集 + 颜色"，共用本实现。
void MapRenderer::drawRivers(const Map& map) {
    drawRiverEdges(map, map.riverEdges(), Renderer::toColor(riverConfig_.color));
}

void MapRenderer::drawRiverOverlay(const Map& map, const std::vector<MapEdgeRef>& edges,
                                   const SDL_Color& color) {
    drawRiverEdges(map, edges, color);
}

void MapRenderer::drawRiverEdges(const Map& map, const std::vector<MapEdgeRef>& edges,
                                 const SDL_Color& color) {
    if (edges.empty()) return;
    const double cellPx = cam_.cellPx();
    if (riverConfig_.minCellPx > 0.0 && cellPx < riverConfig_.minCellPx) return;
    const double widthPx = std::max(riverConfig_.minPx, riverConfig_.widthU * cellPx);
    if (!(widthPx > 0.0)) return;
    const TilingGeom& g = map.geom();
    Renderer r(ren_);
    // 视野剔除的保守世界半径：线宽折算 + 1 格余量（端点圆角）。
    const double worldRadius = (cellPx > 1e-9 ? widthPx / cellPx : 1.0) + 1.0;

    std::vector<std::uint64_t> vertexKeys;
    vertexKeys.reserve(edges.size() * 2);
    for (const MapEdgeRef& ref : edges) {
        int vA = -1, vB = -1;
        if (!g.cellEdgeVertices(ref.cell, ref.edge, vA, vB)) continue;
        const std::uint64_t keyA = g.vertexKey(ref.cell, vA);
        const std::uint64_t keyB = g.vertexKey(ref.cell, vB);
        if (keyA != 0) vertexKeys.push_back(keyA);
        if (keyB != 0) vertexKeys.push_back(keyB);
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
        if (!g.cellEdge(ref.cell, ref.edge, x0, y0, x1, y1)) continue;
        if (!render::isVisibleOnScreen(cam_, 0.5 * (x0 + x1), 0.5 * (y0 + y1), worldRadius))
            continue;
        r.fillThickSegmentF(cam_.toScreenX(x0), cam_.toScreenY(y0), cam_.toScreenX(x1),
                            cam_.toScreenY(y1), widthPx, color);
    }
    if (vertexKeys.empty()) return;
    std::sort(vertexKeys.begin(), vertexKeys.end());
    vertexKeys.erase(std::unique(vertexKeys.begin(), vertexKeys.end()), vertexKeys.end());
    const double radius = widthPx * 0.5;  // 圆角半径 = 半线宽（与线段边缘严格相切）
    for (const std::uint64_t key : vertexKeys) {
        int cell = -1, vert = -1;
        if (!g.vertexFromKey(key, cell, vert)) continue;
        double wx = 0.0, wy = 0.0;
        g.cellVertex(cell, vert, wx, wy);
        if (!render::isVisibleOnScreen(cam_, wx, wy, worldRadius)) continue;
        r.fillDiscF(cam_.toScreenX(wx), cam_.toScreenY(wy), radius, color);
    }
}

void MapRenderer::drawBoundaryOutline(const Map& map) {
    const SDL_Color outline = {150, 150, 150, 255};
    Renderer r(ren_);
    const TilingGeom& g = map.geom();
    const int thick = 2;
    // 全密铺统一：逐格找"对侧无邻格"的边（地图边界边）画粗线段。方/六/三/半正/Laves 同一条路径。
    const double vx0 = cam_.viewWorldX0(), vx1 = cam_.viewWorldX1();
    const double vy0 = cam_.viewWorldY0(), vy1 = cam_.viewWorldY1();
    int r0, r1, c0, c1;
    g.rowRange(vx0, vy0, vx1, vy1, r0, r1);
    for (int rr = r0; rr <= r1; ++rr) {
        g.colRange(vx0, vx1, rr, c0, c1);
        for (int cc = c0; cc <= c1; ++cc) {
            const int baseCount = g.baseCount();
            for (int b = 0; b < baseCount; ++b) {
                const int idx = g.cellIndexAt(rr, cc, b);
                if (idx < 0) continue;
                for (int k = 0; k < g.neighborCount(idx); ++k) {
                    if (g.neighbor(idx, k) >= 0) continue;
                    double x0, y0, x1, y1;
                    if (!g.cellEdge(idx, k, x0, y0, x1, y1)) continue;
                    r.fillThickSegment(cam_.toScreenXi(x0), cam_.toScreenYi(y0),
                                       cam_.toScreenXi(x1), cam_.toScreenYi(y1), thick, outline);
                }
            }
        }
    }
}

}  // namespace lw::render
