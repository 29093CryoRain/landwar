// Application.cpp — SDL 窗口应用实现（翻新计划 Phase 7/8）。
#include "app/Application.h"
#include "app/PausePolicy.h"

#include <imgui.h>
#include <SDL_image.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <sstream>
#include <string>

#include "core/GameDefs.h"
#include "core/FixedTimestep.h"
#include "core/Paths.h"
#include "sim/ai/ProductionAI.h"
#include "sim/components.h"
#include "sim/ConquestRules.h"
#include "sim/systems/BuildingRules.h"
#include "ui/ImGuiSetup.h"
#include "ui/Menu.h"
#include "ui/UiScale.h"
#include "ui/UiText.h"
#include "ui/panels/LeaderboardPanel.h"  // 3.7：排行榜独立面板
#include "ui/panels/StatsPanel.h"  // P11：统计面板注册
#include "ui/panels/TechPanel.h"   // P8：科技面板注册
#include "ui/panels/TechText.h"    // 效果行唯一入口（弹窗与面板共用，颜色一致）
#include "world/MapGenerator.h"

namespace lw {

namespace {
constexpr double kZoomStep = 1.1;  // 每次滚轮缩放的倍率
// 需方向建筑"定向态"确认方向的最小距离（世界单位 U；1 格 = 1 U）：松手点离锚点格中心
// 小于这个距离就当作"没在指定方向"（原地再点一下不该以随机朝向入队）。0.6 U ≈ 出格距离。
constexpr double kFacingConfirmMinCells = 0.6;
// 定向态（第二段按下鼠标）箭头"飞离建筑"的时长（秒）：位移曲线 = 匀减速（初速 2R/T、末速 0），
// s(u) = R(2u − u²)，终点半径 = buildings.csv 的 arrowRadius（世界单位 U）。
constexpr double kArrowFlySeconds = 0.3;
// 拖拽取格的采样步长（世界单位 U）：1/4 格 ≪ 任何密铺的格尺寸 → "鼠标扫过的格"不会漏。
constexpr double kPathSampleStepCells = 0.25;
// 单次手势的待放置格上限（防御：快速长距离拖拽 / 合成事件跳跃）。
constexpr int kMaxPendingCells = 256;

std::string campaignReasonText(const Config& config, const CampaignOutcome& outcome) {
    switch (outcome.reasonCode) {
        case CampaignOutcome::Reason::PlayerEliminated:
            return ui::uiText(config, "ui.campaign_reason_player_eliminated.text");
        case CampaignOutcome::Reason::RescueTargetEliminated:
            return ui::uiText(config, "ui.campaign_reason_rescue_target_eliminated.text");
        case CampaignOutcome::Reason::ObjectiveCompleted:
            return ui::uiText(config, "ui.campaign_reason_objective_completed.text");
        case CampaignOutcome::Reason::TimeExpired:
            return ui::uiText(config, "ui.campaign_reason_time_expired.text");
        case CampaignOutcome::Reason::None:
            break;
    }
    return outcome.reason;
}

std::string campaignFactionName(const Config& config, int factionId) {
    if (factionId == 0) return ui::uiText(config, "ui.campaign_progress_neutral.text");
    if (factionId > 0 && factionId < static_cast<int>(config.factions.size()))
        return config.factions[static_cast<std::size_t>(factionId)].name;
    return std::to_string(factionId);
}

bool objectiveOwnerAlliedToPlayer(const Simulation& sim, int owner, int playerFaction) {
    if (owner == playerFaction) return true;
    if (owner <= 0 || owner >= sim.factionCount() || playerFaction <= 0
        || playerFaction >= sim.factionCount()) {
        return false;
    }
    return sim.faction(owner).alive && sim.faction(playerFaction).alive
           && areAllied(sim.factions(), owner, playerFaction);
}

std::string campaignObjectiveProgressText(const Simulation& sim, const CampaignRun& run) {
    const Config& config = sim.config();
    const CampaignObjective& objective = run.objective();
    std::ostringstream out;
    switch (objective.type) {
        case CampaignObjectiveType::Unify:
            out << ui::uiText(config, "ui.campaign_progress_not_unified.text");
            break;
        case CampaignObjectiveType::Survive: {
            const std::uint64_t remaining =
                sim.tickCount() < run.targetTick() ? run.targetTick() - sim.tickCount() : 0;
            out << ui::uiText(config, "ui.campaign_progress_survive_remaining.text") << ": "
                << (static_cast<double>(remaining) / config.sim.tickRate) << " s";
            break;
        }
        case CampaignObjectiveType::Eliminate:
        case CampaignObjectiveType::Rescue: {
            const bool alive =
                objective.targetFaction && *objective.targetFaction > 0
                && *objective.targetFaction < sim.factionCount()
                && sim.faction(*objective.targetFaction).alive;
            out << ui::uiText(
                       config, objective.type == CampaignObjectiveType::Eliminate
                                   ? "ui.campaign_progress_target_faction.text"
                                   : "ui.campaign_progress_rescue_target.text")
                << ": "
                << ui::uiText(config, alive ? "ui.campaign_progress_alive.text"
                                           : "ui.campaign_progress_eliminated.text");
            break;
        }
        case CampaignObjectiveType::CaptureCity: {
            if (objective.cityAnchors.size() == 1) {
                const int anchor = objective.cityAnchors.front();
                const auto city = std::find_if(
                    sim.map().cities().begin(), sim.map().cities().end(),
                    [&](const City& value) { return value.baseIndex == anchor; });
                const std::string owner =
                    city == sim.map().cities().end()
                        ? ui::uiText(config, "ui.campaign_progress_missing_city.text")
                        : campaignFactionName(config, city->ownerId);
                out << ui::uiText(config, "ui.campaign_progress_city_owner.text") << ": "
                    << owner;
            } else {
                int captured = 0;
                for (int anchor : objective.cityAnchors) {
                    const auto city = std::find_if(
                        sim.map().cities().begin(), sim.map().cities().end(),
                        [&](const City& value) { return value.baseIndex == anchor; });
                    if (city != sim.map().cities().end()
                        && objectiveOwnerAlliedToPlayer(sim, city->ownerId,
                                                        kCampaignPlayerFaction)) {
                        ++captured;
                    }
                }
                out << ui::uiText(config, "ui.campaign_progress_cities_captured.text") << ": "
                    << captured << "/" << objective.cityAnchors.size();
            }
            break;
        }
    }
    if (run.hasDeadline()) {
        const std::uint64_t remaining =
            sim.tickCount() < run.deadlineTick() ? run.deadlineTick() - sim.tickCount() : 0;
        out << " · " << ui::uiText(config, "ui.campaign_progress_time_remaining.text")
            << ": " << (static_cast<double>(remaining) / config.sim.tickRate) << " s";
    }
    return out.str();
}

}  // namespace

Application::Application(std::uint32_t seed, std::string configPath, std::string optionsPath,
                         bool skipMenu)
    // 初始化顺序 = 成员声明顺序（seed_/configPath_/optionsPath_/options_/uiConfig_/skipMenu_）。
    // 注意：options_/uiConfig_ 在 ctor 里读取 optionsPath_/configPath_，二者必须先于它们初始化。
    : seed_(seed),
      configPath_(std::move(configPath)),
      optionsPath_(std::move(optionsPath)),
      options_(Options::loadFromFile(optionsPath_.empty() ? kDefaultOptionsPath : optionsPath_)),
      // init() 需要窗口/相机尺寸，而模拟在菜单后才构建——用 configPath 加载的 Config 兜底
      // （--load 时 setPrebuilt 会用存档 config 覆盖）。
      uiConfig_(Config::loadFromFile(configPath_.empty() ? kDefaultConfigPath : configPath_)),
      skipMenu_(skipMenu) {}

void Application::setPrebuilt(Simulation sim) {
    sim_ = std::move(sim);
    prebuilt_ = true;
    simReady_ = true;
    skipMenu_ = true;        // 读档直接开始，不进菜单
    uiConfig_ = sim_.config();  // 窗口尺寸以存档 config 为准
}

Application::~Application() {
    // 清理顺序：渲染器组 → 精灵表纹理 → ImGui → SDL 渲染器/窗口。
    // 纹理是渲染器创建的，必须先于渲染器销毁；ImGui 后端的绘制数据依赖渲染器。
    campaignScreen_.releaseTextures();
    mapRenderer_.reset();
    cityRenderer_.reset();  // P13：纹理是渲染器创建的，必须先于渲染器销毁
    armyRenderer_.reset();
    effectRenderer_.reset();
    cityMarker_.reset();  // 纹理是渲染器创建的，必须先于渲染器销毁
    buildingRenderer_.reset();  // 建筑贴图（TintCache）同理
    sheet_.release();
    if (imguiReady_) {
        ui::shutdownImGui();
        imguiReady_ = false;
    }
    if (ren_) {
        SDL_DestroyRenderer(ren_);
        ren_ = nullptr;
    }
    if (win_) {
        SDL_DestroyWindow(win_);
        win_ = nullptr;
    }
    SDL_Quit();
}

bool Application::init() {
#if defined(_WIN32) && defined(SDL_HINT_WINDOWS_DPI_AWARENESS)
    // 让 SDL 按显示器物理像素渲染，避免 Windows 把整个窗口作为位图放大。
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        spdlog::critical("SDL_Init failed: {}", SDL_GetError());
        return false;
    }
    // 2026-08 工程改进：运行期产物（options/随机图/截图）统一入 userdata/。
    if (!ensureUserDataDirs()) {
        spdlog::warn("userdata dirs unavailable; options/maps/screenshots may fail to save");
    }

    const auto& rcfg = uiConfig_.render;

    // 默认 16:10 画布以 1680×1050 启动，小屏幕上继续等比缩小。
    constexpr int kPreferredWindowWidth = 1680;
    constexpr int kPreferredWindowHeight = 1050;
    int dispW = 1920, dispH = 1080;  // 兜底（拿不到显示器信息时）
    SDL_Rect bounds;
    if (SDL_GetDisplayBounds(0, &bounds) == 0) {
        dispW = bounds.w;
        dispH = bounds.h;
    }
    const double fitWidth = std::min<double>(kPreferredWindowWidth, 0.9 * dispW);
    const double fitHeight = std::min<double>(kPreferredWindowHeight, 0.9 * dispH);
    const double scale =
        std::min({1.0, fitWidth / rcfg.windowWidth, fitHeight / rcfg.windowHeight});
    const int winW = static_cast<int>(rcfg.windowWidth * scale);
    const int winH = static_cast<int>(rcfg.windowHeight * scale);

