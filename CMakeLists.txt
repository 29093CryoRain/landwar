cmake_minimum_required(VERSION 3.20)
project(landwar LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(LANDWAR_WARNINGS_AS_ERRORS "Treat project compiler warnings as errors" OFF)

# ---------------------------------------------------------------------------
# 依赖 (MSYS2 UCRT64, docs/environment-setup.md 方案A A.1)
# ---------------------------------------------------------------------------
find_package(SDL2 REQUIRED)
find_package(SDL2_image REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(spdlog REQUIRED)
# EnTT 是 header-only。
# 非 Windows：优先使用仓库内 _deps/entt/include（CI 也按此路径准备），避免 WSL 等环境因
#   继承 Windows PATH 而误命中 MSYS2 的 EnTT——那会把 MinGW 头（assert.h 等）注入 -isystem，
#   使 Linux 编译在 nlohmann/json 处报 "_assert was not declared"。
# Windows：保持原行为（系统包优先，_deps 兜底）。
set(LANDWAR_VENDORED_ENTT "${CMAKE_SOURCE_DIR}/_deps/entt/include")
if(NOT WIN32 AND EXISTS "${LANDWAR_VENDORED_ENTT}/entt/entt.hpp")
    add_library(EnTT INTERFACE)
    target_include_directories(EnTT INTERFACE "${LANDWAR_VENDORED_ENTT}")
    add_library(EnTT::EnTT ALIAS EnTT)
else()
    find_package(EnTT QUIET)
    if(NOT EnTT_FOUND)
        if(EXISTS "${LANDWAR_VENDORED_ENTT}/entt/entt.hpp")
            add_library(EnTT INTERFACE)
            target_include_directories(EnTT INTERFACE "${LANDWAR_VENDORED_ENTT}")
            add_library(EnTT::EnTT ALIAS EnTT)
        else()
            message(FATAL_ERROR "EnTT not found. Install EnTT or put headers in _deps/entt/include")
        endif()
    endif()
endif()

# ---------------------------------------------------------------------------
# Dear ImGui（本地 _deps/imgui-src，CI 下载 v1.91.6）
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    imgui
    SOURCE_DIR ${CMAKE_SOURCE_DIR}/_deps/imgui-src
)
FetchContent_MakeAvailable(imgui)

find_package(Git REQUIRED)
set(imgui_backend_dir "${CMAKE_CURRENT_BINARY_DIR}/imgui-backends")
set(imgui_backend_patch "${CMAKE_CURRENT_SOURCE_DIR}/cmake/imgui-sdl-logical-size.patch")
set(imgui_backend_script "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PrepareImGuiBackends.cmake")
set(imgui_backends)
foreach(backend IN ITEMS imgui_impl_sdl2.cpp imgui_impl_sdlrenderer2.cpp)
    set(backend_source "${imgui_SOURCE_DIR}/backends/${backend}")
    set(backend_output "${imgui_backend_dir}/backends/${backend}")
    add_custom_command(
        OUTPUT "${backend_output}"
        COMMAND "${CMAKE_COMMAND}"
            "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}"
            "-DSOURCE=${backend_source}"
            "-DOUTPUT_DIR=${imgui_backend_dir}"
            "-DPATCH=${imgui_backend_patch}"
            -P "${imgui_backend_script}"
        DEPENDS "${backend_source}" "${imgui_backend_patch}" "${imgui_backend_script}"
        VERBATIM)
    list(APPEND imgui_backends "${backend_output}")
endforeach()

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_backends}
)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL2::SDL2)

