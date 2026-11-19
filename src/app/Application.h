// Application.h — SDL 窗口应用（翻新计划 Phase 7/8，§3.1 app/；开发计划 P1 菜单阶段）。
// 职责：SDL 窗口/渲染器初始化（复用 scaffold 的 SDL/IMG/ImGui 序列，含软渲染兜底）、
// 固定步长主循环（§3.7：模拟 1/60s/tick，渲染独立帧率）、Phase 8 交互
// （InputManager 事件→动作、Camera 缩放/平移、点选、DebugPanel、F5 重载配置、F12 截图）、
// P1 菜单阶段（skipMenu=false 时先跑菜单，点「开始游戏」后按 Options 构建 Simulation）。
// 交互只改渲染节奏与视图，绝不触碰 sim RNG/状态 → 确定性回放始终成立。
// 退出：窗口关闭按钮（SDL_QUIT）。ESC=暂停并打开退出确认；确认中再次按 ESC=继续游戏。
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <SDL.h>

#include "app/InputManager.h"
#include "campaign/Campaign.h"
#include "campaign/CampaignProgress.h"
#include "campaign/CampaignRun.h"
#include "core/GameDefs.h"
#include "core/MathUtil.h"
#include "core/Options.h"
#include "core/Paths.h"
#include "core/Simulation.h"
#include "render/ArmyRenderer.h"
#include "render/Camera.h"
#include "render/BuildingRenderer.h"
#include "render/CityMarkerRenderer.h"
#include "render/CityRenderer.h"
#include "render/CombatEffectRenderer.h"
#include "render/MapRenderer.h"
#include "render/ProjectileRenderer.h"
#include "render/SpriteSheet.h"
#include "ui/DebugPanel.h"             // 主面板（P3：固定左侧、不可移动/隐藏）
#include "ui/CampaignScreen.h"
#include "ui/panels/MessagePanel.h"     // 消息面板占位壳（P4 填充真实内容）
#include "ui/panels/PanelManager.h"     // 多面板管理器（P3）

namespace lw {

class Application {
public:
    // seed/configPath/optionsPath 供菜单构建与 F5 重载用；skipMenu=true 跳过菜单直接开始
    // （--load/--screenshot/--no-menu）。模拟在 run() 中构建（菜单后）或经 setPrebuilt 注入。
    Application(std::uint32_t seed, std::string configPath, std::string optionsPath, bool skipMenu);
    ~Application();

