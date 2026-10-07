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
// 方向箭头长度（世界单位 U；1 格 = 1.0 U，故 0.9 U 略短于一格，不压到邻格）。
constexpr double kArrowLenCells = 0.9;
// 擦除标记（红 ❌）的固定颜色：**不随势力**（擦除是玩家模式，不属于任何势力色）；
// 与 data/building/invalid.png（白色 ❌）相乘 → 红色 ❌。面板"擦除"按钮同用这张。
constexpr std::array<int, 3> kEraseMarkColor = {229, 57, 53};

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
    // 红 ❌：同一张资产 + 固定红色（擦除标记 / 面板擦除图标）。同样不能传空颜色表。
    invalidRed_.load(ren_, buildingPath(dir, kInvalidName), {kEraseMarkColor}, TintMode::Multiply,
                     /*grayscaleFirst=*/false, /*preserveWhite=*/0, lodSizes);
    eraseW_ = invalidRed_.width();
    eraseH_ = invalidRed_.height();
}

void BuildingRenderer::setSourceSizeForTest(int buildingType, int srcW, int srcH) {
    if (buildingType < 0 || buildingType >= kBuildingTypeCount) return;
    srcW_[static_cast<size_t>(buildingType)] = srcW;
    srcH_[static_cast<size_t>(buildingType)] = srcH;
}

