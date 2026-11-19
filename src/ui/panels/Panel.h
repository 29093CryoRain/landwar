// Panel.h — 面板抽象（开发计划 P3，思路 6.0）。
// 纯逻辑、可单测：面板共享控制（原 DebugPanel.h 迁入）、面板状态、绘制上下文、面板接口。
// PanelManager（注册/可见性/布局读写）见 ui/panels/PanelManager.h（内联逻辑，可脱离 UI 层单测）；
// 每帧 ImGui 窗口绘制在 ui/panels/PanelManager.cpp（app lib）。
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/GameDefs.h"
#include "core/Simulation.h"  // PlayerIntent/SelectKind：面板直接读 sim 的唯一权威选择状态

namespace lw {

class Simulation;
namespace app { struct Selection; }
namespace render { class SpriteSheet; }

namespace ui {

struct CampaignObjectivePanelView;

// 面板共享控制（Application 每帧传入，面板 UI 修改后回写）——原 DebugPanel.h 中的定义迁入。
struct UiControls {
    double speed = 1.0;
    bool paused = false;
    float uiScale = 1.0f;  // UI 缩放（font 全局缩放 + 面板宽度）
    bool capitalDesignating = false;  // P15：玩家"指定首都"模式是否开启（Application 回写显示）
    // 建筑放置的中间态（Application 每帧回填，供面板给分步提示；长期思路 §16 的两段式）。
    // 选择类别本身**不在这里**：面板直接读 sim.playerIntent()（唯一权威，避免两处副本）。
    int pendingBuildCells = 0;  // ① 已选待放置的格数
    bool facingAim = false;     // 已进入②"定向态"（箭头实时指鼠标，再松手定方向入队）
};

// 面板每帧请求（Application 消费）。
struct UiRequests {
    bool reloadConfig = false;    // 重载配置（F5 等价；重建模拟，破坏当前局面）
    bool endgameSummary = false;  // 输出终局摘要到日志
    bool stepFrame = false;       // 步进一帧（F6 等价；跑一个逻辑帧后暂停）
    int selectUnitType = -1;      // 兵种图标栏点击 → 选兵种（ArmyType 值；-1=无，P2）
    bool selectNone = false;      // 最左空框点击 → 不选（kind=none，P2 修正）
    // 建筑系统 §6.1：面板 → 建筑/拆除选择（与"选兵种"互斥，同一时刻最多选一种）。
    int selectBuildingType = -1;  // 建筑图标点击 → 选建筑（BuildingType 值；-1 = 无）
    bool selectDemolish = false;     // 拆除按钮 → 进入拆除模式
    bool toggleCapitalDesignation = false;  // P15：玩家"指定首都"模式开关（无正式首都时可点）
    bool techChosen = false;      // P8：玩家本轮已做科研选择（科研弹窗设置，Application 消费）
    int  techIndex = -1;          // P8：选择的科技下标（-1 = 跳过）
    bool locateCampaignObjective = false;  // 关卡目标面板：定位下一个夺城目标
};

// 每帧实体计数（Application 计算，面板展示）。
struct DebugCounts {
    std::array<int, kMaxFactionCount> armyPerFaction{};
    int armyTotal = 0;
    int effectCount = 0;
};

// 面板状态（可见性/可移动/位置/大小）。pos/size 用 float 而非 ImVec2 → 纯逻辑可单测、
// 布局可序列化（Options.panels 持久化）。
struct PanelState {
    std::string id;         // 唯一 id（ImGui 窗口 id 用）
    std::string title;      // 显示标题（主面板开关区 / 可移动面板标题栏）
    bool visible = false;   // 是否显示
    bool movable = false;   // 是否可拖动（主面板 = false）
    bool mainPanel = false; // 主面板：固定左侧、不可隐藏、不可移动
    bool available = true;  // 当前模式是否提供该面板（自由模式隐藏仅战役面板）
    float x = 0, y = 0;     // 上次位置（持久化用）
    float w = 0, h = 0;     // 上次大小（持久化用）
};

// 面板绘制上下文：Application 每帧构建，传给各面板 draw。
// 只读模拟引用 + 双向控制（面板 UI 修改后回写）。
struct PanelCtx {
    const Simulation* sim = nullptr;
    const app::Selection* selection = nullptr;
    std::uint32_t seed = 0;         // 主随机种子（首都与后续）
    std::uint32_t mapSeed = 0;      // P6：地图随机种子（地图生成 + 山/城骰子）
    const DebugCounts* counts = nullptr;
    UiControls* controls = nullptr;
    UiRequests* requests = nullptr;
    const render::SpriteSheet* sheet = nullptr;
    // 建筑图标来源（建筑系统 §6.1）：面板要画建筑贴图，但贴图归渲染器持有（TintCache）；
    // Application 每帧填一个只读回调，面板不依赖 render/ 的具体类型。
    struct BuildingIcons {
        void* user = nullptr;
        // 取建筑贴图的 ImGui 纹理 id（玩家势力色）；无贴图返回 0。
        unsigned long long (*texture)(void* user, int buildingType) = nullptr;
        int (*width)(void* user, int buildingType) = nullptr;
        int (*height)(void* user, int buildingType) = nullptr;
        // "拆除"按钮图标 = 固定红色 ❌（与地图上的拆除标记同源）；0 = 用文字按钮兜底。
        unsigned long long (*demolishTexture)(void* user) = nullptr;
        int (*demolishWidth)(void* user) = nullptr;
        int (*demolishHeight)(void* user) = nullptr;
    } buildingIcons;
    class PanelManager* manager = nullptr;  // 主面板列出各面板开关用
    const CampaignObjectivePanelView* campaignObjective = nullptr;
};

// 面板接口：每个面板实现 id/draw；state 由 PanelManager 统一管理（注册/可见性/布局）。
class Panel {
public:
    virtual ~Panel() = default;
    virtual const std::string& id() const = 0;
    virtual void draw(PanelCtx& ctx) = 0;
    PanelState state;
};

}  // namespace lw::ui
}  // namespace lw