    // 不可拷贝（持有 SDL 资源与唯一模拟）。
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    // ---- 交互 QA 钩子（tools/qa_building_click.cpp；`更新日志` 未发布期的一次性探针）----
    // 建筑放置依赖 SDL 事件序列 + ImGui 捕获状态，按帧轮询式的单测覆盖不到；这些钩子让
    // 外部进程能起真窗口、合成鼠标事件并驱动完整循环，从而断言"点击己方格 → 入队"。
    // 生产路径不调用它们（零开销：仅若干 const/内联转发）。
    bool initWindowForTest(Options options);   // = init()：建窗口/渲染器/ImGui/面板
    bool initGameForTest();                    // = run() 的"开始游戏"分支：建模拟 + 初始化玩家意图
    Simulation& debugSim() { return sim_; }
    render::Camera& debugCamera() { return camera_; }
    void debugSelectBuilding(int buildingType);  // 等价于点主面板建筑图标
    void debugQueueSyntheticClick(int x, int y); // 合成一次左键按下+松开
    void debugQueueMouseMove(int x, int y);      // 合成一次鼠标移动（定悬停格）
    void debugQueueMouseDown(int x, int y);      // 合成一次左键按下（配合 move/up 表达拖拽）
    void debugQueueMouseUp(int x, int y);        // 合成一次左键松开
    void debugFrameForTest();                    // 走一帧 processEvents/applyInputs/renderFrame
    // 把当前帧存成 PNG（QA 视觉核对用；无显示器时配 SDL_VIDEODRIVER=offscreen 亦可出图）。
    void debugSaveScreenshot(const std::string& path);
    const app::InputActions& debugActions() const { return input_.actions(); }
    int debugHoveredBuildCell() const { return hoveredBuildCell(); }
    // 拆除模式下要画 ❌ 的格（QA 探针断言用）。
    std::vector<int> debugDemolishMarkCells() const;
    bool debugMouseCaptured() const;
    std::size_t debugPendingCells() const { return pendingPlaceCells_.size(); }
    // 待放置格列表（QA 探针断言"非法格是否在松手时被剔除"）。
    const std::vector<int>& debugPendingCellsList() const { return pendingPlaceCells_; }
    void debugSelectDemolish();                     // 等价于点主面板"拆除"
    std::vector<int> debugGhostCells() const;    // 当前帧会画的幽灵格（含队列规划项）
    // 当前帧会画的方向箭头（QA 探针断言渲染时机：点选建筑 / 预放置）。
    std::vector<render::BuildingRenderer::ArrowRequest> debugArrows() const;
    // 当前帧**渲染器实际产出**的箭头 sprite（QA 探针断言"offset 真的作用到了画面位置"）。
    std::vector<render::BuildingRenderer::Sprite> debugArrowSprites() const;
    bool debugDirectionDragging() const { return aiming_; }
    // 清掉未完成的放置状态（QA 探针在场景之间复位用；等价于按 ESC 取消/切换选择）。
    void debugCancelPendingPlacement() { cancelPendingPlacement(); }
    // 把"箭头飞离"动画的起点设成"距今 elapsedMs 毫秒前"（QA 探针按可控时间断言位移曲线；
    // 不写这行就只能按真实时钟采样，动画 0.3s 的中间值测不到）。**0 也照样武装**（elapsed = 0）。
    void debugSetArrowFlyElapsedMs(std::uint64_t elapsedMs) {
        aimFlyStartMs_ = SDL_GetTicks64() - elapsedMs;
    }
    // 取消"飞离"武装（等价于 `aimFlyStartMs_ == 0` 的未按下状态；探针里用来找"半途"起点）。
    void debugClearArrowFly() { aimFlyStartMs_ = 0; }
    // 设置暂停（QA 探针验证"暂停时纯渲染动画照常推进"）。
    void debugSetPaused(bool paused) { paused_ = paused; }

    int run();  // 返回进程退出码（0 = 正常退出）。

    // P1：注入已构建的 Simulation（--load 读档）；随后 run() 直接进游戏（跳过菜单）。
    void setPrebuilt(Simulation sim);
    // P1：CLI --map 覆盖（菜单地图选择的预填/直接开始时的地图覆盖）。
    void setMapOverride(std::string path) { mapOverride_ = std::move(path); }
    // P6：CLI --map-seed 覆盖（地图种子；否则用 options_.map.randomSeed，菜单字段权威）。
    void setCliMapSeed(std::uint32_t s) { cliMapSeed_ = s; }

    // 时间控制（main.cpp 从 --speed 设置；运行中由 InputManager/DebugPanel 接管）。
    void setSpeed(double speed) { speed_ = speed; }
    void setPaused(bool paused) { paused_ = paused; }