    win_ = SDL_CreateWindow("landwar", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, winW, winH,
                            SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (!win_) {
        spdlog::critical("SDL_CreateWindow failed: {}", SDL_GetError());
        return false;
    }

    // 请求 vsync：无上限帧率会烧满 CPU（每帧还要画 ~1 万地图格 fillRect），系统一旦有
    // 其他负载，帧时间抖动 → 固定步长 accumulator 追不上 → 游戏卡成慢动作。
    // 锁定到显示器刷新率后 1 帧 ≈ 1/60s，accumulator 天然同步，不再忙转。
    ren_ = SDL_CreateRenderer(win_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren_) {
        spdlog::warn("accelerated renderer (vsync) unavailable ({}), retry without vsync",
                     SDL_GetError());
        ren_ = SDL_CreateRenderer(win_, -1, SDL_RENDERER_ACCELERATED);
    }
    if (!ren_) {
        spdlog::warn("accelerated renderer unavailable ({}), falling back to software",
                     SDL_GetError());
        ren_ = SDL_CreateRenderer(win_, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!ren_) {
        spdlog::critical("SDL_CreateRenderer failed: {}", SDL_GetError());
        return false;
    }
    // 确认 vsync 是否真的生效（SDL 2.0.18+：返回 0 = 生效；软件兜底/驱动不支持时返回 -1）。
    vsync_ = (SDL_RenderSetVSync(ren_, 1) == 0);
    if (vsync_) {
        spdlog::info("vsync enabled (frame rate locked to display refresh)");
    } else {
        spdlog::warn("vsync unavailable, will use SDL_Delay frame limiter");
    }
    // 全帧合成开启 alpha 混合（半透明爆炸圆/地雷闪烁/兵 sprite 都需要）。
    SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
    // 逻辑尺寸固定为窗口设计尺寸：窗口可拉伸缩放，渲染空间不变（缩放下不花屏，见验收）。
    SDL_RenderSetLogicalSize(ren_, rcfg.windowWidth, rcfg.windowHeight);
    spdlog::info("window {}x{} created (display {}x{}, scale {:.3f})", winW, winH, dispW, dispH,
                 scale);

    // 屏幕坐标变换（toscreenx/y，y 翻转）来自 config；相机（缩放/平移）基于它。
    // P12：密铺世界范围（六/三角非整数；方 = 格数）由 config tiling + 尺寸推导。
    const auto& mcfg = uiConfig_.map;
    const TilingGeom tg{tilingFromName(mcfg.tiling), mcfg.width, mcfg.height};
    tf_ = math::ScreenTransform{static_cast<double>(mcfg.blockSize), mcfg.panelWidth,
                                tg.worldHeight()};
    camera_.configure(tf_, rcfg.windowWidth, rcfg.windowHeight, tg.worldWidth(), tg.worldHeight());

    // 双色势力渲染（视觉工程改进 ⑫）：主副色与混合比例全部来自 config.json
    //（factions[i].color/secondary + render.tile / render.city.mix；F7 重烘焙肉眼评美）。

    mapRenderer_ = std::make_unique<render::MapRenderer>(
        ren_, camera_, uiConfig_.render.mountain, uiConfig_.render.river,
        uiConfig_.render.swamp, uiConfig_.render.sea);
    // P13 城市渲染：基建格贴图 + 等级图标 + 高缩放细线围区（在 MapRenderer 之后绘制）。
    cityRenderer_ = std::make_unique<render::CityRenderer>(ren_, camera_);
    armyRenderer_ = std::make_unique<render::ArmyRenderer>(ren_, sheet_, camera_,
                                                           rcfg.armyDrawSize);
    // 特效/玩家指示构造时传空主色表，随后 applyPaletteColors() 统一填充（爆炸圆/环/箭头）。
    effectRenderer_ =
        std::make_unique<render::CombatEffectRenderer>(ren_, sheet_, camera_, rcfg.armyDrawSize);
    projectileRenderer_ = std::make_unique<render::ProjectileRenderer>(
        ren_, sheet_, camera_, uiConfig_.projectile.drawSize);
    cityMarker_ = std::make_unique<render::CityMarkerRenderer>(
        ren_, camera_, std::vector<std::array<int, 3>>{});
    // 建筑系统 §7：建筑贴图（势力色 TintCache）+ ❌ 覆盖图；图层在城市之后、兵之前。
    buildingRenderer_ = std::make_unique<render::BuildingRenderer>(ren_, camera_);
    // 统一重烘焙：兵表（主副色对）+ 山/城/标记/特效 + 地块填色缓存。
    if (!applyPaletteColors()) {
        spdlog::critical("palette bake failed (sprite sheet load?)");
        return false;
    }

    if (!ui::initImGui(win_, ren_)) {
        spdlog::critical("ImGui init failed");
        return false;
    }
    imguiReady_ = true;

    setupPanels();  // P3：注册主面板 + 可移动面板，恢复 options.panels 布局
    return true;
}

// ---- 交互 QA 钩子（见 Application.h 声明；生产路径不调用）----

bool Application::initWindowForTest(Options options) {
    options_ = std::move(options);
    uiConfig_ = Config::loadFromFile(configPath_);
    return init();
}

bool Application::initGameForTest() {
    if (!ensureSimulation()) return false;
    initPlayerIntent();
    return true;
}

bool Application::debugMouseCaptured() const { return ImGui::GetIO().WantCaptureMouse; }

void Application::debugSelectBuilding(int buildingType) {
    if (buildingType < 0 || buildingType >= kBuildingTypeCount) return;
    PlayerIntent intent = sim_.playerIntent();
    intent.kind = SelectKind::building;
    intent.index = buildingType;
    sim_.setPlayerIntent(intent);
    cancelPendingPlacement();
}

void Application::debugSelectDemolish() {
    PlayerIntent intent = sim_.playerIntent();
    intent.kind = SelectKind::demolish;
    intent.index = -1;
    sim_.setPlayerIntent(intent);
    cancelPendingPlacement();
}

std::vector<int> Application::debugGhostCells() const {
    std::vector<int> cells, types, demolishMarkCells;
    std::vector<char> invalid;
    collectBuildingGhosts(cells, types, invalid, demolishMarkCells);
    return cells;
}

std::vector<render::BuildingRenderer::ArrowRequest> Application::debugArrows() const {
    std::vector<render::BuildingRenderer::ArrowRequest> arrows;
    collectBuildingArrows(arrows);
    return arrows;
}

std::vector<render::BuildingRenderer::Sprite> Application::debugArrowSprites() const {
    std::vector<render::BuildingRenderer::Sprite> out;
    if (!buildingRenderer_) return out;
    std::vector<int> ghostCells, ghostTypes, demolishMarkCells;
    std::vector<char> invalidFlags;
    collectBuildingGhosts(ghostCells, ghostTypes, invalidFlags, demolishMarkCells);
    std::vector<render::BuildingRenderer::ArrowRequest> arrows;
    collectBuildingArrows(arrows);
    // 与 renderFrame 的 draw(...) 完全同一组参数 → 得到的就是这一帧真正会画的箭头 sprite。
    const render::BuildingRenderer::Frame frame = buildingRenderer_->compute(
        sim_.map(), sim_.config(), ghostCells, ghostTypes, invalidFlags, arrows, playerFactionId(),
        demolishMarkCells);
    return frame.arrows;
}

std::vector<int> Application::debugDemolishMarkCells() const {
    std::vector<int> cells, types, demolishMarkCells;
    std::vector<char> invalid;
    collectBuildingGhosts(cells, types, invalid, demolishMarkCells);
    return demolishMarkCells;
}

void Application::debugQueueSyntheticClick(int x, int y) {
    // 事件的 button.x/y 用**逻辑坐标**：InputManager 的 onMouseButton/onMouseMotion
    // 都把事件坐标原样当逻辑坐标用（真实 SDL 事件已被 SDL_RenderSetLogicalSize 换算过），
    // 这里必须与之一致，否则 camera_.toWorldX(mouseX) 会落错格。
    SDL_Event down{};
    down.type = SDL_MOUSEBUTTONDOWN;
    down.button.button = SDL_BUTTON_LEFT;
    down.button.state = SDL_PRESSED;
    down.button.clicks = 1;
    down.button.x = x;
    down.button.y = y;
    down.button.windowID = SDL_GetWindowID(win_);
    SDL_Event up = down;
    up.type = SDL_MOUSEBUTTONUP;
    up.button.state = SDL_RELEASED;
    // 松开事件必须把"按住"状态清掉（真实事件由 InputManager 的 mouseDown_ 维护；
    // 合成事件跳过了 SDL_GetMouseState，故显式补一条"松开"，避免上次点击的 held 残留）。
    pendingSyntheticEvents_.push_back(down);
    pendingSyntheticEvents_.push_back(up);
}

// 合成一次左键按下 / 松开（与 debugQueueMouseMove 组合成"按下 → 拖拽 → 松手"的真实序列；
// 单独的 debugQueueSyntheticClick 是"同一帧内按下+松开"，无法表达拖拽）。
void Application::debugQueueMouseDown(int x, int y) {
    SDL_Event ev{};
    ev.type = SDL_MOUSEBUTTONDOWN;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_PRESSED;
    ev.button.clicks = 1;
    ev.button.x = x;
    ev.button.y = y;
    ev.button.windowID = SDL_GetWindowID(win_);
    pendingSyntheticEvents_.push_back(ev);
}

void Application::debugQueueMouseUp(int x, int y) {
    SDL_Event ev{};
    ev.type = SDL_MOUSEBUTTONUP;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.state = SDL_RELEASED;
    ev.button.clicks = 1;
    ev.button.x = x;
    ev.button.y = y;
    ev.button.windowID = SDL_GetWindowID(win_);
    pendingSyntheticEvents_.push_back(ev);
}

void Application::debugQueueMouseMove(int x, int y) {
    SDL_Event mv{};
    mv.type = SDL_MOUSEMOTION;
    mv.motion.x = x;
    mv.motion.y = y;
    mv.motion.windowID = SDL_GetWindowID(win_);
    pendingSyntheticEvents_.push_back(mv);
}

void Application::debugFrameForTest() {
    input_.beginFrame();
    // 合成事件先于真实事件队列消费（等价于"这一帧玩家点了这里"）。
    for (const SDL_Event& ev : pendingSyntheticEvents_) {
        ui::processImGuiEvent(ev);
        input_.handleEvent(ev);
    }
    pendingSyntheticEvents_.clear();
    processEvents();
    applyInputs();
    renderFrame();
}

void Application::debugSaveScreenshot(const std::string& path) { saveScreenshot(path); }

void Application::processEvents() {
    // ImGui 是否想捕获鼠标（焦点在 ImGui 窗口上）→ 抑制游戏拖拽/点选/滚轮。
    input_.setMouseCaptured(ImGui::GetIO().WantCaptureMouse);
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        ui::processImGuiEvent(ev);  // ImGui 输入透传
        input_.handleEvent(ev);     // 游戏输入翻译（空格/ESC退出确认/倍速/鼠标/缩放/F5/F12）
        if (ev.type == SDL_QUIT) {
            if (campaignMode_ && campaignRun_.started() && !campaignRun_.completed()) {
                exitConfirm_ = true;
                paused_ = true;
            } else {
                quit_ = true;
            }
        }
    }
}

void Application::applyInputs() {
    const app::InputActions& a = input_.actions();
    if (campaignMode_ && campaignRun_.completed() && !campaignRun_.resultDismissed()) {
        paused_ = true;
        return;
    }

    // ---- 相机（只改渲染视图，不碰模拟）----
    // 事件坐标已被 SDL 换算为逻辑坐标（窗口关联逻辑尺寸渲染器），pan 增量直接用。
    if (a.dragActive && (a.panDX != 0.0 || a.panDY != 0.0)) {
        camera_.pan(a.panDX, a.panDY);
    }
    if (a.wheelDelta != 0.0) {
        // 滚轮事件不携带位置：用 SDL_GetMouseState（窗口像素）+ 换算取当前光标逻辑位置作锚点。
        int wx = 0, wy = 0;
        SDL_GetMouseState(&wx, &wy);
        float mx = 0.0f, my = 0.0f;
        SDL_RenderWindowToLogical(ren_, wx, wy, &mx, &my);
        camera_.zoomAt(mx, my, std::pow(kZoomStep, a.wheelDelta));  // 锚定光标缩放
    }

    // ---- 速度 / 暂停（只改渲染节奏）----
    const bool playerActive = (playerFactionId() > 0);
    const bool researchPending = playerActive
        && sim_.faction(playerFactionId()).tech.researchPending;
    // ESC 优先取消"未完成的建筑放置"（已选格/定向态）——与通行的"ESC 取消当前操作"一致；
    // 没有待放置时才按原语义处理（暂停并打开退出确认）。这样玩家不必靠切换图标来撤销选格。
    const bool cancelPlacement = a.escape && !pendingPlaceCells_.empty();
    if (cancelPlacement) cancelPendingPlacement();
    switch (app::escapeAction(a.escape && !cancelPlacement, exitConfirm_)) {
        case app::EscapeAction::ResumeGame:
            // 确认面板打开时再次按 ESC = 取消退出并继续游戏。
            exitConfirm_ = false;
            paused_ = false;
            break;
        case app::EscapeAction::OpenConfirmation:
            exitConfirm_ = true;
            paused_ = true;
            break;
        case app::EscapeAction::None:
            break;
    }
    if (exitConfirm_) return;  // 确认期间屏蔽步进、选兵种和地图交互
    // 科研待选期间由弹窗强制暂停，空格不能解除暂停并推进一帧。
    if (!exitConfirm_ && app::shouldTogglePause(a.togglePause, researchPending)) paused_ = !paused_;
    if (!playerActive && a.speedSelect > 0) {
        // 玩家操控时 1-6 选兵种（数字键冲突）；非玩家 1-4 调速。
        speed_ = static_cast<double>(a.speedSelect);
    } else if (a.speedCycle != 0) {
        speed_ = cycleSpeed(speed_, a.speedCycle);  // +/- 恒可用
    }
    if (a.stepFrame) {
        // 步进：跑一个逻辑帧后进入暂停（再按再跑，测试用）。
        stepPending_ = true;
        paused_ = true;
    }

    // ---- 点选 / 截图 / 重载配置 ----
    if (a.click) pickSelection();
    if (a.screenshot) takeScreenshot();
    if (a.reloadConfig) reloadConfig();
    if (a.reloadPalette) reloadPalette();  // F7：双色调色板热重载（不重建模拟，⑫）

    // ---- 建筑系统 §6：放置/拆除交互（须在 pickSelection 之后、updatePlayerIntent 之前）----
    updateBuildingInteraction();

    // ---- 玩家意图（P2）：兵种键/城市点击/悬停城/校验（须在 pickSelection 之后）----
    updatePlayerIntent();
}

void Application::renderFrame() {
    SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);  // 背景黑（海 = 背景黑，见 §2.9）
    SDL_RenderClear(ren_);
    computeCounts();
    // 地形系统 §8.3：海洋波浪用模拟 tick（暂停冻结、倍速同步、读档/回放同图案）。
    mapRenderer_->draw(sim_.map(), tileColors_, tileGradeColors_,
                       static_cast<double>(sim_.tickCount()));
    // P13：城市渲染（基建格贴图 + 等级塔图标 + 高缩放细线围区）。画在陆军/子弹/特效之下，
    // 兵/子弹/特效压在城市上；渲染常数走 uiConfig_（视图层配置，F5 重载同步）。
    // P15：capitalStatus[c.id]（0 普通 / 1 正式首都 / 2 候补指定新都）→ 首都图标/更粗细线/虚化。
    if (cityRenderer_) {
        std::vector<int> capitalStatus(sim_.map().cities().size(), 0);
        for (const auto& f : sim_.factions()) {
            if (f.capitalState.capitalCityId >= 0
                && static_cast<size_t>(f.capitalState.capitalCityId) < capitalStatus.size())
                capitalStatus[static_cast<size_t>(f.capitalState.capitalCityId)] = 1;
            if (f.capitalState.designatedCityId >= 0
                && static_cast<size_t>(f.capitalState.designatedCityId) < capitalStatus.size()
                && capitalStatus[static_cast<size_t>(f.capitalState.designatedCityId)] != 1)
                capitalStatus[static_cast<size_t>(f.capitalState.designatedCityId)] = 2;
        }
        cityRenderer_->draw(sim_.map(), uiConfig_.render, capitalStatus);
    }
    // 建筑系统 §7：图层 = 城市层之后、兵层之前；幽灵与 ❌ 一并画（含本势力队列规划项）。
    if (buildingRenderer_) {
        std::vector<int> ghostCells, ghostTypes;
        std::vector<char> invalidFlags;
        std::vector<int> demolishMarkCells;
        collectBuildingGhosts(ghostCells, ghostTypes, invalidFlags, demolishMarkCells);
        // 方向箭头：只按"建筑详细信息"的时机渲染（长期思路 §12/§13/§16）——见 collectBuildingArrows。
        std::vector<render::BuildingRenderer::ArrowRequest> arrows;
        collectBuildingArrows(arrows);
        buildingRenderer_->draw(sim_.map(), sim_.config(), ghostCells, ghostTypes, invalidFlags,
                               arrows, playerFactionId(), demolishMarkCells);
    }
    armyRenderer_->draw(sim_);  // （2026-08 废除环绕：仅主位置单绘制）
    projectileRenderer_->draw(sim_);  // P9：子弹（兵上、特效下）
    effectRenderer_->draw(sim_);
    // 玩家产兵城/悬停指示圈（P2；画在特效之上、UI 之下）。
    // 2026-08-07：id → CityTarget{中心, w, h}，指示随城市基建地块尺寸缩放。
    if (cityMarker_) {
        const int playerFid = playerFactionId();
        const std::size_t nCity = sim_.map().cities().size();
        // 悬停/选中城 id 均为本帧 updatePlayerIntent 校验过的己方城市；防御性再查一次越界
        //（removeCity swap+pop 使 id 可能失效）。
        auto makeTarget = [&](int cid) -> std::optional<render::CityMarkerRenderer::CityTarget> {
            if (cid < 0 || static_cast<std::size_t>(cid) >= nCity) return std::nullopt;
            const auto& c = sim_.map().city(cid);
            return render::CityMarkerRenderer::CityTarget{c.centerX(), c.centerY(), c.w, c.h,
                                                          c.area};
        };
        const auto hoverTgt = (hoverCityId_ >= 0) ? makeTarget(hoverCityId_) : std::nullopt;
        const auto selTgt = (playerFid > 0 && selCityId_ >= 0) ? makeTarget(selCityId_)
                                                               : std::nullopt;
        std::vector<render::CityMarkerRenderer::SpawnDirection> spawnDirections;
        const auto addSpawnDirection = [&](int factionId, int cityId, double angle) {
            const auto target = makeTarget(cityId);
            if (target)
                spawnDirections.push_back(render::CityMarkerRenderer::SpawnDirection{*target, angle,
                                                                                       factionId});
        };
        // 玩家：选中产兵城始终显示；悬停另一座己方城市时同步显示该城的预览箭头。
        if (playerFid > 0 && playerFid < sim_.factionCount()) {
            const auto& player = sim_.faction(playerFid);
            if (player.spawnAngleSet) {
                if (selCityId_ >= 0) addSpawnDirection(playerFid, selCityId_, player.spawnAngle);
                if (hoverCityId_ >= 0 && hoverCityId_ != selCityId_)
                    addSpawnDirection(playerFid, hoverCityId_, player.spawnAngle);
            }
        }
        // AI：显示默认/回退 AI 的 least-recent 城市；玩家 AI 由上面的选中/悬停路径处理。
        for (int fid : sim_.selectedFactionIds()) {
            if (fid == playerFid) continue;
            const auto& faction = sim_.faction(fid);
            if (!faction.alive || faction.aiId == 1 || !faction.spawnAngleSet) continue;
            const int cityIndex = leastRecentCityIndex(sim_, fid);
            if (cityIndex >= 0 && cityIndex < faction.cityCount)
                addSpawnDirection(fid, faction.cityIds[static_cast<size_t>(cityIndex)],
                                 faction.spawnAngle);
        }
        cityMarker_->draw(sim_, playerFid,
                           hoverTgt ? &*hoverTgt : nullptr, selTgt ? &*selTgt : nullptr,
                           spawnDirections);
        if (campaignMode_ && campaignRun_.started() && !campaignRun_.completed()
            && campaignRun_.objective().type == CampaignObjectiveType::CaptureCity) {
            cityMarker_->drawCampaignObjectiveRings(
                sim_, campaignRun_.objective().cityAnchors,
                static_cast<double>(SDL_GetTicks64()) / 1000.0);
        }
    }
    ui::beginImGuiFrame();  // 坐标空间已由 imgui_impl_sdl2.cpp 补丁统一到逻辑尺寸
    drainEvents();  // P4：sim 事件 → 消息面板（每帧一次，渲染前）
    // UI 全局缩放（FontGlobalScale 缩放所有字体字形；面板宽度按 uiScale 调整，见各面板）。
    ImGui::GetIO().FontGlobalScale = uiScale_;
    // P8：玩家科研待选 → 强制暂停（科研弹窗内选择）。
    const int techPlayer = playerFactionId();
    if (techPlayer > 0 && sim_.faction(techPlayer).tech.researchPending) paused_ = true;
    ui::UiControls ctrl{speed_, paused_, uiScale_, capitalDesignationMode_};
    ctrl.pendingBuildCells = static_cast<int>(pendingPlaceCells_.size());
    ctrl.facingAim = aiming_;
    ui::UiRequests req;
    ui::CampaignObjectivePanelView campaignObjectiveView;
    const bool objectivePanelActive =
        campaignMode_ && campaignRun_.started()
        && (!campaignRun_.completed() || campaignRun_.resultDismissed());
    if (campaignObjectivePanel_ != nullptr) {
        campaignObjectivePanel_->state.available = objectivePanelActive;
    }
    if (objectivePanelActive) {
        campaignObjectiveView.objective = &campaignRun_.objective();
        campaignObjectiveView.progress = campaignObjectiveProgressText(sim_, campaignRun_);
        campaignObjectiveView.completed = campaignRun_.completed();
        campaignObjectiveView.settled =
            campaignRun_.completed() && campaignRun_.resultDismissed();
        campaignObjectiveView.settledTick = campaignRun_.outcome().tick;
        campaignObjectiveView.locateIndex = campaignObjectiveLocateIndex_;
    }
    ui::PanelCtx pctx;
    pctx.sim = &sim_;
    pctx.selection = &selection_;
    pctx.seed = seed_;
    pctx.mapSeed = effectiveMapSeed();  // P6：主面板同时显示地图种子与主种子
    pctx.counts = &counts_;
    pctx.controls = &ctrl;
    pctx.requests = &req;
    pctx.sheet = &sheet_;
    // 建筑图标来源（面板建筑行画玩家势力色贴图；回调避免让 ui/ 依赖 render/ 的具体类型）。
    pctx.buildingIcons.user = this;
    pctx.buildingIcons.texture = [](void* user, int type) -> unsigned long long {
        auto* app = static_cast<Application*>(user);
        if (app == nullptr || !app->buildingRenderer_) return 0ull;
        const int fid = app->playerFactionId();
        if (fid <= 0) return 0ull;
        SDL_Texture* tex = app->buildingRenderer_->iconTexture(type, fid);
        return tex == nullptr ? 0ull : static_cast<unsigned long long>(
                                        reinterpret_cast<std::uintptr_t>(tex));
    };
    pctx.buildingIcons.width = [](void* user, int type) {
        auto* app = static_cast<Application*>(user);
        return app != nullptr && app->buildingRenderer_ ? app->buildingRenderer_->iconWidth(type) : 0;
    };
    pctx.buildingIcons.height = [](void* user, int type) {
        auto* app = static_cast<Application*>(user);
        return app != nullptr && app->buildingRenderer_ ? app->buildingRenderer_->iconHeight(type) : 0;
    };
    pctx.buildingIcons.demolishTexture = [](void* user) -> unsigned long long {
        auto* app = static_cast<Application*>(user);
        if (app == nullptr || !app->buildingRenderer_) return 0ull;
        SDL_Texture* tex = app->buildingRenderer_->demolishIconTexture();
        return tex == nullptr ? 0ull : static_cast<unsigned long long>(
                                        reinterpret_cast<std::uintptr_t>(tex));
    };
    pctx.buildingIcons.demolishWidth = [](void* user) {
        auto* app = static_cast<Application*>(user);
        return app != nullptr && app->buildingRenderer_ ? app->buildingRenderer_->demolishIconWidth() : 0;
    };
    pctx.buildingIcons.demolishHeight = [](void* user) {
        auto* app = static_cast<Application*>(user);
        return app != nullptr && app->buildingRenderer_ ? app->buildingRenderer_->demolishIconHeight() : 0;
    };
    pctx.manager = &panels_;
    pctx.campaignObjective =
        objectivePanelActive ? &campaignObjectiveView : nullptr;
    panels_.draw(pctx);  // P3：主面板（固定左侧）+ 各可见可移动面板
    if (campaignMode_ && campaignRun_.completed() && !campaignRun_.resultDismissed()) {
        drawCampaignResultModal();
    } else {
        drawTechResearchModal(req);  // P8：玩家科研三选一（resarchPending 时绘制）
    }
    drawExitConfirmModal(ctrl);
    if (techPlayer > 0 && sim_.faction(techPlayer).tech.researchPending) ctrl.paused = true;
    ui::renderImGui(ren_);
    SDL_RenderPresent(ren_);

