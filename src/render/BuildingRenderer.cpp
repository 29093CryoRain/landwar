// BuildingRenderer.cpp — 建筑渲染实现（建筑系统规格 §7）。
// 颜色口径与城市一致：图标色 = Config::factionCityColor(id) × render.city.iconDarken
// （cfg.factions 下标即势力 id，含中立 0）。LOD 档位走 TintCache::pickSizeIndex（不另写）。
#include "render/BuildingRenderer.h"

#include <algorithm>
#include <cmath>

#include <spdlog/spdlog.h>

#include "core/Paths.h"
#include "render/RendererUtil.h"

namespace lw::render {

namespace {

// 层级/贴图常量。
constexpr int kTerrainTexSize = 128;  // 与 CityRenderer 同档（城市/山/建筑共用 128/64/32/16）
constexpr const char* kInvalidName = "invalid";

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
    // ❌ 覆盖图：**不做势力色 tint**，按原图绘制（colors 传空 → 单份原图）。
    invalid_.load(ren_, buildingPath(dir, kInvalidName), {}, TintMode::Multiply,
                  /*grayscaleFirst=*/false, /*preserveWhite=*/0, lodSizes);
    invalidW_ = invalid_.width();
    invalidH_ = invalid_.height();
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

BuildingRenderer::Frame BuildingRenderer::compute(const Map& map, const Config& cfg,
                                                  const std::vector<int>& ghostCells,
                                                  const std::vector<int>& ghostTypes,
                                                  const std::vector<char>& invalidFlags) const {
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

    // 已建成建筑（注册表顺序 = 建造顺序；跳过墓碑）。
    for (int id = 0; id < map.buildingCount(); ++id) {
        const Building& b = map.building(id);
        if (b.id < 0) continue;
        pushSprite(frame.sprites, static_cast<int>(b.type), b.ownerId, b.cellIndex);
    }
    // 半透明项（预放置幽灵 + 队列中未建成的规划项）。
    const std::size_t n = std::min(ghostCells.size(), ghostTypes.size());
    for (std::size_t i = 0; i < n; ++i) {
        pushSprite(frame.ghosts, ghostTypes[i], static_cast<int>(colors_.size()) - 1,
                   ghostCells[i]);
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
    return frame;
}

void BuildingRenderer::draw(const Map& map, const Config& cfg,
                            const std::vector<int>& ghostCells,
                            const std::vector<int>& ghostTypes,
                            const std::vector<char>& invalidFlags) {
    drawFrame(compute(map, cfg, ghostCells, ghostTypes, invalidFlags), cfg);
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
}

void BuildingRenderer::release() {
    for (TintCache& cache : textures_) cache.release();
    invalid_.release();
}

}  // namespace lw::render
