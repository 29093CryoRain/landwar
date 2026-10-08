// BuildingRenderer.h — 建筑渲染（建筑系统规格 §7）。
// 每建筑类型一张贴图 data/building/<type>.png（白/灰前景 + 透明背景），走势力色 TintCache +
// Multiply（颜色口径与城市一致：Config::factionCityColor + render.city.iconDarken）；
// **运行期不旋转**（方向由建筑详细信息箭头表达）。
// 尺寸：dstW = lround(scale × cam.cellPx())，dstH = lround(dstW × 原生高/宽)；
// 中心 = (格中心世界坐标 x, 格中心 y + yOffset) 经 Camera::toScreenX/Y（连续版）投影。
// 方向箭头：`data/arrow2.png`（与城市产兵方向箭头同一张），按势力色烧进 TintCache，
// 旋转角 = 90° − 世界角（资产尖端朝屏幕上方），长度 0.9 格、中心 = 格中心（复用城市口径）。
// 半透明：render.building.ghostAlpha（预放置幽灵 / 队列中未建成的规划项）；❌ 覆盖图
// （data/building/invalid.png）不做势力色 tint，按原图绘制；**拆除标记与面板"拆除"图标
// 复用同一张白色 ❌**（用户定夺，不再另做红色版本）。
#pragma once

#include <array>
#include <string>
#include <vector>

#include "core/Config.h"
#include "render/Camera.h"
#include "render/Renderer.h"
#include "render/TintCache.h"
#include "world/Map.h"

namespace lw::render {

class BuildingRenderer {
public:
    BuildingRenderer(SDL_Renderer* ren, const Camera& cam) : ren_(ren), cam_(cam) {}
    // 纯几何单测构造：无 SDL 渲染器（bake/draw 在 null 下安全跳过，compute 完全可用）。
    explicit BuildingRenderer(const Camera& cam) : ren_(nullptr), cam_(cam) {}

    // 烘焙每类型的势力色贴图（cfg.factions 下标即势力 id，含中立 0）。可重复调用（F5/F7）。
    void bake(const Config& cfg);
    // 纯几何单测钩子：直接指定某类型的源图尺寸（模拟 bake 记录的 srcW/srcH）。
    void setSourceSizeForTest(int buildingType, int srcW, int srcH);
    void setInvalidSourceSizeForTest(int srcW, int srcH);
    void reloadColors(const Config& cfg) { bake(cfg); }
    // 面板图标：玩家势力色下的某建筑类型贴图（未加载 → nullptr）。供主面板建筑行用。
    SDL_Texture* iconTexture(int buildingType, int factionId) const;
    int iconWidth(int buildingType) const;
    int iconHeight(int buildingType) const;
    // 面板"拆除"图标 = 与"不可建造 ❌"同一张白色 ❌（`data/building/invalid.png`，不做 tint）。
    // 用户定夺：拆除图标不要红色 ×，用预放置不可放时那张白色 ×。
    SDL_Texture* demolishIconTexture() const;
    int demolishIconWidth() const;
    int demolishIconHeight() const;

    // ---- 纯几何（单测用，无需 SDL）----
    // 一个建筑的绘制命令。
    struct Sprite {
        int type = 0;        // BuildingType 值
        int colorIndex = 0;  // 势力色下标（= Building.ownerId）
        int cx = 0, cy = 0;  // 屏幕中心（像素，= 格中心 + yOffset 后的投影）
        int dstW = 0, dstH = 0;
        int sizeIndex = 0;   // TintCache LOD 档（须与 dstW 一起用，防放大发糊）
        // 方向箭头（type == -2）专用：朝向弧度（其余绘制项为 0）。不留量化精度损失——
        // 已建成建筑的箭头必须精确复现 Building::facingRad（规格 §7）。
        double angleRad = 0.0;
    };
    // 方向箭头（需方向建筑：炮塔/转向塔）。规格 §6.5/§7：**地图内只画方向箭头**，
    // 数值与文本信息进主面板"点选"区块（项目无世界内文本渲染）。
    // 方向拖拽阶段（多格选择）为每格各画一个指向同一鼠标点的箭头 → 一次传多条。
    struct ArrowRequest {
        int cellIndex = -1;
        double angleRad = 0.0;
        int colorIndex = 0;  // 势力色下标（= Building.ownerId；幽灵 = 玩家势力）
        // 沿箭头方向从格中心外移的距离（世界单位 U；0 = 贴着建筑中心）。定向态按下鼠标后，
        // 调用方用它在 0.3s 内把箭头"匀减速送到" buildings.csv 的 arrowRadius 上。
        double offsetCells = 0.0;
    };
    struct Frame {
        std::vector<Sprite> sprites;       // 已建成建筑
        std::vector<Sprite> ghosts;        // 半透明（预放置幽灵 + 队列中未建成的规划项）
        std::vector<Sprite> invalidMarks;  // ❌ 覆盖图（不可建造的幽灵位置）
        std::vector<Sprite> demolishMarks;    // 拆除标记（白色 ❌：这些格有排队项/己方建筑可拆除）
        std::vector<Sprite> arrows;        // 方向箭头（type 复用为 colorIndex，见 drawFrame）
    };
    // 计算当前相机/配置下的绘制命令。
    // ghostCells/ghostTypes：额外半透明项（玩家预放置幽灵；长度须一致）。
    // invalidFlags：与 ghostCells 等长；true → 该幽灵额外叠 ❌。
    // arrows：方向箭头（已建成建筑的朝向 + 预放置方向拖拽）。
    // ghostOwner = 幽灵的势力色下标（玩家势力；队列规划项也是玩家自己的）。
    // demolishMarkCells：拆除模式下要画 ❌ 的格（悬停格 + 拖拽多选时扫过的格；空 = 不画）。
    Frame compute(const Map& map, const Config& cfg, const std::vector<int>& ghostCells = {},
                  const std::vector<int>& ghostTypes = {},
                  const std::vector<char>& invalidFlags = {},
                  const std::vector<ArrowRequest>& arrows = {}, int ghostOwner = 0,
                  const std::vector<int>& demolishMarkCells = {}) const;

    void draw(const Map& map, const Config& cfg, const std::vector<int>& ghostCells = {},
              const std::vector<int>& ghostTypes = {},
              const std::vector<char>& invalidFlags = {},
              const std::vector<ArrowRequest>& arrows = {}, int ghostOwner = 0,
              const std::vector<int>& demolishMarkCells = {});
    void drawFrame(const Frame& frame, const Config& cfg);

    void release();

private:
    SDL_Renderer* ren_;
    const Camera& cam_;
    std::array<TintCache, kBuildingTypeCount> textures_;
    std::array<int, kBuildingTypeCount> srcW_{};
    std::array<int, kBuildingTypeCount> srcH_{};
    TintCache invalid_;    // data/building/invalid.png（不 tint；"不可建造"与"拆除标记"共用）
    int invalidW_ = 0, invalidH_ = 0;
    TintCache arrowTint_;  // data/arrow2.png（按势力色烘焙；下标 = 势力 id，同 colors_）
    int arrowW_ = 0, arrowH_ = 0;
    std::vector<std::array<int, 3>> colors_;  // 势力色表（bake 时留存，重烘焙用）
};

}  // namespace lw::render