    // 面板控制回写（只改渲染节奏/UI）；请求在 Present 后处理（避免中途重建 sim_）。
    speed_ = ctrl.speed;
    paused_ = ctrl.paused;
    uiScale_ = ctrl.uiScale;
    if (req.stepFrame) {
        stepPending_ = true;  // 面板步进按钮（F6 等价）；下一循环迭代推进一帧
        paused_ = true;
    }
    if (req.reloadConfig) reloadConfig();
    if (req.endgameSummary) endgameSummary();
    if (req.locateCampaignObjective) locateNextCampaignObjective();
    if (req.toggleCapitalDesignation) capitalDesignationMode_ = !capitalDesignationMode_;  // P15
    if (req.techChosen) {  // P8：玩家科研选择 → 结算（-1=跳过）+ 恢复暂停
        if (sim_.choosePlayerTech(req.techIndex)) paused_ = false;
    }
    if (campaignContinueRequested_) {
        campaignContinueRequested_ = false;
        const int player = playerFactionId();
        const bool researchPending =
            player > 0 && sim_.faction(player).tech.researchPending;
        campaignRun_.dismissResult();
        paused_ = researchPending;
    }
    if (campaignRetryRequested_) {
        campaignRetryRequested_ = false;
        const std::string levelId = campaignLevelId_;
        paused_ = true;
        std::string error;
        if (startCampaignAttempt(levelId, &error)) {
            campaignVictoryPersisted_ = false;
            campaignPersistError_.clear();
        } else {
            campaignScreen_.startErrors[levelId] = error;
            campaignRun_ = CampaignRun{};
            returnToCampaignSelect_ = true;
        }
    }
    if (campaignReturnRequested_) {
        campaignReturnRequested_ = false;
        returnToCampaignSelect_ = true;
    }
    // 建筑系统 §6.1：选择类别互斥 —— 兵种 / 建筑 / 拆除，同一时刻最多选其中一种。
    // 同一帧内的优先级：建筑/拆除 > 兵种/不选（面板一次只会设一项，顺序仅为确定性）。
    if (req.selectDemolish) {
        PlayerIntent intent = sim_.playerIntent();
        // 再点一次拆除 → 退出拆除模式（回到不选）。
        const bool wasDemolish = (intent.kind == SelectKind::demolish);
        intent.kind = wasDemolish ? SelectKind::none : SelectKind::demolish;
        intent.index = -1;
        sim_.setPlayerIntent(intent);
        cancelPendingPlacement();
    } else if (req.selectBuildingType >= 0 && req.selectBuildingType < kBuildingTypeCount) {
        PlayerIntent intent = sim_.playerIntent();
        if (intent.kind == SelectKind::building && intent.index == req.selectBuildingType) {
            intent.kind = SelectKind::none;  // 再点一次同一建筑 → 取消选择
            intent.index = -1;
        } else {
            intent.kind = SelectKind::building;
            intent.index = req.selectBuildingType;
        }
        sim_.setPlayerIntent(intent);
        cancelPendingPlacement();
    } else if (req.selectNone) {
        // 图标栏最左空框 → 不选（P2 修正）。
        PlayerIntent intent = sim_.playerIntent();
        intent.kind = SelectKind::none;
        intent.index = -1;
        sim_.setPlayerIntent(intent);
        cancelPendingPlacement();
    } else if (req.selectUnitType >= 0 && req.selectUnitType < kArmyTypeCount) {
        // 兵种图标栏点击 → 写入玩家意图（P2）。
        PlayerIntent intent = sim_.playerIntent();
        intent.kind = SelectKind::unit;
        intent.index = req.selectUnitType;
        sim_.setPlayerIntent(intent);
        cancelPendingPlacement();
    }
}

