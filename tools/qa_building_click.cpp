// qa_building_click.cpp — 建筑放置交互的**事件级** QA 探针。
// 为什么需要它：放置依赖 SDL 事件序列（leftDown/leftUp/leftHeld）+ ImGui 捕获状态，
// 按帧轮询式的单测覆盖不到。这里起真窗口、合成鼠标事件、走完整 Application 帧循环，
// 断言"点击己方空格 → 建造项入队 → 结算落地"。无显示器时用 SDL_VIDEODRIVER=dummy 亦可跑
//（只验证输入→状态链路，不验证画面）。
// 与 src/main.cpp / tools/map_editor.cpp 同款：自己提供 main()，不链接 SDL2main。
// 不写这行时 MinGW 会去找 WinMain（SDL 的 SDL_main.h 把 main 改名成 SDL_main），
// 链接期报 "undefined reference to `WinMain'"。
#define SDL_MAIN_HANDLED

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <exception>
#include <string>
#include <vector>

#include <SDL.h>

#include "app/Application.h"
#include "core/GameDefs.h"
#include "core/Options.h"
#include "core/Simulation.h"
#include "render/Camera.h"
#include "sim/systems/BuildingRules.h"
#include "render/BuildingRenderer.h"
#include "world/Map.h"

using namespace lw;