    // QA 钩子：跑到 tick==targetTick 时把当前帧存到 path 并退出（视觉对拍/自动截图用）。
    void setScreenshot(const std::string& path, int targetTick) {
        screenshotPath_ = path;
        screenshotTick_ = targetTick;
    }

private:
    bool init();              // SDL/渲染器/精灵表/ImGui/相机/渲染器组（尺寸来自 uiConfig_）
    void processEvents();     // SDL 事件 → InputManager + ImGui 透传 + 退出
    void applyInputs();       // 本帧输入意图 → 相机/倍速/暂停/点选/截图/重载
    void renderFrame();       // 清黑 → 地图 → 兵 → 特效 → 指示圈 → ImGui 面板 → Present
    void computeCounts();     // 每帧统计兵/每势力兵数/特效数（DebugPanel 展示）
    void pickSelection();     // 左键单击：点选兵/城市/陆地格
    int playerFactionId() const;      // 玩家操控势力 id（Faction.aiId==1）；0=无（P2）
    void updatePlayerIntent();        // 玩家意图：兵种键/城市点击/悬停城/校验（P2）
    void initPlayerIntent();          // 有玩家：初始意图（普通兵+首都）+ 进入即暂停（P2 修正）
    void reloadConfig();      // F5/面板按钮：读盘重建模拟（同种子重启，调试）
    void reloadPalette();     // F7：按当前 uiConfig_ 重烘焙全部势力色（不重建模拟，⑫）
    bool applyPaletteColors();  // 按 uiConfig_ 重烘焙 兵表/山/城/标记/特效 颜色（init/F5/F7 共用）
    void rebuildTilePalette();  // 仅重算 tileColors_/tileGradeColors_（双色密铺分档；buildSimulation 后当前地图就绪时用）
    void endgameSummary();    // 输出终局摘要到日志（headless --summary 同款）
    void takeScreenshot();    // F12：自动命名 userdata/screenshots/screenshot_N.png
    void saveScreenshot(const std::string& path);  // RenderReadPixels + IMG_SavePNG
    static double cycleSpeed(double cur, int dir);  // 在 1/2/4/8 档间步进

    // P3 面板系统：
    void setupPanels();       // 注册主面板 + 可移动面板，恢复 options.panels 布局
    void syncPanelLayout();   // 把当前面板布局写回 options_.panels（退出持久化）
    // P4 消息：每帧取走 sim 事件 → 消息面板（drain）。
    void drainEvents();
    // P8 玩家科研三选一弹窗：玩家势力 researchPending 时绘制（点选/跳过写回 req），
    // 由 renderFrame 强制暂停并在选后恢复。
    void drawTechResearchModal(ui::UiRequests& req);
    void drawExitConfirmModal(ui::UiControls& ctrl);
    void drawCampaignResultModal();
    void locateNextCampaignObjective();
    bool advanceSimulationTick();
    bool startCampaignAttempt(const std::string& levelId, std::string* error = nullptr);
    void applyCampaignResult();

    // P1 菜单阶段：
    bool runMenu();           // 菜单循环；返回是否点「开始游戏」
    // ---- 建筑系统 §6：玩家放置/拆除交互（唯一实现，见 Application.cpp）----
    // 鼠标当前位置对应的地图格（ImGui 未捕获鼠标时才有效；越界/海格返回 -1）。
    int hoveredBuildCell() const;
    // 处理一帧的建筑交互（选中建筑/拆除时由 applyInputs 调用）。
    void updateBuildingInteraction();
    // 需要方向的建筑的第二阶段（箭头拖拽）判定。
    bool buildingNeedsFacing(int type) const;
    // 清空未完成的放置状态（切换选择/退出模式/ESC 取消时调用）。
    void cancelPendingPlacement();
    // 把鼠标从 (fromX,fromY) 到 (toX,toY) 实际经过的格按顺序追加（世界坐标线段采样 + 去重）。
    void appendMousePath(std::vector<int>& out, double fromX, double fromY, double toX, double toY);
    // 收集本帧幽灵（预放置 + **始终渲染的**队列规划项）与 ❌ 标记，供 BuildingRenderer。
    // demolishMarkCells：拆除模式下要画 ❌ 的格（悬停格 + 拖拽扫过的格；空 = 不画）。
    void collectBuildingGhosts(std::vector<int>& cells, std::vector<int>& types,
                               std::vector<char>& invalid,
                               std::vector<int>& demolishMarkCells) const;
    // 收集本帧方向箭头（建筑详细信息的渲染时机：点选建筑 / 玩家预放置 + 定向态）。
    void collectBuildingArrows(std::vector<render::BuildingRenderer::ArrowRequest>& arrows) const;