void Application::computeCounts() {
    counts_.armyPerFaction.fill(0);
    counts_.armyTotal = 0;
    const auto& reg = sim_.registry();
    for (auto e : reg.view<comp::UnitType, comp::FactionId>()) {
        if (reg.all_of<comp::Dead>(e)) continue;
        const int fid = reg.get<comp::FactionId>(e).value;
        if (fid >= 0 && fid < sim_.factionCount()) {
            ++counts_.armyPerFaction[static_cast<size_t>(fid)];
        }
        ++counts_.armyTotal;
    }
    counts_.effectCount = 0;
    for (auto e : reg.view<comp::CombatEffectTypeId>()) {
        if (!reg.all_of<comp::Dead>(e)) ++counts_.effectCount;
    }
}

void Application::pickSelection() {
    const app::InputActions& a = input_.actions();
    // 事件坐标已由 SDL 换算为逻辑坐标（窗口关联逻辑尺寸渲染器），直接使用。
    const double clickX = a.mouseX;
    const double clickY = a.mouseY;

    // 1) 兵：屏幕空间点选，与渲染视觉对齐。
    //    - 锚点 = 兵 sprite 的【绘制中心】= (toScreenXi(x), toScreenYi(y))。
    //      （渲染曾加精灵边长一半的 y 偏移，后取消；点选与渲染必须一致，故也取消。）
    //    - 半径 = 该兵种 visualRadius * zoom（config.units 表，由 army.png 子图量得；
    //      不同兵种视觉大小不同，统一半格阈值会点到邻近普通兵的空白区）。
    //    - 判定取 ratio = 距离/半径 最小者（相对其视觉最居中），且 < 1 才算命中。
    //（2026-08 废除环绕：仅主位置点选，不再对贴界副本取最小距离。）
    const double z = camera_.zoom();
    const auto& ucfg = sim_.config().units;
    entt::entity best = entt::null;
    double bestRatio = 1.0;  // ratio<1 才命中
    const auto& reg = sim_.registry();
    for (auto e : reg.view<comp::Position, comp::FactionId, comp::UnitType>()) {
        if (reg.all_of<comp::Dead>(e)) continue;
        // 子弹（comp::Projectile）不参与兵点选（与渲染排除/计数一致；近战不打子弹）。
        if (reg.all_of<comp::Projectile>(e)) continue;
        const auto& p = reg.get<comp::Position>(e);
        const int t = static_cast<int>(reg.get<comp::UnitType>(e).type);
        const double r = ucfg[static_cast<size_t>(t)].visualRadius * z;
        if (r <= 0.0) continue;
        const int sx = camera_.toScreenXi(p.x);
        const int sy = camera_.toScreenYi(p.y);
        const double ratio = std::hypot(clickX - sx, clickY - sy) / r;
        if (ratio < bestRatio) {
            bestRatio = ratio;
            best = e;
        }
    }
    if (best != entt::null) {
        selection_.kind = app::Selection::Kind::Army;
        selection_.army = best;
        return;
    }

    // 2) 城市/陆地格（点选到海或界外 → 清空）。
    const double wx = camera_.toWorldX(clickX);
    const double wy = camera_.toWorldY(clickY);
    // P12：密铺取格（方 = floor；六/三 = worldToCell）。
    const int cellIdx = sim_.map().geom().worldToCell(wx, wy);
    if (cellIdx >= 0) {
        const MapCell& cell = sim_.map().atIndex(cellIdx);
        if (isLandCell(cell)) {
            // 格坐标（列, 行）供显示（全密铺统一；方 B=1 时与 index/cols 等价）。
            int rr = 0, cc = 0, bb = 0;
            sim_.map().geom().indexToRowCol(cellIdx, rr, cc, bb);
            const int gx = cc;
            const int gy = rr;
            selection_.kind = app::Selection::Kind::Cell;
            selection_.cellIndex = cellIdx;
            selection_.cellX = gx;
            selection_.cellY = gy;
            return;
        }
    }
    selection_.kind = app::Selection::Kind::None;
}

// ---- 建筑系统 §6：玩家放置/拆除交互 ----

int Application::hoveredBuildCell() const {
    // ImGui 捕获鼠标（面板/弹窗上）→ 不算指向地图格（规格 §6.4）。
    if (ImGui::GetIO().WantCaptureMouse) return -1;
    const app::InputActions& a = input_.actions();
    const double wx = camera_.toWorldX(a.mouseX);
    const double wy = camera_.toWorldY(a.mouseY);
    const int cell = sim_.map().geom().worldToCell(wx, wy);
    if (cell < 0 || cell >= sim_.map().cellCount()) return -1;
    return cell;
}

bool Application::buildingNeedsFacing(int type) const {
    if (type < 0 || type >= kBuildingTypeCount) return false;
    return sim_.config().buildingDef(static_cast<BuildingType>(type)).needsFacing;
}

void Application::cancelPendingPlacement() {
    pendingPlaceCells_.clear();
    aiming_ = false;
    aimFlyStartMs_ = 0;  // 连同"飞离"起点一起复位：下次进入定向态必须重新计时
}

void Application::updateBuildingInteraction() {
    const int playerFid = playerFactionId();
    if (playerFid <= 0) return;
    // 本次手势是否已经采纳过格（决定"松手那一帧"要不要用松手位置补一格，见下面的手势累积）。
    bool gestureAddedCells = false;
    const PlayerIntent& intent = sim_.playerIntent();
    if (intent.kind != SelectKind::building && intent.kind != SelectKind::demolish) {
        // 退出建筑模式 → 清掉未完成的放置状态。
        cancelPendingPlacement();
        return;
    }
    // 左键用 **SDL 事件序列**（InputActions.leftDown/leftHeld/leftUp/click），不用 ImGui 的
    // IsMouseDown/IsMouseClicked：applyInputs 跑在 ImGui::NewFrame 之前，读到的是**上一帧**的
    // ImGui 输入状态 —— 按它判点击会漏事件（实测：建筑完全放不下去）。InputManager 已把落在
    // 面板上的按下/松开过滤掉（mouseCaptured_），leftHeld 是跨帧的准确状态。
    const app::InputActions& a = input_.actions();
    const double mouseWX = camera_.toWorldX(a.mouseX);
    const double mouseWY = camera_.toWorldY(a.mouseY);
    const bool needsFacing = (intent.kind == SelectKind::building)
                             && buildingNeedsFacing(intent.index);
    const bool pressed = a.leftDown || a.leftHeld;
    const bool released = a.leftUp || a.click;
    // 选格手势（按下→拖拽→松手）期间累积"鼠标扫过的格"，顺序 = 鼠标落点顺序（长期思路 §9）。
    // 起点 = 按下那一帧的所在格；之后每帧把"上一帧位置 → 这一帧位置"之间的格补上。
    // **松手那一帧的取格**：只有当本次手势在"按下/拖拽"阶段**一个格都没采纳**时（单击：按下与松开
    // 落在同一帧，例如合成点击）才用松手位置补一格；否则会把已采纳过的那一格再 append 一遍
    //（去重后集合不变，但"这段手势采纳了几个格"就没法当不变量断言了）。两种情形都只采纳一次。
    // **定向态绝不累积**：规格 §6.3/长期思路 §16 规定第二阶段只定方向，不再改待放置列表
    //（曾经的 bug：累积跑在两段式判断之外，"定方向"的落点格也被排进了队列 → 两次点击发两个请求）。
    const bool releasedNow = a.click || a.leftUp;
    const bool addOnPress = pressed && !releasedNow;
    const bool addOnRelease = releasedNow && !gestureAddedCells;
    if ((addOnPress || addOnRelease) && !(needsFacing && aiming_)) {
        const double fromX = a.leftDown ? mouseWX : lastMouseWorldX_;
        const double fromY = a.leftDown ? mouseWY : lastMouseWorldY_;
        const std::size_t before = pendingPlaceCells_.size();
        appendMousePath(pendingPlaceCells_, fromX, fromY, mouseWX, mouseWY);
        gestureAddedCells = gestureAddedCells || pendingPlaceCells_.size() > before;
    }
    lastMouseWorldX_ = mouseWX;
    lastMouseWorldY_ = mouseWY;

    // ---- 需方向的建筑（炮塔/转向塔）：规格 §6.3 + 长期思路 §16 ----
    // ① 点选/拖选地图格（松手 → 进入定向态）→ ② 箭头实时指向鼠标，松手定方向并入队。
    if (needsFacing) {
        if (!aiming_) {
            if (released) {
                // 阶段①结束（用户规则）：不合法的待放置格在**松手这一刻立即丢掉**（松手前一直保持
                // 半透明 + 白 ❌ 的现状）；若一个都不合法 → 不进入阶段②。
                const BuildingType type = static_cast<BuildingType>(intent.index);
                std::erase_if(pendingPlaceCells_, [&](int cell) {
                    return !BuildingRules::canEnqueue(sim_, playerFid, type, cell);
                });
                // 还有合法格 → 进②定向态，并**在这里就启动"飞离"**：进入定向态本身也该看到箭头
                // 从建筑中心滑出去（否则箭头只在"按下→松开"之间那 100ms 里动，玩家根本看不见）。
                // 只在**动画未武装**时取起点（`aimFlyStartMs_ == 0`）：已经飞过一次又回到阶段①
                // 重选格的情况下，不该把已飞出去的箭头再拽回中心重来。
                if (!pendingPlaceCells_.empty()) {
                    aiming_ = true;
                    if (aimFlyStartMs_ == 0) aimFlyStartMs_ = SDL_GetTicks64();
                }
            }
            return;
        }
        // 定向态：**不再重复播放"飞离"**（用户 2026-10-07 定夺：进入定向态已经飞过一次，按下鼠标
        // 只是拖出方向；此前按下会重取起点 → 箭头先缩回中心再飞出来，看着像闪一下）。
        // 定向态：松手点离**锚点格**（第一个已选格）中心足够远才算"指定了方向"；否则保持定向态
        //（"在原地再点一下"不该以一个近乎随机的朝向入队）。判定用世界单位，与缩放/密铺无关。
        if (!released) return;
        // 阶段②的这次松手到此为止（无论定下方向、还是"太近→继续定向"），本轮"飞离"动画都结束：
        // 清掉起点 → offset 不再随时间推进；下次（重新）进入定向态时重新计时。
        aimFlyStartMs_ = 0;
        double ax = 0.0, ay = 0.0;
        sim_.map().cellCenter(pendingPlaceCells_[0], ax, ay);
        const double anchorDX = mouseWX - ax, anchorDY = mouseWY - ay;
        if (std::hypot(anchorDX, anchorDY) < kFacingConfirmMinCells) return;  // 太近：继续定向
        const double anchorFacing = std::atan2(anchorDY, anchorDX);
        for (int cell : pendingPlaceCells_) {
            double wx = 0.0, wy = 0.0;
            sim_.map().cellCenter(cell, wx, wy);
            const double vx = mouseWX - wx, vy = mouseWY - wy;
            // 单格退化（鼠标正压在某个已选格上）→ 用锚点方向，避免 atan2(0,0) 的随机朝向。
            const double facing = std::hypot(vx, vy) >= kFacingConfirmMinCells
                                      ? std::atan2(vy, vx)
                                      : anchorFacing;
            sim_.enqueueBuildOrder(
                playerFid, BuildOrder{static_cast<BuildingType>(intent.index), cell, facing});
        }
        cancelPendingPlacement();
        return;
    }

    // ---- 不需方向的建筑 / 拆除：**同一套交互**（长期思路 §18"拆除只是玩家交互类似于建筑"）----
    // 点击 = 一格；按住拖拽 = 鼠标扫过的每一格（顺序 = 鼠标落点顺序），松手时统一应用。
    //   建筑：逐格入队；拆除：逐格"队列中有建造项 → 删除该项（优先级高于建筑）；有己方建筑 →
    //   立即拆除；两者皆无 → 无动作"，均不返还经济（规格 §6.6）。
    if (intent.kind == SelectKind::building || intent.kind == SelectKind::demolish) {
        if (released) {
            for (int cell : pendingPlaceCells_) {
                if (intent.kind == SelectKind::demolish) {
                    if (!sim_.demolishQueuedOrder(playerFid, cell)) sim_.demolishBuilding(playerFid, cell);
                } else {
                    sim_.enqueueBuildOrder(
                        playerFid,
                        BuildOrder{static_cast<BuildingType>(intent.index), cell, 0.0});
                }
            }
        }
        if (!pressed && !released) pendingPlaceCells_.clear();  // 空闲帧清理
        return;
    }
}

// 把鼠标这次移动"从 (fromX,fromY) 到 (toX,toY) 扫过"的格按顺序追加进 out（去重）。
// 就是**对这条线段上的采样点逐个调 `geom().worldToCell`**（与悬停/点选用的是同一个取格入口）：
//   - 采样点 = 上一帧鼠标位置 → 这一帧鼠标位置，按 ≤ 1/4 格（`kPathSampleStepCells`）等分；
//     一帧内鼠标可能跨好几格（快速拖动/掉帧时更明显），只取当前点会漏掉中间扫过的格。
//     步长 1/4 格远小于任何密铺的格尺寸 → 不会漏格。
//   - 不做"按格下标线性扫描"：那在六/三角上根本不是一条路径，方形对角线也会带上鼠标没碰过的格。
// 起点格由调用方用 `leftDown` 那一帧的坐标播进来（from == to → 只追加当前格）。
void Application::appendMousePath(std::vector<int>& out, double fromX, double fromY, double toX,
                                 double toY) {
    const auto& geom = sim_.map().geom();
    const int cellCount = sim_.map().cellCount();
    const double dx = toX - fromX, dy = toY - fromY;
    const double dist = std::hypot(dx, dy);
    const int steps = std::max(1, static_cast<int>(std::ceil(dist / kPathSampleStepCells)));
    for (int i = 1; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const int cell = geom.worldToCell(fromX + dx * t, fromY + dy * t);  // 唯一的取格口径
        if (cell < 0 || cell >= cellCount) continue;
        if (std::find(out.begin(), out.end(), cell) != out.end()) continue;  // 同一格只排一次
        if (static_cast<int>(out.size()) >= kMaxPendingCells) return;  // 防御：单次手势的格数上限
        out.push_back(cell);
    }
}