int main(int argc, char** argv) {
  try {
    // 可选参数：截图输出路径（给了就在退出前存一张"当前交互状态"的 PNG，供人眼核对；
    // 无显示器时配 SDL_VIDEODRIVER=offscreen 也能出真图）。
    const std::string shotPath = argc > 1 ? argv[1] : std::string();
    Options opts;
    // 八个槽位齐全；势力 1 = 玩家（aiId=1），其余默认 AI。
    // 注意 Application 构造会先从 userdata/options.json 读一份 → 这里必须**清空重填**，
    // 否则重复 ID 会被 Options::validate 拒绝（读到的是磁盘上的旧配置）。
    opts.factions.clear();
    for (int id = 1; id <= 8; ++id) {
        FactionSlot slot;
        slot.factionId = id;
        slot.enabled = true;
        slot.aiId = (id == 1) ? 1 : 0;
        opts.factions.push_back(slot);
    }
    opts.map.kind = MapSelection::Kind::Random;
    opts.map.tiling = "square";
    opts.map.width = 60;
    opts.map.height = 60;
    opts.map.seaRatio = 0.35;
    opts.map.cityDensity = 0.03;
    opts.map.mountainDensity = 0.0;
    opts.map.riverDensity = 0.0;
    opts.map.randomSeed = 12345;

    Application app(12345, "data/config.jsonc", "", /*skipMenu=*/true);
    if (!app.initWindowForTest(opts)) {
        std::printf("FAIL initWindow\n");
        return 1;
    }
    if (!app.initGameForTest()) {
        std::printf("FAIL initGame\n");
        return 1;
    }

    Simulation& sim = app.debugSim();
    const int fid = 1;
    Faction& f = sim.faction(fid);
    std::printf("player=%d alive=%d aiId=%d economy=%.1f land=%d\n", fid, f.alive ? 1 : 0, f.aiId,
                f.economy, f.landCount);
    // 找一个己方陆地空格（非城市/无建筑）作为点击目标；找不到就临时划一块出来。
    // 手工划一块干净的己方陆地（不依赖随机图的开局分布；等价于"玩家已扩张到此处"）。
    for (int y = 25; y < 33; ++y)
        for (int x = 25; x < 33; ++x) {
            MapCell& c = sim.map().atIndex(y * sim.map().width() + x);
            c.land = true;
            c.cityId = -1;
            c.mountain = false;
            c.belongi = fid;
        }
    int target = -1;
    for (int idx = 0; idx < sim.map().cellCount() && target < 0; ++idx) {
        const MapCell& c = sim.map().atIndex(idx);
        if (c.land && c.belongi == fid && c.cityId < 0 && c.buildingId < 0) target = idx;
    }
    if (target < 0) {
        std::printf("FAIL no own land cell\n");
        return 1;
    }
    double wx = 0.0, wy = 0.0;
    sim.map().cellCenter(target, wx, wy);
    std::printf("target cell=%d world=(%.2f,%.2f)\n", target, wx, wy);

    // 相机对准目标格；窗口逻辑尺寸取 config 的 render 尺寸。
    const Config& cfg = sim.config();
    app.debugCamera().zoomAt(cfg.render.windowWidth * 0.5, cfg.render.windowHeight * 0.5, 1.0);
    app.debugCamera().pan(0.0, 0.0);
    // 用"世界→屏幕"算点击点（连续版；与放置逻辑同一套换算）。
    const int sx = static_cast<int>(app.debugCamera().toScreenX(wx));
    const int sy = static_cast<int>(app.debugCamera().toScreenY(wy));
    std::printf("click screen=(%d,%d)\n", sx, sy);

    // 给足经济（炮塔 100）：否则队首会一直"等待"，看不到落地。
    sim.faction(fid).economy = 5000.0;
    // 选中炮塔（等价于点主面板图标），合成点击，跑一帧。
    app.debugSelectBuilding(static_cast<int>(BuildingType::turret));
    std::printf("intent kind=%d index=%d\n", static_cast<int>(sim.playerIntent().kind),
                sim.playerIntent().index);
    // 第一段：点选格（炮塔需方向 → 进入"定向态"）。用**真实事件序列**：move → down → up。
    app.debugQueueMouseMove(sx, sy);
    app.debugFrameForTest();
    app.debugQueueMouseDown(sx, sy);
    app.debugFrameForTest();
    app.debugQueueMouseUp(sx, sy);
    app.debugFrameForTest();
    const std::size_t pending1 = app.debugPendingCells();
    const bool aiming1 = app.debugDirectionDragging();
    std::printf("after click1: pendingCells=%zu aiming=%d queue=%zu\n", pending1, aiming1 ? 1 : 0,
                sim.faction(fid).buildQueue.size());
    // 第二段：在**另一个合法格**按下-拖拽-松手 → 定方向并入队。
    // 回归点（用户实测）：这一次按下-松手只准发出**一个**建造请求（= 第一段选的格），
    // 落点格绝不能被当成新的待放置格（曾经的 bug：两次点击排了两个炮塔）。
    app.debugQueueMouseMove(sx + 40, sy + 40);
    app.debugFrameForTest();
    app.debugQueueMouseDown(sx + 40, sy + 40);
    app.debugFrameForTest();
    app.debugQueueMouseMove(sx + 56, sy + 56);
    app.debugFrameForTest();
    app.debugQueueMouseUp(sx + 56, sy + 56);
    app.debugFrameForTest();
    const std::vector<BuildOrder>& queueAfterAim = sim.faction(fid).buildQueue;
    const bool aimSendsOneRequest =
        queueAfterAim.size() == 1 && queueAfterAim[0].cellIndex == target
        && app.debugPendingCells() == 0 && !app.debugDirectionDragging();
    std::printf("after aim-drag: queue=%zu firstCell=%d (oneRequest ok=%d) pending=%zu\n",
                queueAfterAim.size(), queueAfterAim.empty() ? -1 : queueAfterAim[0].cellIndex,
                aimSendsOneRequest ? 1 : 0, app.debugPendingCells());
    for (int i = 0; i < 3; ++i) sim.tick();
    const int built = sim.map().buildingCountOf(fid);
    std::printf("after 3 ticks: queue=%zu buildings=%d\n", sim.faction(fid).buildQueue.size(),
                built);
    bool ok = built > 0 && pending1 == 1 && aiming1 && aimSendsOneRequest;

    // ---- 场景 B：不需方向的建筑（港口）——一次点击即入队 ----
    // 港口要求临海：在合成陆块西侧铺一格海（同时把该格也划给玩家 → 港口格西邻为海）。
    for (int y = 25; y < 33; ++y) {
        MapCell& sea = sim.map().atIndex(y * sim.map().width() + 24);
        sea.land = false;
        sea.cityId = -1;
        sea.mountain = false;
        sea.belongi = 0;
    }
    // (26,25)：西邻 (25,25) 为陆、与海隔一格 → 不行；改用 (25,26)？直接取"西邻为海"的
    // 且尚未被炮塔占用的格：合成陆块是 (25..32)²，海在第 24 列 → 只有 (25,y) 临海，
    // 而 (25,25) 已被炮塔占用 → 用 (25,26)。
    const int coastCell = 26 * sim.map().width() + 25;  // (25,26)：西邻 (24,26) 为海、未被占用
    double cwx = 0.0, cwy = 0.0;
    sim.map().cellCenter(coastCell, cwx, cwy);
    const int csx = static_cast<int>(app.debugCamera().toScreenX(cwx));
    const int csy = static_cast<int>(app.debugCamera().toScreenY(cwy));
    app.debugSelectBuilding(static_cast<int>(BuildingType::harbor));
    app.debugQueueMouseMove(csx, csy);
    app.debugQueueSyntheticClick(csx, csy);
    app.debugFrameForTest();
    const int harborQueued = static_cast<int>(sim.faction(fid).buildQueue.size());
    for (int i = 0; i < 3; ++i) sim.tick();
    const bool harborBuilt = sim.map().buildingCountOf(fid) == built + 1;
    std::printf("harbor: queued=%d built=%d\n", harborQueued, harborBuilt ? 1 : 0);
    ok = ok && harborQueued == 1 && harborBuilt;

    // ---- 场景 C：擦除队列项（用户定夺：擦除**不入队**，直接生效）----
    // 在空格排队一项，再点同一格 → 队列项应被直接删除，队列空。
    // 用一个空格：coastCell 已被港口占用 → 取它东邻。
    const int emptyCell = coastCell + 1;
    double ewx = 0.0, ewy = 0.0;
    sim.map().cellCenter(emptyCell, ewx, ewy);
    const int esx = static_cast<int>(app.debugCamera().toScreenX(ewx));
    const int esy = static_cast<int>(app.debugCamera().toScreenY(ewy));
    app.debugSelectBuilding(static_cast<int>(BuildingType::ammo_depot));
    app.debugQueueMouseMove(esx, esy);
    app.debugFrameForTest();
    std::printf("ammo_depot: emptyCell=%d hover=%d canPlace=%d ghosts=%zu\n", emptyCell,
                app.debugHoveredBuildCell(),
                BuildingRules::canPlace(sim, fid, BuildingType::ammo_depot, emptyCell) ? 1 : 0,
                app.debugGhostCells().size());
    app.debugQueueSyntheticClick(esx, esy);
    app.debugFrameForTest();
    const std::size_t beforeErase = sim.faction(fid).buildQueue.size();
    app.debugSelectErase();
    app.debugQueueMouseMove(esx, esy);
    app.debugQueueSyntheticClick(esx, esy);
    app.debugFrameForTest();
    const std::size_t afterErase = sim.faction(fid).buildQueue.size();
    std::printf("erase queued order: before=%zu after=%zu\n", beforeErase, afterErase);
    ok = ok && beforeErase == 1 && afterErase == 0;

    // ---- 场景 D：队列幽灵**始终**渲染 + 擦除 ❌ 标记（用户反馈 2026-10-07）----
    // D1：重新排一项，然后切到"选兵种"（非建筑模式）→ 队列规划项仍应被收集为幽灵。
    app.debugSelectBuilding(static_cast<int>(BuildingType::ammo_depot));
    app.debugQueueMouseMove(esx, esy);
    app.debugQueueSyntheticClick(esx, esy);
    app.debugFrameForTest();
    const std::size_t queuedAgain = sim.faction(fid).buildQueue.size();
    {
        PlayerIntent intent = sim.playerIntent();
        intent.kind = SelectKind::unit;
        intent.index = static_cast<int>(ArmyType::normal);
        sim.setPlayerIntent(intent);
    }
    app.debugQueueMouseMove(esx + 8, esy + 8);  // 鼠标离开该格：幽灵只可能来自队列
    app.debugFrameForTest();
    const std::vector<int> ghostsUnitMode = app.debugGhostCells();
    const bool queueGhostVisible =
        ghostsUnitMode.size() == queuedAgain
        && std::find(ghostsUnitMode.begin(), ghostsUnitMode.end(), emptyCell) != ghostsUnitMode.end();
    std::printf("queue ghosts in unit mode: queued=%zu ghosts=%zu visible=%d\n", queuedAgain,
                ghostsUnitMode.size(), queueGhostVisible ? 1 : 0);
    // D2：擦除模式下把鼠标移到有排队项的格 → ❌ 标记落在该格。
    app.debugSelectErase();
    app.debugQueueMouseMove(esx, esy);
    app.debugFrameForTest();
    const std::vector<int> marks = app.debugEraseMarkCells();
    const int markCell = marks.size() == 1 ? marks[0] : -1;
    std::printf("erase mark: hover=%d mark=%d\n", app.debugHoveredBuildCell(), markCell);
    ok = ok && queueGhostVisible && markCell == emptyCell;

    // ---- 场景 E：擦除**已建成**建筑 → 立即拆除（不入队、不等 tick）----
    // 场景 B 建的港口还在 coastCell 上；清空队列后点它，应立即消失且队列仍为空。
    sim.faction(fid).buildQueue.clear();
    double hwx = 0.0, hwy = 0.0;
    sim.map().cellCenter(coastCell, hwx, hwy);
    const int hsx = static_cast<int>(app.debugCamera().toScreenX(hwx));
    const int hsy = static_cast<int>(app.debugCamera().toScreenY(hwy));
    const int builtBefore = sim.map().buildingCountOf(fid);
    app.debugSelectErase();
    app.debugQueueMouseMove(hsx, hsy);
    app.debugFrameForTest();
    const std::vector<int> harborMarks = app.debugEraseMarkCells();
    const int harborMark = harborMarks.size() == 1 ? harborMarks[0] : -1;
    app.debugQueueSyntheticClick(hsx, hsy);
    app.debugFrameForTest();
    const int builtAfter = sim.map().buildingCountOf(fid);
    std::printf("erase built building: mark=%d built %d -> %d queue=%zu\n", harborMark, builtBefore,
                builtAfter, sim.faction(fid).buildQueue.size());
    ok = ok && harborMark == coastCell && builtAfter == builtBefore - 1
         && sim.faction(fid).buildQueue.empty() && sim.faction(fid).buildingCount == builtAfter;

    // ---- 场景 F：方向箭头的渲染时机（长期思路 §12/§13/§16）----
    // F1：选兵种模式 + 鼠标在无关格 → 已建成的炮塔**不该**常显箭头。
    {
        PlayerIntent intent = sim.playerIntent();
        intent.kind = SelectKind::unit;
        intent.index = static_cast<int>(ArmyType::normal);
        sim.setPlayerIntent(intent);
    }
    app.debugQueueMouseMove(esx + 60, esy + 60);
    app.debugFrameForTest();
    const std::size_t arrowsIdle = app.debugArrows().size();
    // F2：点选炮塔所在格 → 恰好一个箭头，角度 = 建筑真实朝向（点选建筑的"详细信息"）。
    double twx = 0.0, twy = 0.0;
    sim.map().cellCenter(target, twx, twy);
    const int tsx = static_cast<int>(app.debugCamera().toScreenX(twx));
    const int tsy = static_cast<int>(app.debugCamera().toScreenY(twy));
    const double turretFacing = sim.map().building(sim.map().buildingAt(target)).facingRad;
    app.debugQueueMouseMove(tsx, tsy);
    app.debugQueueSyntheticClick(tsx, tsy);
    app.debugFrameForTest();
    const std::vector<render::BuildingRenderer::ArrowRequest> arrowsSel = app.debugArrows();
    const bool selectArrowOk = arrowsSel.size() == 1 && arrowsSel[0].cellIndex == target
                               && std::fabs(arrowsSel[0].angleRad - turretFacing) < 1e-12;
    // F3：选中炮塔工具 + 悬停合法格 → 预放置箭头（指向鼠标）。
    // 注意 F2 的点选仍然有效（格点选不会因换工具而清空）→ 这里断言"悬停格有箭头"而不是总数。
    app.debugSelectBuilding(static_cast<int>(BuildingType::turret));
    app.debugQueueMouseMove(esx, esy);
    app.debugFrameForTest();
    const std::vector<render::BuildingRenderer::ArrowRequest> arrowsHover = app.debugArrows();
    const int hoverCellNow = app.debugHoveredBuildCell();
    const bool hoverArrowOk =
        std::any_of(arrowsHover.begin(), arrowsHover.end(),
                    [&](const render::BuildingRenderer::ArrowRequest& a) {
                        return a.cellIndex == hoverCellNow;
                    });
    std::printf("arrows: idle=%zu selected=%zu(facing ok=%d) hover=%zu(hoverArrow ok=%d)\n",
                arrowsIdle, arrowsSel.size(), selectArrowOk ? 1 : 0, arrowsHover.size(),
                hoverArrowOk ? 1 : 0);
    ok = ok && arrowsIdle == 0 && selectArrowOk && hoverArrowOk;

    // ---- 场景 G：按住拖拽一次排多个建造请求（长期思路 §9"鼠标拖拽以连续选择多个"）----
    // 港口（不需方向）：按下 → 沿一列拖过 3 格 → 松手 → 三格按**鼠标落点顺序**入队。
    sim.faction(fid).buildQueue.clear();
    const int dragA = 27 * sim.map().width() + 25;  // (25,27)：临海（第 24 列是海）
    const int dragB = dragA + sim.map().width();    // (25,28)
    const int dragC = dragB + sim.map().width();    // (25,29)
    const auto screenOf = [&](int cell, int& ox, int& oy) {
        double cwx = 0.0, cwy = 0.0;
        sim.map().cellCenter(cell, cwx, cwy);
        ox = static_cast<int>(app.debugCamera().toScreenX(cwx));
        oy = static_cast<int>(app.debugCamera().toScreenY(cwy));
    };
    int gax = 0, gay = 0, gbx = 0, gby = 0, gcx = 0, gcy = 0;
    screenOf(dragA, gax, gay);
    screenOf(dragB, gbx, gby);
    screenOf(dragC, gcx, gcy);
    app.debugSelectBuilding(static_cast<int>(BuildingType::harbor));
    app.debugQueueMouseMove(gax, gay);
    app.debugFrameForTest();
    app.debugQueueMouseDown(gax, gay);
    app.debugFrameForTest();
    app.debugQueueMouseMove(gbx, gby);
    app.debugFrameForTest();
    app.debugQueueMouseMove(gcx, gcy);
    app.debugFrameForTest();
    app.debugQueueMouseUp(gcx, gcy);
    app.debugFrameForTest();
    const std::vector<BuildOrder>& dragQueue = sim.faction(fid).buildQueue;
    const bool dragOk = dragQueue.size() == 3 && dragQueue[0].cellIndex == dragA
                        && dragQueue[1].cellIndex == dragB && dragQueue[2].cellIndex == dragC;
    std::printf("drag place x3: queue=%zu cells=%d,%d,%d (order ok=%d)\n", dragQueue.size(),
                dragQueue.size() > 0 ? dragQueue[0].cellIndex : -1,
                dragQueue.size() > 1 ? dragQueue[1].cellIndex : -1,
                dragQueue.size() > 2 ? dragQueue[2].cellIndex : -1, dragOk ? 1 : 0);
    ok = ok && dragOk;

    // ---- 场景 H：擦除也支持按住拖拽多选（用户："擦除的交互逻辑与正常建筑完全一致"）----
    // 现成的靶子：场景 G 刚排了 3 个港口（dragA/dragB/dragC，尚未结算）。按住拖过这三格 → 全删。
    const int eraseQueueBefore = static_cast<int>(sim.faction(fid).buildQueue.size());
    app.debugSelectErase();
    app.debugQueueMouseMove(gax, gay);
    app.debugFrameForTest();
    app.debugQueueMouseDown(gax, gay);
    app.debugFrameForTest();
    // 拖拽过程中：三格都应带 ❌ 标记（拖到第二格时只应有两格）。
    app.debugQueueMouseMove(gbx, gby);
    app.debugFrameForTest();
    const std::size_t marksMid = app.debugEraseMarkCells().size();
    app.debugQueueMouseMove(gcx, gcy);
    app.debugFrameForTest();
    app.debugQueueMouseUp(gcx, gcy);
    app.debugFrameForTest();
    const int eraseQueueAfter = static_cast<int>(sim.faction(fid).buildQueue.size());
    const bool eraseDragOk = eraseQueueBefore == 3 && eraseQueueAfter == 0 && marksMid == 2;
    std::printf("erase drag x3: queue %d -> %d marksMid=%zu (ok=%d)\n", eraseQueueBefore,
                eraseQueueAfter, marksMid, eraseDragOk ? 1 : 0);
    ok = ok && eraseDragOk;

    // ---- 场景 I：规划中建筑的详细渲染 + 阶段①非法格松手剔除（用户反馈 2026-10-07）----
    // I1：排一个炮塔（不 tick，停在队列里）→ 点选该格 → 应画出"规划中"的朝向箭头。
    sim.faction(fid).buildQueue.clear();
    const int planCell = 30 * sim.map().width() + 29;  // (29,30)：合成陆块内、空格
    for (int y = 25; y < 33; ++y) {
        MapCell& c = sim.map().atIndex(y * sim.map().width() + 29);
        c.land = true;
        c.cityId = -1;
        c.mountain = false;
        c.belongi = fid;
    }
    const double planFacing = 1.25;
    if (!sim.enqueueBuildOrder(fid, BuildOrder{BuildingType::turret, planCell, planFacing})) {
        std::printf("FAIL enqueue planned order\n");
        return 1;
    }
    double pwx = 0.0, pwy = 0.0;
    sim.map().cellCenter(planCell, pwx, pwy);
    const int psx = static_cast<int>(app.debugCamera().toScreenX(pwx));
    const int psy = static_cast<int>(app.debugCamera().toScreenY(pwy));
    {
        PlayerIntent intent = sim.playerIntent();
        intent.kind = SelectKind::unit;  // 先退出建筑模式，避免混入预放置箭头
        intent.index = static_cast<int>(ArmyType::normal);
        sim.setPlayerIntent(intent);
    }
    app.debugQueueMouseMove(psx, psy);
    app.debugFrameForTest();
    app.debugQueueMouseDown(psx, psy);
    app.debugFrameForTest();
    app.debugQueueMouseUp(psx, psy);
    app.debugFrameForTest();
    const std::vector<render::BuildingRenderer::ArrowRequest> planArrows = app.debugArrows();
    const bool planArrowOk =
        planArrows.size() == 1 && planArrows[0].cellIndex == planCell
        && std::fabs(planArrows[0].angleRad - planFacing) < 1e-12;
    std::printf("planned-building arrow: arrows=%zu facing ok=%d\n", planArrows.size(),
                planArrowOk ? 1 : 0);
    // I2：炮塔工具下拖过"1 个合法格 + 1 个非法格（海）"→ 松手后只留合法格且进入定向态。
    const int seaCell = 26 * sim.map().width() + 24;  // 第 24 列是海（非己方、非陆地）
    double swx = 0.0, swy = 0.0;
    sim.map().cellCenter(seaCell, swx, swy);
    const int ssx = static_cast<int>(app.debugCamera().toScreenX(swx));
    const int ssy = static_cast<int>(app.debugCamera().toScreenY(swy));
    const int okCell = 31 * sim.map().width() + 30;  // (30,31)：己方陆地空格
    double owx = 0.0, owy = 0.0;
    sim.map().cellCenter(okCell, owx, owy);
    const int osx = static_cast<int>(app.debugCamera().toScreenX(owx));
    const int osy = static_cast<int>(app.debugCamera().toScreenY(owy));
    app.debugSelectBuilding(static_cast<int>(BuildingType::turret));
    app.debugQueueMouseMove(osx, osy);
    app.debugFrameForTest();
    app.debugQueueMouseDown(osx, osy);
    app.debugFrameForTest();
    app.debugQueueMouseMove(ssx, ssy);  // 拖到海格（非法）
    app.debugFrameForTest();
    const std::vector<int> midList = app.debugPendingCellsList();  // 松手前：合法 + 非法都在
    app.debugQueueMouseUp(ssx, ssy);
    app.debugFrameForTest();
    // 松手后：只剩合法格，且已进入定向态；定向态下再拖出方向 → 只入队那一个合法格。
    const std::vector<int> afterList = app.debugPendingCellsList();
    const bool aimingAfterDrop = app.debugDirectionDragging();
    app.debugQueueMouseMove(osx + 40, osy + 40);
    app.debugFrameForTest();
    app.debugQueueMouseDown(osx + 40, osy + 40);
    app.debugFrameForTest();
    app.debugQueueMouseUp(osx + 40, osy + 40);
    app.debugFrameForTest();
    const std::vector<BuildOrder>& finalQueue = sim.faction(fid).buildQueue;
    const auto hasCell = [](const std::vector<int>& list, int cell) {
        return std::find(list.begin(), list.end(), cell) != list.end();
    };
    const auto queueHasCell = [](const std::vector<BuildOrder>& queue, int cell) {
        return std::any_of(queue.begin(), queue.end(),
                           [&](const BuildOrder& o) { return o.cellIndex == cell; });
    };
    std::printf("invalid dropped on release: mid=%zu after=%zu aiming=%d queue=%zu\n",
                midList.size(), afterList.size(), aimingAfterDrop ? 1 : 0, finalQueue.size());
    // 松手前两个格都在（合法 okCell + 非法 seaCell）；松手后只剩合法格、且进入定向态；
    // 定向态再拖出方向 → 合法格入队、非法格从未入队。
    const bool dropOk = hasCell(midList, okCell) && hasCell(midList, seaCell)
                        && hasCell(afterList, okCell) && !hasCell(afterList, seaCell)
                        && afterList.size() < midList.size() && aimingAfterDrop
                        && queueHasCell(finalQueue, okCell) && !queueHasCell(finalQueue, seaCell);
    // I3：全非法 → 松手后不进二阶段（待放置清空）。
    app.debugSelectBuilding(static_cast<int>(BuildingType::turret));
    app.debugQueueMouseMove(ssx, ssy);
    app.debugFrameForTest();
    app.debugQueueMouseDown(ssx, ssy);
    app.debugFrameForTest();
    app.debugQueueMouseUp(ssx, ssy);
    app.debugFrameForTest();
    const std::size_t pendingAllBad = app.debugPendingCells();
    const bool aimingAllBad = app.debugDirectionDragging();
    std::printf("all-invalid: pending=%zu aiming=%d\n", pendingAllBad, aimingAllBad ? 1 : 0);
    ok = ok && planArrowOk && dropOk && pendingAllBad == 0 && !aimingAllBad;

    if (!shotPath.empty()) {
        app.debugFrameForTest();  // 先渲染一帧到当前交互状态
        app.debugSaveScreenshot(shotPath);
        std::printf("screenshot: %s\n", shotPath.c_str());
    }

    std::printf(ok ? "PASS\n" : "FAIL\n");
    return ok ? 0 : 2;
  } catch (const std::exception& e) {
    std::printf("EXCEPTION: %s\n", e.what());
    return 3;
  }
}
