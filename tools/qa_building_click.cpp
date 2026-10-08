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

    // ---- 场景 C：拆除队列项（用户定夺：拆除**不入队**，直接生效）----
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
    const std::size_t beforeDemolish = sim.faction(fid).buildQueue.size();
    app.debugSelectDemolish();
    app.debugQueueMouseMove(esx, esy);
    app.debugQueueSyntheticClick(esx, esy);
    app.debugFrameForTest();
    const std::size_t afterDemolish = sim.faction(fid).buildQueue.size();
    std::printf("demolish queued order: before=%zu after=%zu\n", beforeDemolish, afterDemolish);
    ok = ok && beforeDemolish == 1 && afterDemolish == 0;

    // ---- 场景 D：队列幽灵**始终**渲染 + 拆除 ❌ 标记（用户反馈 2026-10-07）----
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
    // D2：拆除模式下把鼠标移到有排队项的格 → ❌ 标记落在该格。
    app.debugSelectDemolish();
    app.debugQueueMouseMove(esx, esy);
    app.debugFrameForTest();
    const std::vector<int> marks = app.debugDemolishMarkCells();
    const int markCell = marks.size() == 1 ? marks[0] : -1;
    std::printf("demolish mark: hover=%d mark=%d\n", app.debugHoveredBuildCell(), markCell);
    ok = ok && queueGhostVisible && markCell == emptyCell;

    // ---- 场景 E：拆除**已建成**建筑 → 立即拆除（不入队、不等 tick）----
    // 场景 B 建的港口还在 coastCell 上；清空队列后点它，应立即消失且队列仍为空。
    sim.faction(fid).buildQueue.clear();
    double hwx = 0.0, hwy = 0.0;
    sim.map().cellCenter(coastCell, hwx, hwy);
    const int hsx = static_cast<int>(app.debugCamera().toScreenX(hwx));
    const int hsy = static_cast<int>(app.debugCamera().toScreenY(hwy));
    const int builtBefore = sim.map().buildingCountOf(fid);
    app.debugSelectDemolish();
    app.debugQueueMouseMove(hsx, hsy);
    app.debugFrameForTest();
    const std::vector<int> harborMarks = app.debugDemolishMarkCells();
    const int harborMark = harborMarks.size() == 1 ? harborMarks[0] : -1;
    app.debugQueueSyntheticClick(hsx, hsy);
    app.debugFrameForTest();
    const int builtAfter = sim.map().buildingCountOf(fid);
    std::printf("demolish built building: mark=%d built %d -> %d queue=%zu\n", harborMark, builtBefore,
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
    // 用户 2026-10-07："两处渲染效果应同步"——点选时箭头也要停在 arrowRadius 上（不是贴格中心）。
    const double turretArrowRadius = cfg.buildingDef(BuildingType::turret).arrowRadius;
    const bool selectArrowOk =
        arrowsSel.size() == 1 && arrowsSel[0].cellIndex == target
        && std::fabs(arrowsSel[0].angleRad - turretFacing) < 1e-12
        && std::fabs(arrowsSel[0].offsetCells - turretArrowRadius) < 1e-12;
    // F3：选中炮塔工具 + 悬停合法格 → **不画箭头**（用户 2026-10-07："鼠标悬停时不应渲染箭头"）。
    // 注意 F2 的点选仍然有效（格点选不会因换工具而清空）→ 断言"悬停格没有箭头"，且总数仍是 F2 那一个。
    app.debugSelectBuilding(static_cast<int>(BuildingType::turret));
    app.debugQueueMouseMove(esx, esy);
    app.debugFrameForTest();
    const std::vector<render::BuildingRenderer::ArrowRequest> arrowsHover = app.debugArrows();
    const int hoverCellNow = app.debugHoveredBuildCell();
    const bool hoverGhostOk = hoverCellNow == emptyCell;
    const bool hoverNoArrowOk =
        std::none_of(arrowsHover.begin(), arrowsHover.end(),
                     [&](const render::BuildingRenderer::ArrowRequest& a) {
                         return a.cellIndex == hoverCellNow;
                     });
    const bool selectArrowOffsetOk =
        !arrowsSel.empty() && std::fabs(arrowsSel[0].offsetCells - turretArrowRadius) < 1e-12;
    std::printf("arrows: idle=%zu selected=%zu(facing ok=%d, offset ok=%d) hoverGhost ok=%d "
                "hoverNoArrow ok=%d\n",
                arrowsIdle, arrowsSel.size(), selectArrowOk ? 1 : 0, selectArrowOffsetOk ? 1 : 0,
                hoverGhostOk ? 1 : 0, hoverNoArrowOk ? 1 : 0);
    ok = ok && arrowsIdle == 0 && selectArrowOk && hoverGhostOk && hoverNoArrowOk;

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

    // ---- 场景 H：拆除也支持按住拖拽多选（用户："拆除的交互逻辑与正常建筑完全一致"）----
    // 现成的靶子：场景 G 刚排了 3 个港口（dragA/dragB/dragC，尚未结算）。按住拖过这三格 → 全删。
    const int demolishQueueBefore = static_cast<int>(sim.faction(fid).buildQueue.size());
    app.debugSelectDemolish();
    app.debugQueueMouseMove(gax, gay);
    app.debugFrameForTest();
    app.debugQueueMouseDown(gax, gay);
    app.debugFrameForTest();
    // 拖拽过程中：三格都应带 ❌ 标记（拖到第二格时只应有两格）。
    app.debugQueueMouseMove(gbx, gby);
    app.debugFrameForTest();
    const std::size_t marksMid = app.debugDemolishMarkCells().size();
    app.debugQueueMouseMove(gcx, gcy);
    app.debugFrameForTest();
    app.debugQueueMouseUp(gcx, gcy);
    app.debugFrameForTest();
    const int demolishQueueAfter = static_cast<int>(sim.faction(fid).buildQueue.size());
    const bool demolishDragOk = demolishQueueBefore == 3 && demolishQueueAfter == 0 && marksMid == 2;
    std::printf("demolish drag x3: queue %d -> %d marksMid=%zu (ok=%d)\n", demolishQueueBefore,
                demolishQueueAfter, marksMid, demolishDragOk ? 1 : 0);
    ok = ok && demolishDragOk;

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
    // 点选"规划中"项的箭头与点选真实建筑一样，也停在 arrowRadius 上（"两处渲染效果应同步"）。
    const bool planArrowOk =
        planArrows.size() == 1 && planArrows[0].cellIndex == planCell
        && std::fabs(planArrows[0].angleRad - planFacing) < 1e-12
        && std::fabs(planArrows[0].offsetCells - turretArrowRadius) < 1e-12;
    std::printf("planned-building arrow: arrows=%zu facing ok=%d offset ok=%d\n", planArrows.size(),
                planArrowOk ? 1 : 0,
                planArrows.empty()
                        ? 0
                        : (std::fabs(planArrows[0].offsetCells - turretArrowRadius) < 1e-12 ? 1 : 0));
    // I2：炮塔工具下拖过"1 个合法格 + 1 个非法格（海）"→ 松手后只留合法格且进入定向态。
    // 先清掉 I1 的计划项：留着一个"同格已排队"会让 I2 的阶段①箭头断言带上规划项箭头。
    sim.faction(fid).buildQueue.clear();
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
    // 阶段①按住期间（还没定向）：已选格的箭头 offset 必须为 0（停在建筑中心，规格 §7）。
    const std::vector<render::BuildingRenderer::ArrowRequest> arrowsStage1 = app.debugArrows();
    const bool stage1OffsetZero =
        !arrowsStage1.empty()
        && std::all_of(arrowsStage1.begin(), arrowsStage1.end(),
                       [](const render::BuildingRenderer::ArrowRequest& ar) {
                           return std::fabs(ar.offsetCells) < 1e-12;
                       });
    app.debugQueueMouseUp(ssx, ssy);
    app.debugFrameForTest();
    // 松手后：只剩合法格，且已进入定向态；定向态下再拖出方向 → 只入队那一个合法格。
    const std::vector<int> afterList = app.debugPendingCellsList();
    const bool aimingAfterDrop = app.debugDirectionDragging();
    // 进入定向态本身就该启动"飞离"（不然一次快速点击-拖拽只有 ~100ms，等按下再飞根本看不见）：
    // 这里不按第二次鼠标，直接注入 240ms 时钟 → 位移必须已接近 R（s(0.8) = 0.96R）。
    const double arrowRadius = cfg.buildingDef(BuildingType::turret).arrowRadius;
    const auto sampleOffsets = [&]() {
        std::vector<double> out;
        for (const auto& ar : app.debugArrows()) out.push_back(ar.offsetCells);
        return out;
    };
    app.debugSetArrowFlyElapsedMs(240);
    app.debugFrameForTest();
    const std::vector<double> offAfterEnter = sampleOffsets();
    // 定向态里**按下鼠标不得重播动画**（用户 2026-10-07："按下鼠标后不要重飞"，否则箭头会先缩回
    // 中心再飞出来）。按下后再走一帧：位移必须保持"已经飞到位"，不能掉回小值。
    // 定方向用的落点取一个**确定的邻格**屏幕坐标（不用 osx+40 这种像素偏移）。
    const int aimCell = okCell + 1;
    double awx2 = 0.0, awy2 = 0.0;
    sim.map().cellCenter(aimCell, awx2, awy2);
    const int asx2 = static_cast<int>(app.debugCamera().toScreenX(awx2));
    const int asy2 = static_cast<int>(app.debugCamera().toScreenY(awy2));
    app.debugQueueMouseMove(asx2, asy2);
    app.debugFrameForTest();
    app.debugQueueMouseDown(asx2, asy2);
    app.debugFrameForTest();
    const std::vector<double> offAfterPress = sampleOffsets();
    app.debugFrameForTest();  // 按住不放再走一帧（真实时钟继续走）
    const std::vector<double> offAfterPressNext = sampleOffsets();
    // 位移曲线对表（纯渲染动画，真实时间，0.3s，s(u) = R(2u − u²)，R = arrowRadius）。
    app.debugSetArrowFlyElapsedMs(150);  // u = 0.5 → s = 0.75 R
    app.debugFrameForTest();
    const std::vector<double> offAt150 = sampleOffsets();
    app.debugSetArrowFlyElapsedMs(300);  // u = 1 → s = R
    app.debugFrameForTest();
    const std::vector<double> offAt300 = sampleOffsets();
    app.debugSetPaused(true);            // 暂停：动画仍须推进（用户 2026-10-07 要求）
    app.debugSetArrowFlyElapsedMs(30);   // 暂停下两个时刻：30ms（≈0.20R）→ 240ms（≈0.96R）
    app.debugFrameForTest();
    const std::vector<double> pausedEarly = sampleOffsets();
    app.debugSetArrowFlyElapsedMs(240);
    app.debugFrameForTest();
    const std::vector<double> pausedLate = sampleOffsets();
    app.debugSetPaused(false);
    const auto allNear = [](const std::vector<double>& v, double want, double tol) {
        return !v.empty()
               && std::all_of(v.begin(), v.end(), [&](double x) {
                      return std::fabs(x - want) < tol;
                  });
    };
    // 注入时刻到本帧取样之间还会走掉几十毫秒真实时间 → 半程给区间，到位点给容差。
    const bool pausedAdvances = !pausedEarly.empty() && !pausedLate.empty()
                                && pausedEarly[0] > 0.0
                                && pausedLate[0] > pausedEarly[0] + 0.3 * arrowRadius;
    const bool enterFlyOk = allNear(offAfterEnter, 0.96 * arrowRadius, 0.06);
    const bool noReplayOnPress = allNear(offAfterPress, 0.96 * arrowRadius, 0.06)
                                 && !offAfterPressNext.empty()
                                 && offAfterPressNext[0] > 0.9 * arrowRadius;
    const bool curveOk = !offAt150.empty() && offAt150[0] > 0.5 * arrowRadius
                         && offAt150[0] < 0.95 * arrowRadius
                         && allNear(offAt300, arrowRadius, 0.02);
    // offset 必须作用到**渲染器产出的 sprite 中心**（不能只在 ArrowRequest 里变了、画面没动）。
    const std::vector<render::BuildingRenderer::ArrowRequest> arrowsMid = app.debugArrows();
    const std::vector<render::BuildingRenderer::Sprite> arrowSpritesMid = app.debugArrowSprites();
    const int arrowAnchorCell = afterList.empty() ? -1 : afterList[0];
    double cellCenterWX = 0.0, cellCenterWY = 0.0;
    sim.map().cellCenter(arrowAnchorCell, cellCenterWX, cellCenterWY);
    const int cellCx = static_cast<int>(std::lround(app.debugCamera().toScreenX(cellCenterWX)));
    const int cellCy = static_cast<int>(std::lround(app.debugCamera().toScreenY(cellCenterWY)));
    bool offsetOnScreenOk = !arrowsMid.empty() && !arrowSpritesMid.empty() && arrowAnchorCell >= 0;
    if (offsetOnScreenOk) {
        const double wantPx = arrowsMid[0].offsetCells * app.debugCamera().cellPx();
        const double gotPx =
            std::hypot(static_cast<double>(arrowSpritesMid[0].cx - cellCx),
                       static_cast<double>(arrowSpritesMid[0].cy - cellCy));
        offsetOnScreenOk = std::fabs(gotPx - wantPx) <= 2.0 && wantPx > 0.0;
        std::printf("arrow sprite offset: want=%.1fpx got=%.1fpx (offset on screen ok=%d)\n", wantPx,
                    gotPx, offsetOnScreenOk ? 1 : 0);
    }
    const bool stage2FlyOk = enterFlyOk && noReplayOnPress && curveOk && pausedAdvances
                             && offsetOnScreenOk;
    // 阶段②松手 = 定方向并入队（这一步才是玩家真正的操作收尾）。
    app.debugQueueMouseUp(asx2, asy2);
    app.debugFrameForTest();
    const std::vector<BuildOrder>& finalQueue = sim.faction(fid).buildQueue;
    const auto hasCell = [](const std::vector<int>& list, int cell) {
        return std::find(list.begin(), list.end(), cell) != list.end();
    };
    const auto queueHasCell = [](const std::vector<BuildOrder>& queue, int cell) {
        return std::any_of(queue.begin(), queue.end(),
                           [&](const BuildOrder& o) { return o.cellIndex == cell; });
    };
    std::printf("invalid dropped on release: mid=%zu after=%zu aiming=%d queue=%zu "
                "(stage1 offset0 ok=%d, stage2 fly ok=%d)\n",
                midList.size(), afterList.size(), aimingAfterDrop ? 1 : 0, finalQueue.size(),
                stage1OffsetZero ? 1 : 0, stage2FlyOk ? 1 : 0);
    std::printf("arrow fly (R=%.2f U): enter(t=240ms) -> %.4f, after press -> %.4f, "
                "press next frame -> %.4f, t=150ms -> %.4f, t=300ms -> %.4f, "
                "paused 30ms -> %.4f, paused 240ms -> %.4f\n",
                arrowRadius, offAfterEnter.empty() ? -1.0 : offAfterEnter[0],
                offAfterPress.empty() ? -1.0 : offAfterPress[0],
                offAfterPressNext.empty() ? -1.0 : offAfterPressNext[0],
                offAt150.empty() ? -1.0 : offAt150[0], offAt300.empty() ? -1.0 : offAt300[0],
                pausedEarly.empty() ? -1.0 : pausedEarly[0],
                pausedLate.empty() ? -1.0 : pausedLate[0]);
    // 不要把 afterList.size() < midList.size() 当不变量——"拖出方向"本身会按鼠标实际经过的路径再采
    // 一些合法格进列表（长期思路 §9 要的行为）。真正要钉住的是：非法格在松手那一刻被剔除、从未入队。
    const bool dropOk = hasCell(midList, okCell) && hasCell(midList, seaCell)
                        && hasCell(afterList, okCell) && !hasCell(afterList, seaCell)
                        && aimingAfterDrop
                        && queueHasCell(finalQueue, okCell) && !queueHasCell(finalQueue, seaCell)
                        && stage1OffsetZero && stage2FlyOk;
    // I3：全非法 → 松手后不进二阶段（待放置清空）。
    // 按住非法格期间：只画幽灵 + 白 ❌，**不画箭头**（悬停/选格未成立时不渲染箭头）。
    // 先复位上一场景残留的已选格（否则"悬停"帧还会带着 I2 的 okCell 箭头）。
    app.debugCancelPendingPlacement();
    app.debugSelectBuilding(static_cast<int>(BuildingType::turret));
    app.debugQueueMouseMove(ssx, ssy);
    app.debugFrameForTest();
    const bool hoverSeaNoArrow = app.debugArrows().empty();
    app.debugQueueMouseDown(ssx, ssy);
    app.debugFrameForTest();
    const bool selectSeaNoArrow = app.debugArrows().empty();
    app.debugQueueMouseUp(ssx, ssy);
    app.debugFrameForTest();
    const std::size_t pendingAllBad = app.debugPendingCells();
    const bool aimingAllBad = app.debugDirectionDragging();
    std::printf("all-invalid: pending=%zu aiming=%d (hoverNoArrow ok=%d, selectNoArrow ok=%d)\n",
                pendingAllBad, aimingAllBad ? 1 : 0, hoverSeaNoArrow ? 1 : 0,
                selectSeaNoArrow ? 1 : 0);
    // 边界：**重新进入定向态不得把还在飞的箭头拽回中心重来**（否则重选格会看到"缩回去再飞"）。
    // 用一块干净空格（不是 okCell——前面那次阶段②松手已把炮塔排在那里）。放在 dropOk 之后，
    // 避免动到上面捕获的队列快照。
    const int edgeCell = 32 * sim.map().width() + 30;  // (30,32)：合成陆块内、空格
    double ew2x = 0.0, ew2y = 0.0;
    sim.map().cellCenter(edgeCell, ew2x, ew2y);
    const int esx2 = static_cast<int>(app.debugCamera().toScreenX(ew2x));
    const int esy2 = static_cast<int>(app.debugCamera().toScreenY(ew2y));
    app.debugCancelPendingPlacement();
    app.debugFrameForTest();
    app.debugQueueMouseMove(esx2, esy2);
    app.debugFrameForTest();
    app.debugQueueMouseDown(esx2, esy2);
    app.debugFrameForTest();
    app.debugQueueMouseUp(esx2, esy2);   // 阶段①松手 → 进定向态，开始飞离
    app.debugFrameForTest();
    app.debugClearArrowFly();            // 重新武装成"还没飞"（真实时钟已走完 0.3s，否则直接满半径）
    app.debugSetArrowFlyElapsedMs(60);   // 半途：s(0.2) = 0.36R
    app.debugFrameForTest();
    const std::vector<double> reenterBefore = sampleOffsets();
    app.debugCancelPendingPlacement();   // 回到"没有已选格"（等价于玩家重新选格）
    app.debugFrameForTest();
    app.debugQueueMouseMove(esx2, esy2);
    app.debugFrameForTest();
    app.debugQueueMouseDown(esx2, esy2);
    app.debugFrameForTest();
    app.debugQueueMouseUp(esx2, esy2);   // 再进定向态
    app.debugFrameForTest();
    app.debugSetArrowFlyElapsedMs(300);  // 若计时被重进重置，这里只会得到小值
    app.debugFrameForTest();
    const std::vector<double> reenterAfter = sampleOffsets();
    const bool noRestartOnReenter =
        !reenterBefore.empty() && reenterBefore[0] > 0.2 * arrowRadius
        && reenterBefore[0] < 0.5 * arrowRadius && allNear(reenterAfter, arrowRadius, 0.02);
    std::printf("re-enter aiming mid-flight: before(t=60ms)=%.4f, after(t=300ms)=%.4f (ok=%d)\n",
                reenterBefore.empty() ? -1.0 : reenterBefore[0],
                reenterAfter.empty() ? -1.0 : reenterAfter[0], noRestartOnReenter ? 1 : 0);
    ok = ok && planArrowOk && dropOk && pendingAllBad == 0 && !aimingAllBad && hoverSeaNoArrow
         && selectSeaNoArrow && noRestartOnReenter;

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