// 收集幽灵 + 标记（规格 §6.4/§6.6）：
//   1) **队列规划项**（本势力 buildQueue 中未建成的 Build 项）：**始终**半透明渲染
//      （长期思路："队列中未解决的建筑建造请求，将建筑半透明渲染"）——与当前选中什么无关，
//      否则玩家在拆除/选兵种时看不到自己排了什么（用户反馈"拆除看不出在做什么"）。
//      这些项按**结算口径**（canPlace，不含队列成员资格）判 ❌：❌ 表示"轮到它时会被丢弃"。
//   2) 预放置幽灵：仅选中建筑时。鼠标所指格（或需方向建筑的已选格），按**入队口径**
//      （canEnqueue，含队列成员资格）判 ❌：❌ 表示"这一击不会入队"。
//   3) 拆除标记：拆除模式下鼠标所指且该格有可拆除对象（队列项或己方建筑）→ ❌
//      （与"不可建造"同一张白色 ❌，用户定夺"换成预放置不可放时渲染的白色 ×"）。
void Application::collectBuildingGhosts(std::vector<int>& cells, std::vector<int>& types,
                                       std::vector<char>& invalid,
                                       std::vector<int>& demolishMarkCells) const {
    cells.clear();
    types.clear();
    invalid.clear();
    demolishMarkCells.clear();
    const int playerFid = playerFactionId();
    if (playerFid <= 0) return;
    const PlayerIntent& intent = sim_.playerIntent();
    // 队列规划项：始终渲染（队列里只有"建"一种事项）。
    for (const BuildOrder& order : sim_.faction(playerFid).buildQueue) {
        if (order.cellIndex < 0) continue;
        cells.push_back(order.cellIndex);
        types.push_back(static_cast<int>(order.type));
        invalid.push_back(BuildingRules::canPlace(sim_, playerFid, order.type, order.cellIndex)
                                  ? 0
                                  : 1);
    }
    if (intent.kind == SelectKind::demolish) {
        // 拆除标记：待拆除的格 = 拖拽手势扫过的格（pendingPlaceCells_）+ 悬停格；只标"真的有
        // 可拆除对象"的格（队列项优先，与点击语义一致：先删排队项，再考虑已建成建筑）。
        const auto demolishable = [&](int cell) {
            return BuildingRules::cellQueued(sim_.faction(playerFid), cell)
                   || BuildingRules::canDemolish(sim_, playerFid, cell);
        };
        for (int cell : pendingPlaceCells_) {
            if (cell >= 0 && demolishable(cell)) demolishMarkCells.push_back(cell);
        }
        const int hover = hoveredBuildCell();
        if (hover >= 0 && demolishable(hover)
            && std::find(demolishMarkCells.begin(), demolishMarkCells.end(), hover)
                   == demolishMarkCells.end()) {
            demolishMarkCells.push_back(hover);
        }
        return;
    }
    if (intent.kind != SelectKind::building) return;
    const BuildingType type = static_cast<BuildingType>(intent.index);
    if (intent.index < 0 || intent.index >= kBuildingTypeCount) return;
    const auto pushHover = [&](int cell) {
        cells.push_back(cell);
        types.push_back(intent.index);
        invalid.push_back(BuildingRules::canEnqueue(sim_, playerFid, type, cell) ? 0 : 1);
    };
    // **有待放置格时不再画鼠标悬停预览**：否则"鼠标底下那格"看起来也像已选中（用户实测的
    // 混淆来源之一）。待放置格 = 拖拽选格中扫过的格 / 需方向建筑定向态的已选格。
    if (!pendingPlaceCells_.empty()) {
        for (int cell : pendingPlaceCells_) pushHover(cell);
        return;
    }
    const int hover = hoveredBuildCell();
    if (hover >= 0) pushHover(hover);
}

// 收集方向箭头（规格 §7 + 长期思路 §12/§13/§16）。箭头是"建筑详细信息"的一部分，只在
// 它的渲染时机画，**不是**每座已建成建筑常显：
//   ① 点选建筑时：被点选的格上有需方向建筑 → 画它的真实朝向（任何势力都画，规格 §6.5）；
//      **规划中**（已在队列、尚未落地）的建造项同样画它的朝向（用户要求：点选规划地块也要有详细渲染）。
//      **位置与②一致**：同样停在 `arrowRadius` 上（用户 2026-10-07："两处渲染效果应同步"）。
//   ② 玩家预放置时：需方向建筑选中期间，**只有"已选格里的合法格"**（阶段①点选/拖选出来、
//      已进入 `pendingPlaceCells_` 且 `canEnqueue` 放行的格）才画箭头——每格一个，方向 = 该格中心
//      → 当前鼠标位置（实时更新；多格时为"指向同一点的不同方向箭头"）。**鼠标只是悬停在某格上
//      （还没点选）不画箭头**（用户 2026-10-07 定夺："鼠标悬停时不应渲染箭头"）；**阶段①选中的
//      非法格也不画箭头**（它们保持白 ❌ 现状，等阶段①松手时被剔除，用户反馈三）。
//      阶段① offset = 0（贴格中心）；**进入定向态时一次性飞离**，沿自身方向在 0.3s 内匀减速滑到
//      buildingDef.arrowRadius 并**停在那里**（定向态里再按鼠标不会重新播放）。
void Application::collectBuildingArrows(
    std::vector<render::BuildingRenderer::ArrowRequest>& arrows) const {
    const Map& map = sim_.map();
    const Config& cfg = sim_.config();
    // ① 点选建筑（含"规划中"的队列项）。
    //    **两处渲染效果必须同步**（用户 2026-10-07）：点选时画出的方向箭头和预放置时一样，
    //    也要停在 `arrowRadius` 上（不是贴在格中心），否则同一个"建筑详细信息箭头"在两种时机
    //    位置不一致（点选时看着"没飞"）。
    if (selection_.kind == app::Selection::Kind::Cell && selection_.cellIndex >= 0
        && selection_.cellIndex < map.cellCount()) {
        const MapCell& cell = map.atIndex(selection_.cellIndex);
        if (cell.buildingId >= 0) {
            const Building& b = map.building(cell.buildingId);
            if (cfg.buildingDef(b.type).needsFacing)
                arrows.push_back(
                    {b.cellIndex, b.facingRad, b.ownerId, cfg.buildingDef(b.type).arrowRadius});
        } else {
            // 该格在某个势力的建造队列里（同格重复入队会被拒 → 最多一个）→ 用队列项的朝向。
            for (int id = 0; id < sim_.factionCount() && arrows.empty(); ++id) {
                for (const BuildOrder& order : sim_.faction(id).buildQueue) {
                    if (order.cellIndex != selection_.cellIndex) continue;
                    if (!cfg.buildingDef(order.type).needsFacing) break;
                    arrows.push_back({order.cellIndex, order.facingRad, id,
                                      cfg.buildingDef(order.type).arrowRadius});
                    break;
                }
            }
        }
    }
    // ② 需方向建筑的预放置：**已选格里的合法格** + 定向态的"飞离"动画。
    //    **悬停格不画箭头**（用户 2026-10-07："鼠标悬停时不应渲染箭头"）：没有已选格就直接返回，
    //    悬停时只保留 §6.4 的半透明幽灵（+ 不可建造的白 ❌）。
    const int playerFid = playerFactionId();
    if (playerFid <= 0) return;
    const PlayerIntent& intent = sim_.playerIntent();
    if (intent.kind != SelectKind::building || !buildingNeedsFacing(intent.index)) return;
    if (pendingPlaceCells_.empty()) return;
    const BuildingType arrowType = static_cast<BuildingType>(intent.index);
    // 定向态按下鼠标后，箭头沿自身方向在 0.3s 内匀减速滑到 arrowRadius：s(u) = R(2u − u²)
    //（初速 2R/T、末速 0）。阶段①（还没进入定向态）恒为 0 = 停在建筑中心。
    //
    // 这是**纯渲染动画**：只用真实时钟、不推进模拟、不消耗 sim RNG。因此它**在暂停时照常推进**
    //（用户 2026-10-07 明确要求："它不消耗 RNG，请允许其在暂停时也有动画"）。`run()` 的每轮循环
    // 都调 applyInputs + renderFrame（暂停只跳过 sim_.tick），这里每帧按 SDL_GetTicks64 重算 offset，
    // 所以暂停不会冻结动画。**不要把 elapsed 改成跟 tick/暂停绑定**（那样暂停时动画会卡住）。
    double offset = 0.0;
    if (aiming_ && aimFlyStartMs_ != 0) {
        const double radius = cfg.buildingDef(arrowType).arrowRadius;
        const double elapsedSec = static_cast<double>(SDL_GetTicks64() - aimFlyStartMs_) / 1000.0;
        const double u = std::clamp(elapsedSec / kArrowFlySeconds, 0.0, 1.0);
        offset = radius * (2.0 * u - u * u);
    }
    const app::InputActions& a = input_.actions();
    const double mouseWX = camera_.toWorldX(a.mouseX);
    const double mouseWY = camera_.toWorldY(a.mouseY);
    for (int cell : pendingPlaceCells_) {
        // 阶段①选中的非法格**不画箭头**（保持"半透明 + 白 ❌"的现状，等松手剔除；用户反馈三）。
        // 定向态里剩下的本就都是阶段①松手时校验过的合法格；领土变化时按同一口径重新判定。
        if (!BuildingRules::canEnqueue(sim_, playerFid, arrowType, cell)) continue;
        double wx = 0.0, wy = 0.0;
        map.cellCenter(cell, wx, wy);
        arrows.push_back({cell, std::atan2(mouseWY - wy, mouseWX - wx), playerFid, offset});
    }
}

int Application::playerFactionId() const {
    // 以运行时 Faction.aiId 为准（读档后也正确；options 不随快照）。
    for (int id : sim_.selectedFactionIds()) {
        if (sim_.faction(id).aiId == 1) return id;
    }
    return 0;
}

void Application::initPlayerIntent() {
    const int playerFid = playerFactionId();
    if (playerFid <= 0) return;  // 非玩家模式不初始化
    PlayerIntent intent;
    intent.active = true;
    intent.factionId = playerFid;
    intent.kind = SelectKind::unit;
    intent.index = static_cast<int>(ArmyType::normal);  // 默认普通兵
    selCityId_ = -1;
    // P13：cityIds[j] → 注册表城市；意图坐标 = 城市【几何中心】（2026-08-07 用户要求选取落在
    // 产兵城中央——产兵在中心，选取也以中心比对）。
    const auto& cityIds = sim_.faction(playerFid).cityIds;
    if (!cityIds.empty()) {
        // 初始产兵城 = 初始城市（首都，conquer 最先插入）。
        const auto& city = sim_.map().city(static_cast<size_t>(cityIds[0]));
        selCityId_ = cityIds[0];
        intent.cityX = city.centerX();
        intent.cityY = city.centerY();
    }
    sim_.setPlayerIntent(intent);
    // 有玩家 → 进入游戏即暂停（P2 修正）。例外：截图 QA 钩子要求跑到目标 tick，
    // 暂停会让它永远停在 tick 0 → 截图钩子存在时不自动暂停（仅影响该调试路径）。
    paused_ = screenshotPath_.empty();
    spdlog::info("player faction {}: initial intent normal @ center ({:.1f},{:.1f}) — paused",
                 playerFid, intent.cityX, intent.cityY);
}