void BuildingRenderer::setInvalidSourceSizeForTest(int srcW, int srcH) {
    invalidW_ = srcW;
    invalidH_ = srcH;
    // ❌ 与红 ❌ 是同一张资产 → 测试钩子同时设两处，几何用例无需 bake 也能算擦除标记。
    eraseW_ = srcW;
    eraseH_ = srcH;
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

SDL_Texture* BuildingRenderer::eraseIconTexture() const { return invalidRed_.texture(0); }
int BuildingRenderer::eraseIconWidth() const { return eraseW_; }
int BuildingRenderer::eraseIconHeight() const { return eraseH_; }

BuildingRenderer::Frame BuildingRenderer::compute(const Map& map, const Config& cfg,
                                                  const std::vector<int>& ghostCells,
                                                  const std::vector<int>& ghostTypes,
                                                  const std::vector<char>& invalidFlags,
                                                  const std::vector<ArrowRequest>& arrows,
                                                  int ghostOwner, int eraseMarkCell) const {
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
        if (!isVisibleOnScreen(cam_, wx, wy, kArrowLenCells)) continue;
        Sprite s;
        s.type = -2;  // 哨兵：方向箭头（区别于 -1 = ❌ 覆盖图）
        s.colorIndex = req.colorIndex;
        s.cx = static_cast<int>(std::lround(cam_.toScreenX(wx)));
        s.cy = static_cast<int>(std::lround(cam_.toScreenY(wy)));
        s.dstW = static_cast<int>(std::lround(kArrowLenCells * cellPx));  // 箭头长度（px）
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
    // 擦除标记（红色 ❌，规格 §6.6）：擦除模式下鼠标所指、且该格**有可擦除对象**（队列项/己方建筑）
    // 时画一个整格大小的红 ❌ —— 没有可擦除对象就不画，避免"看不出这个模式在做什么"。
    if (eraseMarkCell >= 0 && eraseMarkCell < map.cellCount()) {
        double wx = 0.0, wy = 0.0;
        map.cellCenter(eraseMarkCell, wx, wy);
        const int dstW = std::max(1, static_cast<int>(std::lround(cellPx)));
        const int dstH = (eraseW_ > 0 && eraseH_ > 0)
                             ? static_cast<int>(
                                   std::lround(static_cast<double>(dstW) * eraseH_ / eraseW_))
                             : dstW;
        Sprite s;
        s.type = -1;  // ❌ 哨兵（绘制时走 eraseMarks 列表 → 红纹理）
        s.colorIndex = 0;
        s.cx = static_cast<int>(std::lround(cam_.toScreenX(wx)));
        s.cy = static_cast<int>(std::lround(cam_.toScreenY(wy)));
        s.dstW = dstW;
        s.dstH = dstH;
        s.sizeIndex = invalidRed_.pickSizeIndex(dstW);
        frame.eraseMarks.push_back(s);
    }
    return frame;
}

void BuildingRenderer::draw(const Map& map, const Config& cfg,
                            const std::vector<int>& ghostCells,
                            const std::vector<int>& ghostTypes,
                            const std::vector<char>& invalidFlags,
                            const std::vector<ArrowRequest>& arrows, int ghostOwner,
                            int eraseMarkCell) {
    drawFrame(compute(map, cfg, ghostCells, ghostTypes, invalidFlags, arrows, ghostOwner,
                      eraseMarkCell),
              cfg);
}

void BuildingRenderer::drawFrame(const Frame& frame, const Config& cfg) {
    if (ren_ == nullptr) return;
    const Uint8 ghostAlpha =
        static_cast<Uint8>(std::clamp(cfg.render.building.ghostAlpha, 0.0, 1.0) * 255.0 + 0.5);
    const auto blit = [&](const Sprite& s, bool ghost, bool erase) {
        TintCache& cache = erase ? invalidRed_ : invalid_;
        if (s.type < 0) {  // ❌ 覆盖图（不 tint，单份纹理；erase=true → 红 ❌）
            SDL_Texture* tex = cache.texture(0, s.sizeIndex);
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
    for (const Sprite& s : frame.sprites) blit(s, /*ghost=*/false, /*erase=*/false);
    for (const Sprite& s : frame.ghosts) blit(s, /*ghost=*/true, /*erase=*/false);
    for (const Sprite& s : frame.invalidMarks) blit(s, /*ghost=*/true, /*erase=*/false);
    // 擦除标记：**不透明**（是操作提示，不是规划项；半透明会看不清"能不能擦"）。
    for (const Sprite& s : frame.eraseMarks) blit(s, /*ghost=*/false, /*erase=*/true);
    // 方向箭头：实心三角形（尖端朝 angleRad 方向），颜色 = 势力色 × 0.8（与玩家指示同口径）。
    for (const Sprite& s : frame.arrows) {
        if (s.dstW <= 2) continue;
        const double angle = s.angleRad;
        const double len = static_cast<double>(s.dstW);
        const double halfW = len * 0.35;
        const double cx = static_cast<double>(s.cx), cy = static_cast<double>(s.cy);
        const double dx = std::cos(angle), dy = std::sin(angle);
        const double px = -dy, py = dx;  // 垂线
        // 尖端在格中心 + len/2 处，尾端在中心 - len/2 处（箭头以格中心为轴）。
        // 箭头形状：尖端（格中心 + len/2）+ 两个倒钩角（-len/10 处、±halfW）+ 尾凹（-len/2）。
        const double tipX = cx + dx * len * 0.5, tipY = cy + dy * len * 0.5;
        const double barbX = cx - dx * len * 0.1, barbY = cy - dy * len * 0.1;
        const double tailX = cx - dx * len * 0.5, tailY = cy - dy * len * 0.5;
        const std::array<int, 3> base =
            s.colorIndex >= 0 && s.colorIndex < static_cast<int>(colors_.size())
                ? scaledColor(colors_[static_cast<size_t>(s.colorIndex)], 0.8)
                : std::array<int, 3>{255, 255, 255};
        const SDL_Color col{static_cast<Uint8>(base[0]), static_cast<Uint8>(base[1]),
                            static_cast<Uint8>(base[2]), 235};
        const SDL_Vertex verts[4] = {
            {{static_cast<float>(tipX), static_cast<float>(tipY)}, col, {0.0f, 0.0f}},
            {{static_cast<float>(barbX + px * halfW), static_cast<float>(barbY + py * halfW)}, col,
             {0.0f, 0.0f}},
            {{static_cast<float>(tailX), static_cast<float>(tailY)}, col, {0.0f, 0.0f}},
            {{static_cast<float>(barbX - px * halfW), static_cast<float>(barbY - py * halfW)}, col,
             {0.0f, 0.0f}},
        };
        const int idx[6] = {0, 1, 2, 0, 2, 3};
        SDL_RenderGeometry(ren_, nullptr, verts, 4, idx, 6);
    }
}

void BuildingRenderer::release() {
    for (TintCache& cache : textures_) cache.release();
    invalid_.release();
    invalidRed_.release();
}

}  // namespace lw::render