    bool ensureSimulation();  // 确保 sim_ 就绪（prebuilt 或从 options 构建）
    bool buildSimulation();   // 按 options_/mapOverride_/configPath_ 构建 Simulation
    // 应用当前地图选择到 cfg（--map 覆盖 > 菜单 options 选择 > 随机图生成 > config 默认）。
    // buildSimulation 与 reloadConfig 共用 → F5 重载不会把地图重置回 config.json 默认（P5 改版修复）。
    // P6：Kind::Random 时生成 fully-resolved map data in memory。
    void resolveMapSelection(Config& cfg);
    // P6：地图尺寸可能与 config 默认不同（随机图长宽可调）→ 重配屏幕变换 tf_ 与相机
    // （否则相机 mapW/mapH、tf_.mapHeight 按旧尺寸算 → 大图放大后平移够不到边缘，2026-08-06）。
    void syncCameraToMap();
    // P6：当前生效的地图种子（CLI --map-seed 覆盖，否则 = 菜单 options 字段）。
    std::uint32_t effectiveMapSeed() const { return cliMapSeed_ ? *cliMapSeed_ : options_.map.randomSeed; }
    // （uiConfig_ 声明见成员区——必须在 configPath_/options_ 之后，避免初始化顺序读取未初始化成员）

    Simulation sim_;
    SDL_Window* win_ = nullptr;
    SDL_Renderer* ren_ = nullptr;
    bool vsync_ = false;  // 渲染器 vsync 是否生效（生效则 Present 自限帧率，不再 SDL_Delay）
    bool imguiReady_ = false;
    math::ScreenTransform tf_;
    render::Camera camera_;
    render::SpriteSheet sheet_;
    std::unique_ptr<render::MapRenderer> mapRenderer_;
    std::unique_ptr<render::CityRenderer> cityRenderer_;  // P13：基建格贴图 + 等级图标 + 细线围区
    std::unique_ptr<render::ArmyRenderer> armyRenderer_;
    std::unique_ptr<render::CombatEffectRenderer> effectRenderer_;
    std::unique_ptr<render::ProjectileRenderer> projectileRenderer_;  // 子弹（P9）
    std::unique_ptr<render::CityMarkerRenderer> cityMarker_;  // 玩家产兵城/悬停指示圈（P2）
    std::unique_ptr<render::BuildingRenderer> buildingRenderer_;  // 建筑 + 预放置幽灵（建筑系统 §7）
    // P2 悬停/选中城 id（= Map.cities() 下标；-1 = 无）。2026-08-07：由坐标改为 id，
    // 渲染时经 map 解析成 CityTarget（中心 + w/h）→ 指示环/箭头可随城市基建地块尺寸缩放。
    int hoverCityId_ = -1;   // 悬停城（四箭头指示）
    int selCityId_ = -1;     // 选中产兵城（旋转环指示；与 PlayerIntent 中心坐标同步）
    bool capitalDesignationMode_ = false;  // P15：玩家"指定首都"模式（点击己方城指定候补新都）
    // ---- 建筑系统 §6：玩家放置/拆除交互状态 ----
    // 方向二段式（长期思路 §16）：① 点选/拖选格 → ② 箭头实时指向鼠标，再次按下-拖出-松手入队。
    // 方向箭头只在①有已选格、以及②定向态时画；**鼠标只悬停（还没点选）不画箭头**。
    std::vector<int> pendingPlaceCells_;   // ① 已选格（顺序 = 鼠标落点顺序）
    bool aiming_ = false;                  // 已进入②"定向态"（下一次松手 = 定方向并入队）
    // ②定向态"箭头飞离建筑"动画：第二段按下鼠标的时刻（SDL_GetTicks64 毫秒；0 = 未按下）。
    std::uint64_t aimFlyStartMs_ = 0;
    // 上一帧鼠标的世界坐标（拖拽选格时与当前点连成线段采样；跨手势由 leftDown 重新播种）。
    double lastMouseWorldX_ = 0.0;
    double lastMouseWorldY_ = 0.0;
    ui::PanelManager panels_;    // 面板管理器（P3：主面板 + 可移动面板）
    ui::MessagePanel* messagePanel_ = nullptr;  // 消息面板（P4；PanelManager 持有，仅存指针）
    ui::CampaignObjectivePanel* campaignObjectivePanel_ = nullptr;
    int campaignObjectiveLocateIndex_ = 0;

