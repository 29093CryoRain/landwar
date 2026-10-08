// BuildingRenderer.cpp — 建筑渲染实现（建筑系统规格 §7）。
// 颜色口径与城市一致：图标色 = Config::factionCityColor(id) × render.city.iconDarken
// （cfg.factions 下标即势力 id，含中立 0）。LOD 档位走 TintCache::pickSizeIndex（不另写）。
#include "render/BuildingRenderer.h"

#include <algorithm>
#include <cmath>

#include <spdlog/spdlog.h>

#include "core/Paths.h"
#include "render/Renderer.h"
#include "render/RendererUtil.h"

namespace lw::render {

namespace {

// 层级/贴图常量。
constexpr int kTerrainTexSize = 128;  // 与 CityRenderer 同档（城市/山/建筑共用 128/64/32/16）
constexpr const char* kInvalidName = "invalid";
// 方向箭头长度（世界单位 U；1 格 = 1.0 U，故 0.9 U 略短于一格，不压到邻格）。
constexpr double kArrowLenCells = 0.9;

std::string buildingPath(const std::string& dir, const std::string& name) {
    return dir + "/" + name + ".png";
}

}  // namespace

void BuildingRenderer::bake(const Config& cfg) {
    // 势力图标色（与 CityRenderer::bake 同一口径：主:副:黑 加权 × iconDarken）。
    colors_.clear();
    colors_.reserve(cfg.factions.size());
    for (std::size_t id = 0; id < cfg.factions.size(); ++id)
        colors_.push_back(scaledColor(cfg.factionCityColor(static_cast<int>(id)),
                                      cfg.render.city.iconDarken));
    // 建筑资产目录：Paths 常量为默认，config 可覆盖（render.building.dir）。
    const std::string dir =
        cfg.render.building.dir.empty() ? kBuildingAssetDir : cfg.render.building.dir;
    // LOD 档位**必须降序且含源图宽**，否则 TintCache 静默丢弃（规格 §7 提醒）。
    const std::vector<int> lodSizes = {kTerrainTexSize, 64, 32, 16};
    for (int t = 0; t < kBuildingTypeCount; ++t) {
        const std::string name = buildingTypeName(static_cast<BuildingType>(t));
        TintCache& cache = textures_[static_cast<size_t>(t)];
        cache.load(ren_, buildingPath(dir, name), colors_, TintMode::Multiply,
                   /*grayscaleFirst=*/false, /*preserveWhite=*/0, lodSizes);
        srcW_[static_cast<size_t>(t)] = cache.width();
        srcH_[static_cast<size_t>(t)] = cache.height();
    }
    // ❌ 覆盖图：**不做势力色 tint**，按原图绘制 → 传单份"白色"（Multiply × 白 = 原图）。
    // 注意不能传空 colors：TintCache 的颜色数 = colors.size()，空表会烘不出任何纹理
    //（texture(0) 恒 nullptr → ❌ 永远不显示）。
    invalid_.load(ren_, buildingPath(dir, kInvalidName), {{255, 255, 255}}, TintMode::Multiply,
                  /*grayscaleFirst=*/false, /*preserveWhite=*/0, lodSizes);
    invalidW_ = invalid_.width();
    invalidH_ = invalid_.height();
    // 拆除标记与面板"拆除"图标**复用这张白色 ❌**（用户定夺：不要红色 ×）。
    // 方向箭头：与城市产兵方向箭头同一张资产（`data/arrow2.png`），按**产兵箭头色口径**烘焙
    //（factionSpawnArrowColor：主:副:黑加权），下标与 colors_ 一致（= 势力 id）。
    std::vector<std::array<int, 3>> arrowColors;
    arrowColors.reserve(cfg.factions.size());
    for (std::size_t id = 0; id < cfg.factions.size(); ++id)
        arrowColors.push_back(cfg.factionSpawnArrowColor(static_cast<int>(id)));
    arrowTint_.load(ren_, kArrowAssetPath, arrowColors, TintMode::Multiply,
                    /*grayscaleFirst=*/false, /*preserveWhite=*/0, lodSizes);
    arrowW_ = arrowTint_.width();
    arrowH_ = arrowTint_.height();
}

void BuildingRenderer::setSourceSizeForTest(int buildingType, int srcW, int srcH) {
    if (buildingType < 0 || buildingType >= kBuildingTypeCount) return;
    srcW_[static_cast<size_t>(buildingType)] = srcW;
    srcH_[static_cast<size_t>(buildingType)] = srcH;
}

void BuildingRenderer::setInvalidSourceSizeForTest(int srcW, int srcH) {
    invalidW_ = srcW;
    invalidH_ = srcH;
}

SDL_Texture* BuildingRenderer::iconTexture(int buildingType, int factionId) const {
    if (buildingType < 0 || buildingType >= kBuildingTypeCount) return nullptr;
    if (factionId < 0 || factionId >= static_cast<int>(colors_.size())) return nullptr;
    return textures_[static_cast<size_t>(buildingType)].texture(factionId);
}

int BuildingRenderer::iconWidth(int buildingType) const {
    if (buildingType < 0 || buildingType >= kBuildingTypeCount) return 0;
    return srcW_[static_cast<size_t>(buildingType)];
}

int BuildingRenderer::iconHeight(int buildingType) const {
    if (buildingType < 0 || buildingType >= kBuildingTypeCount) return 0;
    return srcH_[static_cast<size_t>(buildingType)];
}

SDL_Texture* BuildingRenderer::demolishIconTexture() const { return invalid_.texture(0); }
int BuildingRenderer::demolishIconWidth() const { return invalidW_; }
int BuildingRenderer::demolishIconHeight() const { return invalidH_; }

BuildingRenderer::Frame BuildingRenderer::compute(const Map& map, const Config& cfg,
                                                  const std::vector<int>& ghostCells,
                                                  const std::vector<int>& ghostTypes,
                                                  const std::vector<char>& invalidFlags,
                                                  const std::vector<ArrowRequest>& arrows,
                                                  int ghostOwner,
                                                  const std::vector<int>& demolishMarkCells) const {
    Frame frame;
    const double cellPx = cam_.cellPx();
    const auto pushSprite = [&](std::vector<Sprite>& out, int type, int owner, int cellIndex) {
        if (type < 0 || type >= kBuildingTypeCount) return;
        if (cellIndex < 0 || cellIndex >= map.cellCount()) return;
        const Config::Building& def = cfg.buildingDef(static_cast<BuildingType>(type));
        double wx = 0.0, wy = 0.0;
        map.cellCenter(cellIndex, wx, wy);
        const int dstW = static_cast<int>(std::lround(def.scale * cellPx));
        const int srcW = srcW_[static_cast<size_t>(type)];
        const int srcH = srcH_[static_cast<size_t>(type)];
        const int dstH = (srcW > 0 && srcH > 0)
                             ? static_cast<int>(std::lround(
                                   static_cast<double>(dstW) * srcH / srcW))
                             : dstW;
        if (dstW <= 0 || dstH <= 0) return;
        // 视野剔除（多画无害、少画是 bug：保守取 sprite 外接圆半径，世界单位 U）。
        const double aspect = (srcW > 0 && srcH > 0) ? static_cast<double>(srcH) / srcW : 1.0;
        const double worldRadius = 0.5 * def.scale * std::sqrt(1.0 + aspect * aspect);
        if (!isVisibleOnScreen(cam_, wx, wy + def.yOffset, worldRadius)) return;
        Sprite s;
        s.type = type;
        s.colorIndex = owner;
        s.cx = static_cast<int>(std::lround(cam_.toScreenX(wx)));
        s.cy = static_cast<int>(std::lround(cam_.toScreenY(wy + def.yOffset)));
        s.dstW = dstW;
        s.dstH = dstH;
        s.sizeIndex = textures_[static_cast<size_t>(type)].pickSizeIndex(dstW);
        out.push_back(s);
    };

    // 方向箭头（炮塔/转向塔）：从格中心指向 angleRad，长度 1 格的一小段（世界量 → 随缩放）。
    // 用 Sprite 承载（type = colorIndex、sizeIndex = 箭头方向量化无关 → 直接存角度进 dstW/dstH
    // 会丢精度，故这里把角度放进 sizeIndex 之外的字段：见 drawFrame 的 angle 约定）。
    for (const ArrowRequest& req : arrows) {
        if (req.cellIndex < 0 || req.cellIndex >= map.cellCount()) continue;
        double wx = 0.0, wy = 0.0;
        map.cellCenter(req.cellIndex, wx, wy);
        // 沿箭头方向外移（定向态的"飞离"表现）：位置与剔除都用外移后的落点。
        wx += std::cos(req.angleRad) * req.offsetCells;
        wy += std::sin(req.angleRad) * req.offsetCells;
        if (!isVisibleOnScreen(cam_, wx, wy, kArrowLenCells)) continue;
        Sprite s;
        s.type = -2;  // 哨兵：方向箭头（区别于 -1 = ❌ 覆盖图）
        s.colorIndex = req.colorIndex;
        s.cx = static_cast<int>(std::lround(cam_.toScreenX(wx)));
        s.cy = static_cast<int>(std::lround(cam_.toScreenY(wy)));
        s.dstW = static_cast<int>(std::lround(kArrowLenCells * cellPx));  // 箭头边长（px，方形 dst）
        s.dstH = s.dstW;                                                   // 未用（保留同宽便于调试）
        s.angleRad = req.angleRad;
        s.sizeIndex = 0;
        frame.arrows.push_back(s);
    }
    // 已建成建筑（注册表顺序 = 建造顺序；跳过墓碑）。
    for (int id = 0; id < map.buildingCount(); ++id) {
        const Building& b = map.building(id);
        if (b.id < 0) continue;
        pushSprite(frame.sprites, static_cast<int>(b.type), b.ownerId, b.cellIndex);
    }
    // 半透明项（预放置幽灵 + 队列中未建成的规划项）。
    const std::size_t n = std::min(ghostCells.size(), ghostTypes.size());
    for (std::size_t i = 0; i < n; ++i) {
        // 幽灵用**幽灵拥有者**的势力色（调用方传玩家势力）——原来错用 colors_.size()-1
        //（最后一个势力），颜色与玩家不符。
        pushSprite(frame.ghosts, ghostTypes[i], ghostOwner, ghostCells[i]);
        // 不可建造 → 叠 ❌（规格 §6.4：白色 ❌ 且点击无效）。
        if (i < invalidFlags.size() && invalidFlags[i] != 0 && !frame.ghosts.empty()
            && ghostCells[i] >= 0 && ghostCells[i] < map.cellCount()) {
            const Config::Building& def =
                cfg.buildingDef(static_cast<BuildingType>(ghostTypes[i]));
            double wx = 0.0, wy = 0.0;
            map.cellCenter(ghostCells[i], wx, wy);
            const int dstW = std::max(1, static_cast<int>(std::lround(def.scale * cellPx)));
            const int dstH =
                (invalidW_ > 0 && invalidH_ > 0)
                    ? static_cast<int>(
                          std::lround(static_cast<double>(dstW) * invalidH_ / invalidW_))
                    : dstW;
            Sprite s;
            s.type = -1;  // ❌ 覆盖图
            s.colorIndex = 0;
            s.cx = static_cast<int>(std::lround(cam_.toScreenX(wx)));
            s.cy = static_cast<int>(std::lround(cam_.toScreenY(wy + def.yOffset)));
            s.dstW = dstW;
            s.dstH = dstH;
            s.sizeIndex = invalid_.pickSizeIndex(dstW);
            frame.invalidMarks.push_back(s);
        }
    }
    // 拆除标记（白色 ❌，规格 §6.6）：拆除模式下**待拆除的格**（悬停格 + 拖拽扫过的格）各画一个
    // 整格大小的 ❌；调用方已过滤掉"没有可拆除对象"的格。
    for (int demolishMarkCell : demolishMarkCells) {
        if (demolishMarkCell < 0 || demolishMarkCell >= map.cellCount()) continue;
        double wx = 0.0, wy = 0.0;
        map.cellCenter(demolishMarkCell, wx, wy);
        const int dstW = std::max(1, static_cast<int>(std::lround(cellPx)));
        const int dstH = (invalidW_ > 0 && invalidH_ > 0)
                             ? static_cast<int>(
                                   std::lround(static_cast<double>(dstW) * invalidH_ / invalidW_))
                             : dstW;
        Sprite s;
        s.type = -1;  // ❌ 哨兵（与"不可建造"同一张白色纹理）
        s.colorIndex = 0;
        s.cx = static_cast<int>(std::lround(cam_.toScreenX(wx)));
        s.cy = static_cast<int>(std::lround(cam_.toScreenY(wy)));
        s.dstW = dstW;
        s.dstH = dstH;
        s.sizeIndex = invalid_.pickSizeIndex(dstW);
        frame.demolishMarks.push_back(s);
    }
    return frame;
}

void BuildingRenderer::draw(const Map& map, const Config& cfg,
                            const std::vector<int>& ghostCells,
                            const std::vector<int>& ghostTypes,
                            const std::vector<char>& invalidFlags,
                            const std::vector<ArrowRequest>& arrows, int ghostOwner,
                            const std::vector<int>& demolishMarkCells) {
    drawFrame(compute(map, cfg, ghostCells, ghostTypes, invalidFlags, arrows, ghostOwner,
                      demolishMarkCells),
              cfg);
}

void BuildingRenderer::drawFrame(const Frame& frame, const Config& cfg) {
    if (ren_ == nullptr) return;
    const Uint8 ghostAlpha =
        static_cast<Uint8>(std::clamp(cfg.render.building.ghostAlpha, 0.0, 1.0) * 255.0 + 0.5);
    const auto blit = [&](const Sprite& s, bool ghost) {
        if (s.type < 0) {  // ❌ 覆盖图（不 tint，单份纹理）
            SDL_Texture* tex = invalid_.texture(0, s.sizeIndex);
            if (tex == nullptr) return;
            const SDL_Rect dst{s.cx - s.dstW / 2, s.cy - s.dstH / 2, s.dstW, s.dstH};
            if (ghost && ghostAlpha < 255) SDL_SetTextureAlphaMod(tex, ghostAlpha);
            SDL_RenderCopy(ren_, tex, nullptr, &dst);
            if (ghost && ghostAlpha < 255) SDL_SetTextureAlphaMod(tex, 255);
            return;
        }
        SDL_Texture* tex =
            textures_[static_cast<size_t>(s.type)].texture(s.colorIndex, s.sizeIndex);
        if (tex == nullptr) return;
        const SDL_Rect dst{s.cx - s.dstW / 2, s.cy - s.dstH / 2, s.dstW, s.dstH};
        if (ghost && ghostAlpha < 255) SDL_SetTextureAlphaMod(tex, ghostAlpha);
        SDL_RenderCopy(ren_, tex, nullptr, &dst);
        if (ghost && ghostAlpha < 255) SDL_SetTextureAlphaMod(tex, 255);
    };
    for (const Sprite& s : frame.sprites) blit(s, /*ghost=*/false);
    for (const Sprite& s : frame.ghosts) blit(s, /*ghost=*/true);
    for (const Sprite& s : frame.invalidMarks) blit(s, /*ghost=*/true);
    // 拆除标记：**不透明**（是操作提示，不是规划项；半透明会看不清"能不能拆"）。
    for (const Sprite& s : frame.demolishMarks) blit(s, /*ghost=*/false);
    // 方向箭头：`data/arrow2.png` 贴图旋转（复用城市产兵方向箭头的口径——同一张资产、同样
    // 0.9 格的方形 dst、绕中心旋转、旋转角 = 90° − 世界角、alpha 235），颜色随势力。
    if (frame.arrows.empty() || arrowTint_.count() == 0) return;
    const SDL_Rect src{0, 0, arrowTint_.width(), arrowTint_.height()};
    render::Renderer r(ren_);
    for (const Sprite& s : frame.arrows) {
        if (s.dstW <= 2) continue;
        if (s.colorIndex < 0 || s.colorIndex >= arrowTint_.count()) continue;
        SDL_Texture* tex = arrowTint_.texture(s.colorIndex);
        if (tex == nullptr) continue;
        const double degrees = 90.0 - s.angleRad * 180.0 / kPi;
        r.drawSpriteRotated(tex, src, s.cx - s.dstW / 2, s.cy - s.dstW / 2, s.dstW, s.dstW,
                            degrees, s.dstW / 2, s.dstW / 2, 235);
    }
}

void BuildingRenderer::release() {
    for (TintCache& cache : textures_) cache.release();
    invalid_.release();
    arrowTint_.release();
}

}  // namespace lw::render