# ---------------------------------------------------------------------------
# 工程源码统一警告（2026-08 工程改进：GLOB_RECURSE → 显式源列表；
# 新文件须手动加入对应列表，杜绝"加了文件忘进工程"与增量扫描漂移）。
# 警告仅作用于本项目目标（第三方 imgui/entt/spdlog 不动）。
# ---------------------------------------------------------------------------
function(landwar_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(LANDWAR_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        # GCC 13 的已知误报（与本项目代码无关，故按"精确抑制"处理，不做全局降级）：
        # `-O2` 下 GCC 把 fmt 的 dragon 浮点格式化（format_dragon → bigint::assign →
        # basic_memory_buffer::grow → std::copy → __builtin_memmove）整条内联进 Tiling.cpp /
        # map_editor.cpp，然后在 stl_algobase.h 报 "forming offset 4 is out of the bounds [0, 4]"。
        # 触发点是 libstdc++/libfmt 头文件里的一行 `std::copy`，无法在本项目代码里修；
        # 同一处内联还会以 `-Wstringop-overflow` 的形态出现（"writing between 5 and … bytes
        # into a region of size 4"，同样是这段 std::copy）→ 两条一起精确抑制。
        # 其余 -Wall -Wextra（含 -Werror）保持原样。
        # 复核：`g++ -O2 -Wall -Wextra` 无抑制时稳定复现（MSYS2 的 g++ 13 同样命中）。
        target_compile_options(${target} PRIVATE -Wno-array-bounds -Wno-stringop-overflow)
        if(LANDWAR_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# ---------------------------------------------------------------------------
# 模拟核心库（纯逻辑，无渲染/平台依赖）— 无头模式与单元测试共用
# ---------------------------------------------------------------------------
add_library(landwar_core STATIC
    src/campaign/Campaign.cpp
    src/campaign/CampaignProgress.cpp
    src/campaign/CampaignRun.cpp
    src/core/Config.cpp
    src/core/MathUtil.cpp
    src/core/Options.cpp
    src/core/Paths.cpp
    src/core/Random.cpp
    src/core/RichText.cpp
    src/core/Simulation.cpp
    src/core/TextFormat.cpp
    src/core/TextRender.cpp
    src/world/Faction.cpp
    src/world/MapDefinition.cpp
    src/world/Map.cpp
    src/world/MapGenerator.cpp
    src/world/RiverGenerator.cpp
    src/world/tiling/CityIconFitter.cpp
    src/world/tiling/Tiling.cpp
    src/sim/Buff.cpp
    src/sim/SpatialHash.cpp
    src/sim/ai/BuildingPlacement.cpp
    src/sim/ai/ProductionAI.cpp
    src/sim/systems/BuildingSystem.cpp
    src/sim/systems/CapitalSystem.cpp
    src/sim/systems/CombatSystem.cpp
    src/sim/systems/DeathSystem.cpp
    src/sim/systems/EconomySystem.cpp
    src/sim/systems/CombatEffectSystem.cpp
    src/sim/systems/MovementSystem.cpp
    src/sim/systems/ProductionSystem.cpp
    src/sim/systems/ProjectileSystem.cpp
    src/sim/systems/SpawnSystem.cpp
    src/sim/systems/TechSystem.cpp
    src/sim/systems/UnitActionSystem.cpp)
target_include_directories(landwar_core PUBLIC src)
target_link_libraries(landwar_core PUBLIC
    nlohmann_json::nlohmann_json
    spdlog::spdlog
    EnTT::EnTT)
landwar_warnings(landwar_core)

# ---------------------------------------------------------------------------
# Developer map editor model (headless, reusable, no SDL/ImGui dependency).
# ---------------------------------------------------------------------------
add_library(landwar_editor STATIC
    src/editor/MapEditorModel.cpp
    src/editor/RiverTrunkSolver.cpp
    src/editor/ScenarioEditorModel.cpp)
target_include_directories(landwar_editor PUBLIC src)
target_link_libraries(landwar_editor PUBLIC landwar_core)
landwar_warnings(landwar_editor)

# ---------------------------------------------------------------------------
# 城市贴图缩放交互调整工具（半正/Laves 渲染调整；保存临时 JSON，
# 由 tools/apply_city_icon_fit_scales.py 写回 render.city.iconFitScale）
# ---------------------------------------------------------------------------
add_executable(city_icon_fit_tool tools/city_icon_fit_tool.cpp src/ui/ImGuiSetup.cpp)
target_include_directories(city_icon_fit_tool PRIVATE src)
target_link_libraries(city_icon_fit_tool PRIVATE
    landwar_core
    SDL2::SDL2
    SDL2_image::SDL2_image
    imgui)
landwar_warnings(city_icon_fit_tool)

# 沼泽生成参数实验（地形系统 §6）：复用生产生成器输出 CSV。
add_executable(swamp_calibration tools/swamp_calibration.cpp)
target_include_directories(swamp_calibration PRIVATE src)
target_link_libraries(swamp_calibration PRIVATE landwar_core)
landwar_warnings(swamp_calibration)

# 一次性地图格式迁移工具（v1/v2 → v3）；旧格式读取只存在于本工具。
add_executable(convert_landmap_v3 tools/convert_landmap_v3.cpp)
target_include_directories(convert_landmap_v3 PRIVATE src)
target_link_libraries(convert_landmap_v3 PRIVATE landwar_core)
landwar_warnings(convert_landmap_v3)

add_executable(map_editor
    tools/map_editor.cpp
    src/ui/ImGuiSetup.cpp
    src/ui/UiText.cpp)
target_include_directories(map_editor PRIVATE src)
target_link_libraries(map_editor PRIVATE
    landwar_editor
    landwar_render
    SDL2::SDL2
    SDL2_image::SDL2_image
    imgui)
landwar_warnings(map_editor)

# ---------------------------------------------------------------------------
# 存档/回放（无头 CLI + 快照序列化；EXE 与测试共用）
# ---------------------------------------------------------------------------
add_library(landwar_replay STATIC
    src/replay/Cli.cpp
    src/replay/Headless.cpp
    src/replay/Snapshot.cpp)
target_include_directories(landwar_replay PUBLIC src)
target_link_libraries(landwar_replay PUBLIC landwar_core)
landwar_warnings(landwar_replay)

# ---------------------------------------------------------------------------
# 输入层（Phase 8：仅 SDL 事件翻译，无渲染/模拟依赖 → 可独立单测）
# ---------------------------------------------------------------------------
add_library(landwar_input STATIC src/app/InputManager.cpp)
target_include_directories(landwar_input PUBLIC src)
target_link_libraries(landwar_input PUBLIC SDL2::SDL2 EnTT::EnTT)
landwar_warnings(landwar_input)

# ---------------------------------------------------------------------------
# 渲染层（P13 拆分：渲染器 .cpp 独立成库，EXE 与单元测试共用 →
# render/CityRenderer::compute 纯几何可单测，无需 SDL 渲染器）
# ---------------------------------------------------------------------------
add_library(landwar_render STATIC
    src/render/ArmyRenderer.cpp
    src/render/CityMarkerRenderer.cpp
    src/render/BuildingRenderer.cpp
    src/render/CityRenderer.cpp
    src/render/CombatEffectRenderer.cpp
    src/render/MapPreview.cpp
    src/render/MapRenderer.cpp
    src/render/ProjectileRenderer.cpp
    src/render/Renderer.cpp
    src/render/SpriteSheet.cpp
    src/render/TintCache.cpp
    src/render/TwoToneTintCache.cpp)
target_include_directories(landwar_render PUBLIC src)
target_link_libraries(landwar_render PUBLIC
    landwar_core
    SDL2::SDL2
    SDL2_image::SDL2_image)
landwar_warnings(landwar_render)

# ---------------------------------------------------------------------------
# 应用（窗口/渲染/UI；InputManager 已拆到 landwar_input，渲染器已拆到 landwar_render）
# ---------------------------------------------------------------------------
add_executable(landwar
    src/main.cpp
    src/app/Application.cpp
    src/ui/CampaignScreen.cpp
    src/ui/DebugPanel.cpp
    src/ui/ImGuiSetup.cpp
    src/ui/Menu.cpp
    src/ui/UiText.cpp
    src/ui/panels/LeaderboardPanel.cpp
    src/ui/panels/MessagePanel.cpp
    src/ui/panels/PanelManager.cpp
    src/ui/panels/StatsPanel.cpp
    src/ui/panels/TechPanel.cpp
    src/ui/panels/TechText.cpp)
target_include_directories(landwar PRIVATE src)
target_link_libraries(landwar PRIVATE
    landwar_core
    landwar_replay
    landwar_input
    landwar_render
    SDL2::SDL2
    SDL2_image::SDL2_image
    imgui)
landwar_warnings(landwar)

# ---------------------------------------------------------------------------
# 性能剖析工具（tools/perf_analysis.cpp，临时）：定位无头 tick 各阶段热点。
# 与项目同警告级别；仅依赖 landwar_core（纯逻辑，无 SDL）。
# ---------------------------------------------------------------------------
# 交互 QA 探针（建筑放置：SDL 事件序列 + ImGui 捕获，单测覆盖不到）。
# **不进默认构建**（EXCLUDE_FROM_ALL）：它要重复编译 Application 与其全部 UI 源文件，
# 日常 `cmake --build --preset release`（含编译landwar.bat）不该为此多花时间。
# 需要时显式构建：cmake --build --preset release --target landwar_qa_building
# 运行：SDL_VIDEODRIVER=dummy ./build-linux/landwar_qa_building（Windows 直接双击亦可）
add_executable(landwar_qa_building EXCLUDE_FROM_ALL
    tools/qa_building_click.cpp
    src/app/Application.cpp
    src/ui/CampaignScreen.cpp
    src/ui/DebugPanel.cpp
    src/ui/ImGuiSetup.cpp
    src/ui/Menu.cpp
    src/ui/UiText.cpp
    src/ui/panels/LeaderboardPanel.cpp
    src/ui/panels/MessagePanel.cpp
    src/ui/panels/PanelManager.cpp
    src/ui/panels/StatsPanel.cpp
    src/ui/panels/TechPanel.cpp
    src/ui/panels/TechText.cpp)
target_include_directories(landwar_qa_building PRIVATE src)
target_link_libraries(landwar_qa_building PRIVATE
    landwar_core
    landwar_replay
    landwar_input
    landwar_render
    SDL2::SDL2
    SDL2_image::SDL2_image
    imgui
    spdlog::spdlog)
landwar_warnings(landwar_qa_building)

add_executable(landwar_perf tools/perf_analysis.cpp)
target_include_directories(landwar_perf PRIVATE src)
target_link_libraries(landwar_perf PRIVATE landwar_core)
landwar_warnings(landwar_perf)




# ---------------------------------------------------------------------------
# 单元测试（gtest, MSYS2: mingw-w64-ucrt-x86_64-gtest）
# 2026-08：新增 test_baseline.cpp（确定性基线与 1000 tick 烟测）。
# ---------------------------------------------------------------------------
find_package(GTest REQUIRED)
add_executable(landwar_tests
    tests/TestUtil.h
    tests/test_army.cpp
    tests/test_baseline.cpp
    tests/test_baseline_report.cpp
    tests/test_building.cpp
    tests/test_building_render.cpp
    tests/test_buff.cpp
    tests/test_campaign.cpp
    tests/test_campaign_progress.cpp
    tests/test_camera.cpp
    tests/test_capital.cpp
    tests/test_city.cpp
    tests/test_city_icon_fitter.cpp
    tests/test_city_marker.cpp
    tests/test_city_render.cpp
    tests/test_config.cpp
    tests/test_economy.cpp
    tests/test_effect.cpp
    tests/test_events.cpp
    tests/test_faction.cpp
    tests/test_fixed_timestep.cpp
    tests/test_input.cpp
    tests/test_main.cpp
    tests/test_map.cpp
    tests/test_map_editor.cpp
    tests/test_map_preview_colors.cpp
    tests/test_mapgen.cpp
    tests/test_math.cpp
    tests/test_mountain_render.cpp
    tests/test_mountain.cpp
    tests/test_move_perf.cpp
    tests/test_options.cpp
    tests/test_panels.cpp
    tests/test_perf.cpp
    tests/test_player.cpp
    tests/test_projectile.cpp
    tests/test_river.cpp
    tests/test_river_render.cpp
    tests/test_river_trunk.cpp
    tests/test_rng.cpp
    tests/test_scenario_editor.cpp
    tests/test_sim.cpp
    tests/test_snapshot.cpp
    tests/test_stats.cpp
    tests/test_tech.cpp
    tests/test_terrain.cpp
    tests/test_terrain_render.cpp
    tests/test_text.cpp
    tests/test_tiling.cpp
    tests/test_tiling_table.cpp
    tests/test_tint.cpp)
target_include_directories(landwar_tests PRIVATE src)
target_link_libraries(landwar_tests PRIVATE
    landwar_editor
    landwar_core
    landwar_replay
    landwar_input
    landwar_render
    GTest::gtest
    GTest::gtest_main)
landwar_warnings(landwar_tests)
enable_testing()
add_test(NAME landwar_tests COMMAND landwar_tests)
set_tests_properties(landwar_tests PROPERTIES WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