    std::uint32_t seed_ = 42;          // 模拟种子（主种子，F5 重载用）
    std::optional<std::uint32_t> cliMapSeed_;  // P6：CLI --map-seed 覆盖（地图种子）
    std::string configPath_ = kDefaultConfigPath;  // F5 重载用
    std::string optionsPath_ = kDefaultOptionsPath;  // 菜单选项路径（开始游戏时保存；userdata/）
    std::string mapOverride_;          // CLI --map 覆盖
    std::optional<MapDefinition> resolvedMapDefinition_;
    Options options_;                  // 菜单选项（启动时从 optionsPath_ 读取）
    std::vector<std::array<int, 3>> tileColors_;  // 地块填色（运行时势力数量）
    std::vector<std::vector<std::array<int, 3>>> tileGradeColors_;  // 双色密铺分档配色
    Config uiConfig_;                  // init() 的窗口/相机尺寸来源（菜单阶段 sim 未构建）。
                                       // 声明在 configPath_/optionsPath_/options_ 之后 →
                                       // 初始化顺序保证 ctor 中读取它们时已就绪。
    bool skipMenu_ = false;            // 跳过菜单（--load/--screenshot/--no-menu）
    bool menuStarted_ = false;         // 菜单已点「开始游戏」
    bool prebuilt_ = false;            // 经 setPrebuilt 注入（--load）
    bool simReady_ = false;            // sim_ 已构建/注入
    std::vector<std::string> mapFiles_;  // data/maps/ 下地图文件列表（菜单）
    app::InputManager input_;
    std::vector<SDL_Event> pendingSyntheticEvents_;  // QA 钩子用（见 debugQueueSyntheticClick）
    app::Selection selection_;
    ui::DebugCounts counts_;

    double speed_ = 1.0;   // 倍速（§3.7：只影响渲染节奏；档位 0.25x~8x）
    bool paused_ = false;  // 暂停（不 tick）
    bool stepPending_ = false;  // 步进（F6/面板按钮）：暂停状态下推进一帧，见 run()
    bool exitConfirm_ = false;  // ESC 后显示退出确认面板
    bool returnToMenu_ = false; // 确认退出后结束当前游戏循环
    bool returnToCampaignSelect_ = false;  // 关卡局内返回选关
    bool campaignMenuRequested_ = false;
    bool campaignMode_ = false;
    bool campaignLibraryLoaded_ = false;
    bool campaignProgressLoaded_ = false;
    std::string campaignLevelId_;
    std::string campaignLoadError_;
    CampaignLibrary campaignLibrary_;
    campaign::CampaignProgress campaignProgress_{kDefaultCampaignProgressPath};
    CampaignRun campaignRun_;
    ui::CampaignScreenState campaignScreen_;
    bool campaignRetryRequested_ = false;
    bool campaignContinueRequested_ = false;
    bool campaignReturnRequested_ = false;
    bool campaignVictoryPersisted_ = false;
    std::string campaignPersistError_;
    float uiScale_ = 2.0f; // UI 缩放（FontGlobalScale + 面板宽度；默认 2.0，2026-08-03 用户定夺）
    bool quit_ = false;
    int screenshotCounter_ = 0;
    std::string screenshotPath_;  // 非空 = 截图 QA 钩子激活
    int screenshotTick_ = -1;     // 截图目标 tick
    bool screenshotTaken_ = false;
};

}  // namespace lw