void Application::updatePlayerIntent() {
    const int playerFid = playerFactionId();
    if (playerFid <= 0) {
        hoverCityId_ = selCityId_ = -1;
        return;
    }
    const app::InputActions& a = input_.actions();
    PlayerIntent intent = sim_.playerIntent();
    intent.active = true;
    intent.factionId = playerFid;

    // 兵种键（数字键 1-8）与不选键（`，2026-08-03）：只替换"选兵种"这一个字段（规格 §6.1）。
    if (a.selectNone) {
        intent.kind = SelectKind::none;
        intent.index = -1;
        cancelPendingPlacement();
    } else if (a.selectUnitType >= 0 && a.selectUnitType < kArmyTypeCount) {
        intent.kind = SelectKind::unit;
        intent.index = a.selectUnitType;
        cancelPendingPlacement();
    }
    // 校验（含"不选"）。
    if (intent.kind == SelectKind::unit && (intent.index < 0 || intent.index >= kArmyTypeCount)) {
        intent.kind = SelectKind::none;
        intent.index = -1;
    }
    if (intent.kind == SelectKind::building
        && (intent.index < 0 || intent.index >= kBuildingTypeCount)) {
        intent.kind = SelectKind::none;
        intent.index = -1;
    }
    // 校验产兵城：已易主/消失 → 清空（removeCity 会 swap+pop，下标可能失效）。
    // P13：意图坐标 = 城市几何中心；比对 cityIds[j] → 注册表城市 centerX/centerY（中心匹配）。
    if (intent.cityX >= 0.0) {
        bool owned = false;
        for (int cid : sim_.faction(playerFid).cityIds) {
            const auto& city = sim_.map().city(static_cast<size_t>(cid));
            if (std::fabs(city.centerX() - intent.cityX) < 1e-6 &&
                std::fabs(city.centerY() - intent.cityY) < 1e-6) {
                owned = true;
                selCityId_ = cid;
                break;
            }
        }
        if (!owned) {
            intent.cityX = intent.cityY = -1.0;
            selCityId_ = -1;
        }
    } else if (selCityId_ >= 0) {
        selCityId_ = -1;
    }

    // 城市命中（屏幕空间判定，参考 pickSelection 的兵点选）：鼠标到己方城市中心的
    // 屏幕距离 ≤ 阈值 → 命中最近者。阈值随缩放（= hoverCityRadius 格 × cellPx），
    // 下限 20px 防缩小时过小。悬停圈与点击共用同一判定（所见即所选）。
    const double cellPx = camera_.cellPx();
    const double selR = std::max(20.0, sim_.config().render.player.hoverCityRadius * cellPx);
    int hitCityId = -1;
    double hitDist = std::numeric_limits<double>::max();
    // P13：多格城市以城市中心（baseX+w/2, baseY+h/2）为命中/指示锚点（2026-08-07 起意图坐标
    // 即中心，故命中判定与产兵坐标天然一致）。
    for (int cid : sim_.faction(playerFid).cityIds) {
        const auto& city = sim_.map().city(static_cast<size_t>(cid));
        // 2026-08 收敛：连续变换（toScreenX/Y 双精度）算距离——城市中心可能是 .5 等
        // 非整数坐标，int 版会抹掉小数（旧混用；阈值 20px 量级下差别极小，但语义应统一）。
        const double d = std::hypot(a.mouseX - camera_.toScreenX(city.centerX()),
                                    a.mouseY - camera_.toScreenY(city.centerY()));
        if (d <= selR && d < hitDist) {
            hitDist = d;
            hitCityId = cid;
        }
    }
    hoverCityId_ = hitCityId;

    // 城市点击：P15"指定首都"模式（且玩家无正式首都）→ 指定候补新都（立即迁都态下 CapitalSystem
    // 下一 tick 迁都）；否则选为产兵城（意图存中心坐标）。
    // 建筑系统 §6.2：选中建筑/拆除时城市点击不参与（交互只作用于己方领土，且不改产兵城）。
    if (a.click && hitCityId >= 0 && intent.kind != SelectKind::building
        && intent.kind != SelectKind::demolish) {
        if (capitalDesignationMode_ && sim_.faction(playerFid).capitalState.capitalCityId < 0) {
            // 交互（用户建议）：指定成功（点击可行的己方城）→ 退出"指定首都"状态。
            if (sim_.setDesignatedCapital(playerFid, hitCityId)) capitalDesignationMode_ = false;
        } else {
            const auto& city = sim_.map().city(static_cast<size_t>(hitCityId));
            intent.cityX = city.centerX();
            intent.cityY = city.centerY();
            selCityId_ = hitCityId;
        }
    }

    sim_.setPlayerIntent(intent);
}

bool Application::applyPaletteColors() {
    // 双色势力渲染统一重烘焙（init / F5 / F7 共用；视觉工程改进 ⑫）。
    // 数据源 = uiConfig_（data/ 下合并后的配置）：factions[i].color=主色、.secondary=副色；
    // render.tileMix / render.city.mix = 地块格/城市图标混合比例。
    // 势力 1..8 主副色对 → 兵表双色烘焙（TwoToneTintCache：反解模板 → 按 (主,副) 合成）。
    std::vector<std::pair<std::array<int, 3>, std::array<int, 3>>> pairs;
    pairs.reserve(uiConfig_.factions.size() > 0 ? uiConfig_.factions.size() - 1 : 0);
    for (size_t id = 1; id < uiConfig_.factions.size(); ++id) {
        const auto& f = uiConfig_.factions[static_cast<size_t>(id)];
        pairs.emplace_back(f.color, f.secondary);
    }
    if (!sheet_.load(ren_, pairs)) {
        spdlog::error("applyPaletteColors: sprite sheet load failed");
        return false;
    }
    // 主色表（含中立 0 共 9 项）：山贴图 / 城细线与图标共用。
    std::vector<std::array<int, 3>> primaries;
    primaries.reserve(uiConfig_.factions.size());
    for (const auto& f : uiConfig_.factions) primaries.push_back(f.color);
    if (mapRenderer_) mapRenderer_->reloadColors(primaries);
    if (cityRenderer_) cityRenderer_->reloadColors(uiConfig_, uiConfig_.render.city.iconDarken);
    // 玩家指示（环/箭头）与特效爆炸圆：势力 1..8 主色。
    std::vector<std::array<int, 3>> primaries8;
    primaries8.reserve(uiConfig_.factions.size() > 0 ? uiConfig_.factions.size() - 1 : 0);
    for (size_t id = 1; id < uiConfig_.factions.size(); ++id)
        primaries8.push_back(uiConfig_.factions[id].color);
    if (cityMarker_) cityMarker_->reloadColors(primaries8);
    std::vector<std::array<int, 3>> spawnArrowColors;
    spawnArrowColors.reserve(uiConfig_.factions.size() > 0 ? uiConfig_.factions.size() - 1 : 0);
    for (size_t id = 1; id < uiConfig_.factions.size(); ++id)
        spawnArrowColors.push_back(uiConfig_.factionSpawnArrowColor(static_cast<int>(id)));
    if (cityMarker_) cityMarker_->reloadSpawnArrowColors(spawnArrowColors);
    if (effectRenderer_) effectRenderer_->reloadColors(primaries8);
    // 建筑贴图（建筑系统 §7）：颜色口径与城市图标一致（factionCityColor × iconDarken）。
    if (buildingRenderer_) buildingRenderer_->reloadColors(uiConfig_);
    // 地块填色缓存（MapRenderer::draw 用；主:副:白 加权平均）。
    rebuildTilePalette();
    return true;
}

void Application::rebuildTilePalette() {
    // 地块填色：tileColors_ = 渐变中点（t=0.5；方/六/三与单色用地）；
    // tileGradeColors_ = 双色密铺分档配色（arch/laves：下标=档位，按当前密铺的分档数取
    // 不同 t：t = 档位/(档数-1)）。档数与地图无关（只由密铺类型决定）→ 用 1×1 几何推算；
    // 未就绪时用 uiConfig_ 密铺（frame 阶段的 sim 已构建 → simReady_ 优先）。
    const TilingType tt = simReady_ ? sim_.map().tiling() : uiConfig_.map.tilingType();
    tileColors_.clear();
    tileColors_.reserve(uiConfig_.factions.size());
    for (size_t id = 0; id < uiConfig_.factions.size(); ++id)
        tileColors_.push_back(uiConfig_.factionTileColor(static_cast<int>(id)));
    const TilingGeom tg{tt, 1, 1};
    const int paletteSize = std::max(0, tg.tilePaletteSize());
    tileGradeColors_.clear();
    tileGradeColors_.reserve(static_cast<size_t>(paletteSize));
    for (int j = 0; j < paletteSize; ++j) {
        const double t = static_cast<double>(j) / static_cast<double>(paletteSize - 1);
        std::vector<std::array<int, 3>> row;
        row.reserve(uiConfig_.factions.size());
        for (size_t id = 0; id < uiConfig_.factions.size(); ++id)
            row.push_back(uiConfig_.factionTileColor(static_cast<int>(id), t));
        tileGradeColors_.push_back(row);
    }
}

void Application::reloadPalette() {
    // F7：按当前 uiConfig_（data/ 下配置的 factions 主副色 / render.tile / render.city.mix）
    // 重烘焙全部势力色（不重建模拟，当前局面保留）。改 config.json 后按 F5 会连带重建。
    applyPaletteColors();
    spdlog::info("palette re-baked from config (sim untouched)");
}

void Application::reloadConfig() {
    // 调试功能：读盘重建模拟（同种子重启），当前局面丢弃。破坏性，仅调试用。
    // 沿用当前地图选择（--map 覆盖 / 菜单 options / 随机图 P6），避免 F5 后地图被重置回 config 默认（P5 改版修复）。
    if (campaignMode_) {
        campaignLibraryLoaded_ = false;
        campaignLibrary_ = CampaignLibrary{};
        campaignScreen_.releaseTextures();
        std::string error;
        if (!startCampaignAttempt(campaignLevelId_, &error)) {
            campaignScreen_.startErrors[campaignLevelId_] = error;
            campaignRun_ = CampaignRun{};
            paused_ = true;
            returnToCampaignSelect_ = true;
            spdlog::error("campaign reload failed for '{}'", campaignLevelId_);
        }
        return;
    }
    Config cfg = Config::loadFromFile(configPath_.empty() ? kDefaultConfigPath : configPath_);
    resolveMapSelection(cfg);
    const std::uint32_t mapSeed = effectiveMapSeed() == 0 ? seed_ : effectiveMapSeed();
    Simulation fresh(cfg, seed_, mapSeed);
    // 用户反馈：重载后玩家无法游玩（变回全默认 AI）——fresh 必须沿用当前 options
    //（含玩家 aiId=1、势力出场、地图选择），不能走默认 init()（全 aiId=0）。
    if (!fresh.init(sim_.options())) {
        spdlog::error("config reload: re-init from '{}' failed, keeping current sim",
                      configPath_);
        return;
    }
    sim_ = std::move(fresh);
    uiConfig_ = sim_.config();  // 随机图尺寸可能变 → 重配相机（F5 后平移钳制用新尺寸）
    syncCameraToMap();
    selection_ = app::Selection{};
    paused_ = false;
    if (messagePanel_) messagePanel_->clear();  // P4：清掉旧局消息
    // 势力色可能被 config.json 改动 → 统一重烘焙全部势力色（双色系统，视觉工程改进 ⑫：
    // factions[i].color/secondary + render.tile / render.city.mix 为渲染色唯一数据源）。
    applyPaletteColors();
    initPlayerIntent();  // 有玩家：重建后重置意图 + 暂停
    capitalDesignationMode_ = false;  // P15：重建后退出"指定首都"模式
    spdlog::info("config reloaded '{}' → sim restarted (seed={}, tick=0)", configPath_, seed_);
}

void Application::endgameSummary() {
    // 与 headless --summary 同款终局摘要（写日志；不改模拟状态）。
    spdlog::info("=== endgame summary (tick {}) ===", sim_.tickCount());
    for (int id : sim_.selectedFactionIds()) {
        const auto& f = sim_.faction(id);
        spdlog::info("  faction {}: land={} city={} army={} 留存经济={:.2f}", id, f.landCount,
                     f.cityCount, counts_.armyPerFaction[static_cast<size_t>(id)], f.economy);
    }
}

double Application::cycleSpeed(double cur, int dir) {
    // 档位含 <1x（0.25/0.5，隔帧执行逻辑帧，测试用）；+/- 循环步进。
    static constexpr std::array<double, 6> kSteps = {0.25, 0.5, 1.0, 2.0, 4.0, 8.0};
    int idx = 0;
    double best = std::numeric_limits<double>::max();
    for (std::size_t i = 0; i < kSteps.size(); ++i) {
        const double d = std::fabs(cur - kSteps[i]);
        if (d < best) {
            best = d;
            idx = static_cast<int>(i);
        }
    }
    idx = std::clamp(idx + dir, 0, static_cast<int>(kSteps.size()) - 1);
    return kSteps[static_cast<size_t>(idx)];
}

void Application::setupPanels() {
    // P3 面板框架：主面板固定左侧；消息面板（P4）默认隐藏，主面板开关打开。
    panels_.registerPanel(std::make_unique<ui::DebugPanel>());    // 主面板（mainPanel=true）
    auto msg = std::make_unique<ui::MessagePanel>();
    messagePanel_ = msg.get();  // P4：drain 事件需要直接访问（所有权归 PanelManager）
    panels_.registerPanel(std::move(msg));
    auto objectivePanel = std::make_unique<ui::CampaignObjectivePanel>();
    campaignObjectivePanel_ = objectivePanel.get();
    campaignObjectivePanel_->state.title =
        ui::uiText(uiConfig_, "ui.campaign_objective_panel_title.text");
    campaignObjectivePanel_->state.w = ui::scaled(420.0f, uiScale_);
    campaignObjectivePanel_->state.h = ui::scaled(150.0f, uiScale_);
    campaignObjectivePanel_->state.x =
        static_cast<float>(uiConfig_.render.windowWidth) * 0.5f
        - campaignObjectivePanel_->state.w * 0.5f;
    campaignObjectivePanel_->state.y = ui::scaled(18.0f, uiScale_);
    panels_.registerPanel(std::move(objectivePanel));
    panels_.registerPanel(std::make_unique<ui::StatsPanel>());  // P11：统计面板（默认隐藏）
    panels_.registerPanel(std::make_unique<ui::TechPanel>());   // P8：科技面板（默认隐藏）
    // 3.7：排行榜拆成两个面板（主面板"面板"区各一个开关）。
    panels_.registerPanel(
        std::make_unique<ui::LeaderboardPanel>(ui::LeaderboardPanel::Mode::Faction));
    panels_.registerPanel(
        std::make_unique<ui::LeaderboardPanel>(ui::LeaderboardPanel::Mode::Alliance));
    // 布局恢复：按 id 匹配回填位置/大小/可见性（主面板恒显示，忽略）。
    panels_.applyLayout(options_.panels);
    spdlog::info("panel system ready ({} panel(s) registered)", panels_.panels().size());
}

void Application::drainEvents() {
    // P4：每帧取走 sim 产生的事件 → 消息面板（纯展示通道，不碰模拟状态）。
    if (messagePanel_) messagePanel_->addEvents(sim_.takeEvents(), sim_);
}

void Application::drawTechResearchModal(ui::UiRequests& req) {
    const int playerFid = playerFactionId();
    if (playerFid <= 0) return;
    const Faction& f = sim_.faction(playerFid);
    if (!f.tech.researchPending) return;  // 无待选不弹
    const auto& defs = sim_.config().tech.techs;
    if (defs.empty()) return;

    ImGui::SetNextWindowSize(ImVec2(ui::scaled(560.0f, uiScale_), 0.0f), ImGuiCond_Appearing);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.5f));
    ImGui::Begin("科研选择", nullptr,
                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize
                     | ImGuiWindowFlags_NoResize);

    ImGui::TextUnformatted("势力");
    ImGui::SameLine();
    ui::drawFactionName(sim_, playerFid);
    ImGui::SameLine();
    ImGui::TextUnformatted("获得科研机会");
    ImGui::TextUnformatted("科技点已攒满阈值，选择一个科技（数值：新值绿、升级项旧值黄）：");
    ImGui::Separator();

    int choice = -2;  // -2 未选；-1 跳过；>=0 科技下标
    const Config& cfg = sim_.config();
    for (int c : f.tech.candidates) {
        if (c < 0 || c >= static_cast<int>(defs.size())) continue;
        const auto& def = defs[static_cast<size_t>(c)];
        const int cur = (c < static_cast<int>(f.tech.levels.size())) ? f.tech.levels[c] : 0;
        const int newLevel = cur + 1;
        if (newLevel <= 0 || newLevel > static_cast<int>(def.levels.size())) continue;
        const auto& newLv = def.levels[static_cast<size_t>(newLevel - 1)];
        if (newLv.empty()) continue;
        const bool upgrade = cur >= 1;  // 已拥有 → 升级项（显示旧值）
        const std::vector<Config::Tech::Level>* oldLv =
            upgrade ? &def.levels[static_cast<size_t>(cur - 1)] : nullptr;

        ImGui::PushID(c);
        if (ImGui::Selectable(def.name.c_str())) choice = c;
        const bool hovered = ImGui::IsItemHovered();
        // 短描述（texts: tech.<id>.desc[.<level>]：级专用优先，无则通用；正文色，与面板一致）。
        ui::drawTechDesc(cfg, def, newLevel, "      ");
        // 效果行（手写 effects 块优先，否则逐条渲染；数值新值绿/旧值黄）：
        // 唯一入口在 ui/panels/TechText.h，与科技面板共用同一口径。
        ui::drawTechEffects(cfg, def, newLevel, upgrade ? oldLv : nullptr, /*bullet=*/false,
                            "      ");
        // 详细机制 Tooltip（texts: tech.<id>.detail[.<level>]；折行宽度与面板一致）。
        if (hovered) {
            ImGui::BeginTooltip();
            ui::drawTechDetail(cfg, def, newLevel, ImGui::GetFontSize() * 24.0f);
            ImGui::EndTooltip();
        }
        ImGui::PopID();
    }
    ImGui::Separator();
    // 2026-08 细节改进：跳过不提升阈值（下次升级所需科技点数不变）。
    if (ImGui::Button("跳过（放弃本次科研机会 · 下次阈值不变）")) choice = -1;

    if (choice != -2) {  // 用户已做选择 → 写请求（Application renderFrame 消费）
        req.techChosen = true;
        req.techIndex = choice;
    }
    ImGui::End();
}

void Application::drawExitConfirmModal(ui::UiControls& ctrl) {
    if (!exitConfirm_ || returnToMenu_) return;

    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ui::scaled(280.0f, uiScale_), 0.0f), ImGuiCond_Always);
    if (!ImGui::Begin("退出确认", nullptr,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoMove)) {
        ImGui::End();
        return;
    }

    if (campaignMode_) {
        const char* textKey = campaignRun_.completed() ? "ui.campaign_exit_after_result.text"
                                                       : "ui.campaign_exit_confirm.text";
        ImGui::TextWrapped("%s", ui::uiText(uiConfig_, textKey).c_str());
    } else {
        ImGui::TextUnformatted("是否退出到主菜单？");
    }
    const float buttonWidth =
        (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    if (ImGui::Button("是", ImVec2(buttonWidth, 0.0f))) {
        if (campaignMode_) {
            returnToCampaignSelect_ = true;
        } else {
            returnToMenu_ = true;
        }
        exitConfirm_ = false;
    }
    ImGui::SameLine();
    if (ImGui::Button("否", ImVec2(buttonWidth, 0.0f))) {
        exitConfirm_ = false;
        ctrl.paused = false;
    }
    ImGui::End();
}

void Application::locateNextCampaignObjective() {
    if (!campaignMode_ || !campaignRun_.started()) return;
    const std::vector<int>& anchors = campaignRun_.objective().cityAnchors;
    if (anchors.empty()) return;

    const int count = static_cast<int>(anchors.size());
    campaignObjectiveLocateIndex_ =
        std::clamp(campaignObjectiveLocateIndex_, 0, count - 1);
    for (int attempts = 0; attempts < count; ++attempts) {
        const int anchor = anchors[static_cast<std::size_t>(campaignObjectiveLocateIndex_)];
        campaignObjectiveLocateIndex_ = (campaignObjectiveLocateIndex_ + 1) % count;
        const auto city = std::find_if(
            sim_.map().cities().begin(), sim_.map().cities().end(),
            [&](const City& value) { return value.baseIndex == anchor; });
        if (city == sim_.map().cities().end()) {
            spdlog::warn("campaign objective city anchor {} was not found; skipping", anchor);
            continue;
        }

        camera_.centerOn(city->centerX(), city->centerY());
        spdlog::info("campaign objective camera centered on city anchor {}", anchor);
        return;
    }
    spdlog::warn("campaign objective locate found no valid city anchor");
}

void Application::drawCampaignResultModal() {
    if (!campaignMode_ || !campaignRun_.completed() || campaignRun_.resultDismissed()) return;
    const CampaignOutcome& outcome = campaignRun_.outcome();
    const bool victory = outcome.kind == CampaignOutcome::Kind::Victory;
    const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ui::scaled(360.0f, uiScale_), 0.0f), ImGuiCond_Always);
    if (!ImGui::Begin("关卡结算", nullptr,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoMove)) {
        ImGui::End();
        return;
    }
    ImGui::TextUnformatted(
        ui::uiText(uiConfig_,
                   victory ? "ui.campaign_result_victory.text" : "ui.campaign_result_defeat.text")
            .c_str());
    ImGui::TextWrapped("%s", campaignRun_.objective().description.c_str());
    ImGui::TextWrapped("%s", campaignReasonText(uiConfig_, outcome).c_str());
    ImGui::Text("%s %llu",
                ui::uiText(uiConfig_, "ui.campaign_result_tick.text").c_str(),
                static_cast<unsigned long long>(outcome.tick));
    if (victory) {
        if (!campaignPersistError_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.45f, 1.0f));
            ImGui::TextWrapped("%s: %s",
                               ui::uiText(uiConfig_, "ui.campaign_result_save_failed.text").c_str(),
                               campaignPersistError_.c_str());
            ImGui::PopStyleColor();
            if (ImGui::Button(
                    ui::uiText(uiConfig_, "ui.campaign_result_retry_save.text").c_str(),
                    ImVec2(-1.0f, 0.0f))) {
                campaignProgress_.markCompleted(campaignLevelId_);
                if (campaignProgress_.save()) campaignPersistError_.clear();
                else campaignPersistError_ = campaignProgress_.saveError();
            }
        } else {
            ImGui::TextDisabled(
                "%s", ui::uiText(uiConfig_, "ui.campaign_result_saved.text").c_str());
        }
        const float width =
            (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button(ui::uiText(uiConfig_, "ui.campaign_result_return.text").c_str(),
                          ImVec2(width, 0.0f)))
            campaignReturnRequested_ = true;
        ImGui::SameLine();
        if (ImGui::Button(ui::uiText(uiConfig_, "ui.campaign_result_continue.text").c_str(),
                          ImVec2(width, 0.0f)))
            campaignContinueRequested_ = true;
    } else {
        const float width =
            (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button(ui::uiText(uiConfig_, "ui.campaign_result_retry.text").c_str(),
                          ImVec2(width, 0.0f)))
            campaignRetryRequested_ = true;
        ImGui::SameLine();
        if (ImGui::Button(ui::uiText(uiConfig_, "ui.campaign_result_return.text").c_str(),
                          ImVec2(width, 0.0f)))
            campaignReturnRequested_ = true;
    }
    ImGui::End();
}

void Application::applyCampaignResult() {
    if (!campaignRun_.completed()) return;
    paused_ = true;
    if (campaignRun_.outcome().kind != CampaignOutcome::Kind::Victory
        || campaignVictoryPersisted_) {
        return;
    }
    campaignVictoryPersisted_ = true;
    campaignProgress_.markCompleted(campaignLevelId_);
    if (!campaignProgress_.save()) campaignPersistError_ = campaignProgress_.saveError();
    else campaignPersistError_.clear();
}

bool Application::advanceSimulationTick() {
    if (campaignMode_ && campaignRun_.completed()) {
        if (!campaignRun_.resultDismissed()) return false;
        sim_.tick();
        return true;
    }
    if (campaignMode_ && campaignRun_.started()) {
        campaignRun_.advance(sim_);
        if (campaignRun_.completed()) applyCampaignResult();
        return true;
    }
    sim_.tick();
    return true;
}

void Application::syncPanelLayout() {
    // 把当前面板布局写回 options_.panels → 退出时随 options.json 持久化（重启读回）。
    options_.panels = panels_.layout();
}

int Application::run() {
    if (!init()) return 1;

    while (!quit_) {
        // P1 菜单阶段：首次启动或从游戏确认退出后，点「开始游戏」才构建模拟。
        if (!simReady_) {
            if (!prebuilt_ && !skipMenu_) {
                menuStarted_ = false;
                if (!runMenu()) break;
            }
            if (!ensureSimulation()) return 1;
            initPlayerIntent();  // 有玩家：初始意图（普通兵+首都）+ 进入即暂停
        }

        // 固定步长主循环（§3.7）：模拟每 1/60s 一步，渲染独立帧率。
        // speed_/paused_ 只改变 tick 节奏，不改变模拟状态（确定性成立）。
        const double step = 1.0 / sim_.config().sim.tickRate;
        lw::FixedTimestep timestep(step);
        const Uint64 perfFreq = SDL_GetPerformanceFrequency();
        Uint64 last = SDL_GetPerformanceCounter();

        while (!quit_ && !returnToMenu_ && !returnToCampaignSelect_) {
        input_.beginFrame();
        processEvents();
        applyInputs();

        const Uint64 now = SDL_GetPerformanceCounter();
        const double frame = static_cast<double>(now - last) / perfFreq;
        last = now;
        if (stepPending_) {
            // 步进：无论暂停/倍速，本帧恰好推进一个逻辑帧，然后进入暂停。
            advanceSimulationTick();
            stepPending_ = false;
            paused_ = true;
            timestep.reset();
        } else if (!paused_) {
            // 固定步长累加：speed_ 支持 <1x（0.25x/0.5x）——累积得慢，逻辑帧自然隔帧执行。
            timestep.advance(frame * speed_);
            for (int n = timestep.consumeTicks(); n > 0; --n) {
                if (!advanceSimulationTick()) break;
            }
        } else {
            timestep.reset();
        }

        renderFrame();

        // QA 钩子：到达目标 tick 后截图并退出（须在 renderFrame 后，捕获已呈现帧）。
        if (screenshotTick_ >= 0 && !screenshotTaken_ &&
            sim_.tickCount() >= static_cast<std::uint64_t>(screenshotTick_)) {
            screenshotTaken_ = true;
            saveScreenshot(screenshotPath_);
            quit_ = true;
        }

        // vsync 生效时 Present 会阻塞到垂直回扫（自限帧率），再加 Delay 会白拖慢 ~1ms
        // （→ ~56 t/s 慢动作）；仅无 vsync（软件兜底等）时用 Delay 让出 CPU。
        if (!vsync_) SDL_Delay(1);
        }

        // P3 面板布局持久化：退出时把当前面板位置/可见性写回 options.json。
        syncPanelLayout();
        if (!optionsPath_.empty()) options_.saveToFile(optionsPath_);

        if (campaignMode_) {
            campaignProgress_.setViewX(campaignScreen_.viewX);
            campaignProgress_.save();
        }
        if ((!returnToMenu_ && !returnToCampaignSelect_) || quit_) break;

        // 确认返回主菜单：释放当前模拟状态，下一轮重新进入已有菜单循环。
        spdlog::info("returning to menu from game (tick {})", sim_.tickCount());
        const bool toCampaign = returnToCampaignSelect_;
        sim_ = Simulation{};
        simReady_ = false;
        prebuilt_ = false;
        skipMenu_ = false;
        menuStarted_ = false;
        returnToMenu_ = false;
        returnToCampaignSelect_ = false;
        campaignMenuRequested_ = toCampaign;
        campaignMode_ = false;
        campaignRun_ = CampaignRun{};
        if (campaignObjectivePanel_ != nullptr)
            campaignObjectivePanel_->state.available = false;
        exitConfirm_ = false;
        selection_ = app::Selection{};
        hoverCityId_ = -1;
        selCityId_ = -1;
        capitalDesignationMode_ = false;
    }

    spdlog::info("bye ({} ticks)", sim_.tickCount());
    return 0;
}

bool Application::runMenu() {
    mapFiles_ = ui::enumerateMapFiles(kMapDataDir);
    spdlog::info("menu: {} map file(s) found", mapFiles_.size());
    // P6：菜单跨帧状态（二级选图屏/草稿/预览缓存）。局部持有 → 返回前析构（释放预览纹理，
    // ren_ 尚存活）。预览纹理随菜单结束清理，游戏阶段不占内存。
    ui::MenuState menuState;
    menuState.mainSeed = seed_;
    while (!quit_ && !menuStarted_) {
        input_.beginFrame();
        processEvents();
        if (campaignMenuRequested_ && !campaignLibraryLoaded_
            && campaignLoadError_.empty()) {
            const Config config = Config::loadFromFile(
                configPath_.empty() ? kDefaultConfigPath : configPath_);
            std::string error;
            const bool loaded = campaignLibrary_.load(
                config, kLevelDataDir, kScenarioDataDir, kMapDataDir, &error);
            campaignLibraryLoaded_ = loaded;
            campaignLoadError_ = loaded ? std::string() : error;
            if (!loaded)
                spdlog::error("campaign content load failed: {}", error);
        }
        if (campaignMenuRequested_ && !campaignProgressLoaded_) {
            campaignProgress_.load();
            campaignProgressLoaded_ = true;
            campaignScreen_.viewX = campaignProgress_.viewX();
        }

        // 清黑背景，只画菜单（游戏渲染器组尚未使用）。
        SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);
        SDL_RenderClear(ren_);
        ui::beginImGuiFrame();
        ImGui::GetIO().FontGlobalScale = uiScale_;
        // uiScale 传引用：菜单内滑条可调整，调整后带入游戏面板（DebugPanel 共用）。
        ui::MenuResult menuResult;
        ui::CampaignScreenResult campaignResult;
        if (campaignMenuRequested_) {
            ui::CampaignProgressView progressView;
            progressView.completedLevelIds.assign(campaignProgress_.completedLevelIds().begin(),
                                                  campaignProgress_.completedLevelIds().end());
            progressView.loadError = campaignProgress_.loadError();
            progressView.contentError = campaignLoadError_;
            progressView.saveError = campaignProgress_.saveError();
            campaignResult = ui::drawCampaignScreen(campaignScreen_, ren_, campaignLibrary_,
                                                    progressView, uiConfig_, uiScale_);
        } else {
            menuResult =
                ui::drawMenu(menuState, ren_, options_, uiConfig_, mapFiles_, uiScale_);
        }
        ui::renderImGui(ren_);
        SDL_RenderPresent(ren_);

        if (menuResult.campaign) {
            campaignMenuRequested_ = true;
            campaignProgress_.setViewX(campaignScreen_.viewX);
            campaignProgress_.save();
        }
        if (menuResult.freeMode) {
            menuStarted_ = true;
            campaignMode_ = false;
            options_.saveToFile(optionsPath_);  // 思路 1：开始游戏时保存 options.json
        }
        if (campaignResult.action == ui::CampaignScreenResult::Action::Start) {
            std::string error;
            if (startCampaignAttempt(campaignResult.levelId, &error)) {
                campaignMenuRequested_ = false;
                campaignProgress_.setViewX(campaignScreen_.viewX);
                campaignProgress_.save();
                menuStarted_ = true;
            } else {
                campaignScreen_.startErrors[campaignResult.levelId] = error;
                campaignMode_ = false;
                campaignMenuRequested_ = true;
                menuStarted_ = false;
                spdlog::error("campaign start failed for '{}': {}", campaignResult.levelId, error);
            }
        }
        if (campaignResult.action == ui::CampaignScreenResult::Action::Back) {
            campaignMenuRequested_ = false;
            menuState.screen = ui::MenuState::Screen::Home;
            campaignProgress_.setViewX(campaignScreen_.viewX);
            campaignProgress_.save();
        }
        if (campaignResult.action == ui::CampaignScreenResult::Action::ResetProgress) {
            campaignProgress_.reset();
        }
        if (campaignResult.action == ui::CampaignScreenResult::Action::RetrySave) {
            campaignProgress_.save();
        }
        if (menuResult.quit) quit_ = true;
        if (!vsync_) SDL_Delay(16);
    }
    if (campaignMenuRequested_) {
        campaignProgress_.setViewX(campaignScreen_.viewX);
        campaignProgress_.save();
    }
    return menuStarted_;
}

bool Application::ensureSimulation() {
    if (simReady_) return true;  // 已注入（--load）
    if (campaignMode_) return startCampaignAttempt(campaignLevelId_);
    return buildSimulation();
}

void Application::resolveMapSelection(Config& cfg) {
    resolvedMapDefinition_.reset();
    // 当前地图选择：--map 覆盖 > 菜单 options 选择 > 随机图生成（P6）> config 默认。
    if (!mapOverride_.empty()) {
        cfg.map.file = mapOverride_;
        return;
    }
    if (options_.map.kind == MapSelection::Kind::File && !options_.map.file.empty()) {
        cfg.map.file = options_.map.file;
        return;
    }
    if (options_.map.kind == MapSelection::Kind::Random) {
        const std::uint32_t mapSeed = effectiveMapSeed() == 0 ? seed_ : effectiveMapSeed();
        const MapGenParams p{options_.map.width,   options_.map.height,
                             options_.map.seaRatio, options_.map.mountainDensity,
                             options_.map.cityDensity, options_.map.riverDensity,
                             options_.map.swampDensity,
                             options_.map.forceCoast, tilingFromName(options_.map.tiling),
                             cfg.map.forceCoastRangeMultiplier,
                             cfg.map.forceCoastStrengthMultiplier};
        MapDefinition definition;
        if (MapGenerator::generate(mapSeed, p, definition, cfg.city, cfg.river.gen, cfg.map)) {
            resolvedMapDefinition_ = std::move(definition);
            cfg.map.width = resolvedMapDefinition_->cols;
            cfg.map.height = resolvedMapDefinition_->rows;
            cfg.map.tiling = tilingName(resolvedMapDefinition_->tiling);
            return;
        }
        spdlog::error("random map generation failed");
        return;
    }
    // 回退 config 默认。
}

bool Application::buildSimulation() {
    Config cfg = Config::loadFromFile(configPath_.empty() ? kDefaultConfigPath : configPath_);
    resolveMapSelection(cfg);
    // P6 RNG 分离：主种子 seed_ 驱动首都/后续；地图种子 effectiveMapSeed() 驱动地图骰子。
    Simulation fresh(cfg, seed_, effectiveMapSeed());
    if (resolvedMapDefinition_) fresh.setMapDefinition(std::move(*resolvedMapDefinition_));
    if (!fresh.init(options_)) {
        spdlog::error("simulation init failed (map missing?): '{}'", cfg.map.file);
        return false;
    }
    sim_ = std::move(fresh);
    simReady_ = true;
    if (campaignObjectivePanel_ != nullptr)
        campaignObjectivePanel_->state.available = false;
    if (mapRenderer_) mapRenderer_->invalidateWaveCache();  // 新地图/同尺寸新地形：丢弃波纹分组缓存
    uiConfig_ = sim_.config();
    rebuildTilePalette();  // 双色密铺分档：按当前地图密铺重算地块配色（tileColorIndex 用）
    syncCameraToMap();  // 随机图尺寸可能 ≠ 默认 → 重配屏幕变换与相机（大图平移够到边缘）
    spdlog::info("simulation ready (seed={}, mapSeed={}, map='{}', tick=0)", seed_,
                 sim_.mapSeed(), cfg.map.file);
    return true;
}

bool Application::startCampaignAttempt(const std::string& levelId, std::string* error) {
    const Config config = Config::loadFromFile(
        configPath_.empty() ? kDefaultConfigPath : configPath_);
    const auto fail = [&](const std::string& message) {
        if (error) *error = message;
        spdlog::error("关卡 '{}' 启动失败: {}", levelId, message);
        simReady_ = false;
        campaignMode_ = false;
        campaignRun_ = CampaignRun{};
        if (campaignObjectivePanel_ != nullptr)
            campaignObjectivePanel_->state.available = false;
        return false;
    };
    if (!campaignLibraryLoaded_) {
        std::string loadError;
        campaignLibraryLoaded_ =
            campaignLibrary_.load(config, kLevelDataDir, kScenarioDataDir, kMapDataDir,
                                  &loadError);
        if (!campaignLibraryLoaded_) {
            campaignLoadError_ = loadError;
            return fail(loadError);
        }
        campaignLoadError_.clear();
    }
    const CampaignLevelContent* content = campaignLibrary_.find(levelId);
    if (content == nullptr) return fail("未找到关卡 '" + levelId + "'");
    std::string startError;
    campaignRun_ = CampaignRun{};
    campaignObjectiveLocateIndex_ = 0;
    if (!campaignRun_.start(config, *content, sim_, &startError)) return fail(startError);
    campaignMode_ = true;
    campaignLevelId_ = levelId;
    campaignScreen_.startErrors.erase(levelId);
    if (error) error->clear();
    seed_ = content->level.seed;
    simReady_ = true;
    prebuilt_ = false;
    campaignVictoryPersisted_ = false;
    campaignPersistError_.clear();
    exitConfirm_ = false;
    if (mapRenderer_) mapRenderer_->invalidateWaveCache();
    uiConfig_ = sim_.config();
    if (campaignObjectivePanel_ != nullptr) {
        campaignObjectivePanel_->state.available = true;
        campaignObjectivePanel_->state.title =
            ui::uiText(uiConfig_, "ui.campaign_objective_panel_title.text");
    }
    rebuildTilePalette();
    syncCameraToMap();
    initPlayerIntent();
    camera_.reset();
    const int player = playerFactionId();
    if (player > 0) {
        const Faction& faction = sim_.faction(player);
        int capitalCity = faction.capitalState.capitalCityId;
        if (capitalCity < 0 && !faction.cityIds.empty()) capitalCity = faction.cityIds.front();
        if (capitalCity >= 0 && capitalCity < sim_.map().cityCount()) {
            const City& capital = sim_.map().city(capitalCity);
            const double targetX =
                (uiConfig_.map.panelWidth + uiConfig_.render.windowWidth) * 0.5;
            const double targetY = uiConfig_.render.windowHeight * 0.5;
            camera_.pan(targetX - camera_.toScreenX(capital.centerX()),
                        targetY - camera_.toScreenY(capital.centerY()));
            spdlog::info("campaign camera focused on faction {} capital '{}' at ({:.1f},{:.1f})",
                         player, capital.baseIndex, capital.centerX(), capital.centerY());
        }
    }
    spdlog::info("campaign level '{}' started (seed={}, tick=0)", levelId, seed_);
    return true;
}

void Application::syncCameraToMap() {
    // 随机图长宽可与 config 默认（105×95）不同 → 用当前 sim 的 config 重配 tf_ 与 camera_
    // （tf_.mapHeight、camera mapW/mapH 参与屏幕变换与平移钳制，旧值会让大图边缘够不到）。
    const auto& mcfg = uiConfig_.map;
    const auto& rcfg = uiConfig_.render;
    // P12：相机按当前地图世界范围配置（随机图尺寸可能 ≠ 默认 → 重配屏幕变换与相机）。
    const TilingGeom tg = sim_.map().geom();
    tf_ = math::ScreenTransform{static_cast<double>(mcfg.blockSize), mcfg.panelWidth,
                                tg.worldHeight()};
    camera_.configure(tf_, rcfg.windowWidth, rcfg.windowHeight, tg.worldWidth(), tg.worldHeight());
}

void Application::takeScreenshot() {
    // 2026-08 工程改进：截图入 userdata/screenshots/（init 已确保目录存在）。
    saveScreenshot(std::string(kScreenshotDir) + "/screenshot_" + std::to_string(screenshotCounter_++) +
                   ".png");
}

void Application::saveScreenshot(const std::string& name) {
    // 渲染目标为逻辑尺寸（SDL_RenderSetLogicalSize = config 窗口尺寸），
    // 窗口缩放后 GetWindowSize 返回的是缩放后尺寸 → 必须用逻辑尺寸读取，
    // 否则 RenderReadPixels 与目标不匹配会截断（窗口适配后的回归）。
    const int w = sim_.config().render.windowWidth;
    const int h = sim_.config().render.windowHeight;
    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    if (!surf) {
        spdlog::error("screenshot: SDL_CreateRGBSurfaceWithFormat failed: {}", SDL_GetError());
        return;
    }
    if (SDL_RenderReadPixels(ren_, nullptr, SDL_PIXELFORMAT_RGBA32, surf->pixels, surf->pitch) !=
        0) {
        spdlog::error("screenshot: SDL_RenderReadPixels failed: {}", SDL_GetError());
        SDL_FreeSurface(surf);
        return;
    }
    if (IMG_SavePNG(surf, name.c_str()) != 0) {
        spdlog::error("screenshot: IMG_SavePNG '{}' failed: {}", name, IMG_GetError());
    } else {
        spdlog::info("screenshot saved: {}", name);
    }
    SDL_FreeSurface(surf);
}

}  // namespace lw
