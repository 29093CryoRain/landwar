#define SDL_MAIN_HANDLED

#include <SDL.h>
#include <SDL_image.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/Config.h"
#include "core/Paths.h"
#include "editor/MapEditorModel.h"
#include "editor/ScenarioEditorModel.h"
#include "render/Camera.h"
#include "render/CityRenderer.h"
#include "render/MapRenderer.h"
#include "ui/FactionControls.h"
#include "ui/ImGuiSetup.h"
#include "world/Map.h"
#include "world/tiling/Tiling.h"

namespace {

constexpr int kWindowWidth = 1440;
constexpr int kWindowHeight = 900;
constexpr int kPanelWidth = 360;
constexpr double kGridLineMinCellPx = 32.0;
// "填充内容"取值：0 海 / 1 陆 / 2 山 / 3 沼泽 / 4 城市标记 / 5 河（边级数据，不走格笔刷）。
constexpr int kCityPaintChoice = 4;
constexpr int kRiverPaintChoice = 5;
// 单主干笔画"接下来要参与计算"的边的颜色（靛蓝）；已结算的正式河仍是黑色，两者重叠显示靛蓝。
constexpr SDL_Color kStrokeRiverColor = {23, 23, 97, 255};
// 长文本弹窗的最小宽度：不设的话 AlwaysAutoResize 会把 TextWrapped 压得又窄又高。
constexpr float kModalMinTextWidth = 460.0f;

enum class EditorMode {
    Map,
    Scenario,
};

enum class ScenarioTool {
    Territory,
    Capital,
    UnitPlacement,
    UnitSelection,
};

struct ScenarioInitialValueEdit {
    using Setter = void (lw::editor::ScenarioEditorModel::*)(int, std::optional<double>);

    Setter setter = nullptr;
    int factionId = 0;
    const char* label = nullptr;
    std::array<char, 128> text{};
};

std::string formatScenarioInitialValue(double value) {
    char text[64];
    const auto result = std::to_chars(text, text + sizeof(text), value,
                                      std::chars_format::general);
    return std::string(text, result.ptr);
}

const char* terrainLabel(lw::MapTerrain terrain) {
    switch (terrain) {
        case lw::MapTerrain::Sea: return "海";
        case lw::MapTerrain::Land: return "陆";
        case lw::MapTerrain::Mountain: return "山";
        case lw::MapTerrain::Swamp: return "沼泽";
    }
    return "海";
}

const char* tilingNameZh(lw::TilingType tiling) {
    switch (tiling) {
        case lw::TilingType::Square: return "正方形";
        case lw::TilingType::Hex: return "正六边形";
        case lw::TilingType::Tri: return "正三角形";
        case lw::TilingType::Arch33336: return "Arch 3.3.3.3.6";
        case lw::TilingType::Arch33434: return "Arch 3.3.4.3.4";
        case lw::TilingType::Arch3464: return "Arch 3.4.6.4";
        case lw::TilingType::Arch3636: return "Arch 3.6.3.6";
        case lw::TilingType::Arch31212: return "Arch 3.12.12";
        case lw::TilingType::Arch4612: return "Arch 4.6.12";
        case lw::TilingType::Arch488: return "Arch 4.8.8";
        case lw::TilingType::Laves3636: return "Laves 3.6.3.6";
        case lw::TilingType::Laves31212: return "Laves 3.12.12";
        case lw::TilingType::Laves4612: return "Laves 4.6.12";
        case lw::TilingType::Laves488: return "Laves 4.8.8";
        case lw::TilingType::Laves33434: return "Laves 3.3.4.3.4";
        case lw::TilingType::Laves33336: return "Laves 3.3.3.3.6";
        case lw::TilingType::Laves3464: return "Laves 3.4.6.4";
    }
    return "未知密铺";
}

bool isMapPointer(int x, int y) {
    return x >= kPanelWidth && x < kWindowWidth && y >= 0 && y < kWindowHeight &&
           !ImGui::GetIO().WantCaptureMouse;
}

int cityMarkCount(const lw::editor::MapEditorModel& model) {
    int count = 0;
    for (int index = 0; index < model.cellCount(); ++index)
        if (model.cityMarked(index)) ++count;
    return count;
}

const char* factionName(const lw::Config& config, int factionId) {
    if (factionId > 0 && factionId < static_cast<int>(config.factions.size()))
        return config.factions[static_cast<std::size_t>(factionId)].name.c_str();
    return "中立";
}

std::vector<std::array<int, 3>> scenarioColors(const lw::Config& config) {
    std::vector<std::array<int, 3>> colors(config.factions.size());
    if (!colors.empty()) colors[0] = config.factionTileColor(0);
    for (std::size_t id = 1; id < colors.size(); ++id)
        colors[id] = config.factionTileColor(static_cast<int>(id));
    return colors;
}

std::vector<std::array<int, 3>> terrainEditorColors(const lw::Config& config) {
    return {
        {0, 0, 0},                 // Sea 0: background only.
        config.factionTileColor(0),  // Land 1: same neutral gray as unassigned territory.
        {133, 116, 92},            // Mountain 2: separate terrain fill + mountain tint.
        {104, 133, 94},            // Swamp 3: separate swamp fill + wave tint.
        {232, 195, 64},            // City marker 4.
    };
}

std::vector<int> cityOwnerMap(const lw::Map& map,
                              const lw::ScenarioDefinition& scenario) {
    std::vector<int> owners(static_cast<std::size_t>(map.cellCount()), 0);
    for (const lw::ScenarioFaction& faction : scenario.factions)
        for (int cell : faction.cells)
            if (cell >= 0 && cell < map.cellCount())
                owners[static_cast<std::size_t>(cell)] = faction.id;
    std::vector<int> cityOwners(static_cast<std::size_t>(map.cityCount()), 0);
    for (int id = 0; id < map.cityCount(); ++id) {
        const lw::City& city = map.city(id);
        int owner = 0;
        for (int cell : map.cityCells(city)) {
            const int value = owners[static_cast<std::size_t>(cell)];
            if (value == 0) {
                owner = 0;
                break;
            }
            if (owner != 0 && owner != value) {
                owner = 0;
                break;
            }
            owner = value;
        }
        cityOwners[static_cast<std::size_t>(id)] = owner;
    }
    return cityOwners;
}

void drawFilledTriangle(SDL_Renderer* renderer, const SDL_FPoint& a, const SDL_FPoint& b,
                        const SDL_FPoint& c, const SDL_Color& color) {
    const SDL_Vertex vertices[3] = {
        {a, color, {0.0f, 0.0f}},
        {b, color, {0.0f, 0.0f}},
        {c, color, {0.0f, 0.0f}},
    };
    SDL_RenderGeometry(renderer, nullptr, vertices, 3, nullptr, 0);
}

void drawUnitMarker(SDL_Renderer* renderer, const lw::render::Camera& camera,
                    const lw::TilingGeom& geometry, const lw::ScenarioUnit& unit,
                    const lw::Config& config, bool selected) {
    double wx = 0.0;
    double wy = 0.0;
    geometry.cellCenter(unit.cell, wx, wy);
    const float x = static_cast<float>(camera.toScreenX(wx));
    const float y = static_cast<float>(camera.toScreenY(wy));
    const float radius =
        static_cast<float>(std::clamp(camera.cellPx() * 0.42, 5.0, 18.0));
    const double facing = unit.facingRad.value_or(0.0);
    const float dx = static_cast<float>(std::cos(facing) * radius * 1.35);
    const float dy = static_cast<float>(-std::sin(facing) * radius * 1.35);
    const float px = -dy * 0.58f;
    const float py = dx * 0.58f;
    const SDL_FPoint tip{x + dx, y + dy};
    const SDL_FPoint left{x + px, y + py};
    const SDL_FPoint right{x - px, y - py};
    const std::array<int, 3> rgb = config.factionSpawnArrowColor(unit.faction);
    const SDL_Color fill{static_cast<Uint8>(rgb[0]), static_cast<Uint8>(rgb[1]),
                         static_cast<Uint8>(rgb[2]), 255};
    drawFilledTriangle(renderer, tip, left, right, fill);
    SDL_SetRenderDrawColor(renderer, selected ? 255 : 245, selected ? 220 : 245,
                           selected ? 80 : 245, 255);
    SDL_RenderDrawLine(renderer, static_cast<int>(left.x), static_cast<int>(left.y),
                       static_cast<int>(tip.x), static_cast<int>(tip.y));
    SDL_RenderDrawLine(renderer, static_cast<int>(tip.x), static_cast<int>(tip.y),
                       static_cast<int>(right.x), static_cast<int>(right.y));
    if (selected) {
        const int ring = std::max(7, static_cast<int>(radius + 3.0f));
        for (int k = 0; k < 24; ++k) {
            const double a0 = static_cast<double>(k) * 6.283185307179586 / 24.0;
            const double a1 = static_cast<double>(k + 1) * 6.283185307179586 / 24.0;
            SDL_RenderDrawLine(renderer, static_cast<int>(x + std::cos(a0) * ring),
                               static_cast<int>(y + std::sin(a0) * ring),
                               static_cast<int>(x + std::cos(a1) * ring),
                               static_cast<int>(y + std::sin(a1) * ring));
        }
    }
}

void drawCapitalMarker(SDL_Renderer* renderer, const lw::render::Camera& camera,
                       const lw::City& city, bool missing) {
    const float x = static_cast<float>(camera.toScreenX(city.centerX()));
    const float y = static_cast<float>(camera.toScreenY(city.centerY()));
    const int radius = std::max(7, static_cast<int>(camera.cellPx() * 0.72));
    SDL_SetRenderDrawColor(renderer, missing ? 255 : 255, missing ? 105 : 225,
                           missing ? 80 : 90, 255);
    const int radius2 = radius / 2;
    SDL_RenderDrawLine(renderer, static_cast<int>(x) - radius, static_cast<int>(y),
                       static_cast<int>(x), static_cast<int>(y) - radius);
    SDL_RenderDrawLine(renderer, static_cast<int>(x), static_cast<int>(y) - radius,
                       static_cast<int>(x) + radius, static_cast<int>(y));
    SDL_RenderDrawLine(renderer, static_cast<int>(x) + radius, static_cast<int>(y),
                       static_cast<int>(x), static_cast<int>(y) + radius);
    SDL_RenderDrawLine(renderer, static_cast<int>(x), static_cast<int>(y) + radius,
                       static_cast<int>(x) - radius, static_cast<int>(y));
    SDL_RenderDrawLine(renderer, static_cast<int>(x) - radius2, static_cast<int>(y),
                       static_cast<int>(x) + radius2, static_cast<int>(y));
    SDL_RenderDrawLine(renderer, static_cast<int>(x), static_cast<int>(y) - radius2,
                       static_cast<int>(x), static_cast<int>(y) + radius2);
}

std::vector<int> brushCells(const lw::editor::MapEditorModel& model, int center, int size) {
    std::vector<int> result;
    if (center < 0 || center >= model.cellCount()) return result;
    if (size <= 1) return {center};
    const int radius = std::max(0, size - 1);
    std::vector<int> distance(static_cast<std::size_t>(model.cellCount()), -1);
    std::vector<int> queue{center};
    distance[static_cast<std::size_t>(center)] = 0;
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const int current = queue[head];
        const int currentDistance = distance[static_cast<std::size_t>(current)];
        result.push_back(current);
        if (currentDistance >= radius) continue;
        const int count = model.geometry().neighborCount(current);
        for (int k = 0; k < count; ++k) {
            const int next = model.geometry().neighbor(current, k);
            if (next < 0 || distance[static_cast<std::size_t>(next)] >= 0) continue;
            distance[static_cast<std::size_t>(next)] = currentDistance + 1;
            queue.push_back(next);
        }
    }
    return result;
}

}  // namespace

int main(int argc, char** argv) {
    lw::Config config = lw::Config::loadFromFile(lw::kDefaultConfigPath);
    lw::editor::MapEditorModel model;
    model.setCityConfig(config.city);
    lw::editor::ScenarioEditorModel scenarioModel;
    std::string error;
    const std::string inputPath = argc > 1
                                      ? argv[1]
                                      : (!config.map.file.empty() ? config.map.file
                                                                   : lw::kDefaultEditorMapPath);
    if (!model.loadFromFile(inputPath, &error)) {
        spdlog::warn("map_editor: {}", error);
        int cols = config.map.width;
        int rows = config.map.height;
        lw::chooseTableDomain(static_cast<int>(config.map.tilingType()), cols, rows, cols, rows);
        // 新建空白地图统一为全海：以前这里再覆盖成全陆地，于是"刚打开是方格全陆、一换密铺全海"，
        // 现在与切换密铺后的状态一致（configureCanonical 把格子重置为 MapEditorCell 默认的海）。
        if (!model.configureCanonical(config.map.tilingType(), cols, rows, &error)) {
            spdlog::critical("map_editor: cannot create map: {}", error);
            return 1;
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        spdlog::critical("SDL_Init failed: {}", SDL_GetError());
        return 1;
    }
    if ((IMG_Init(IMG_INIT_PNG) & IMG_INIT_PNG) == 0) {
        spdlog::critical("IMG_Init PNG failed: {}", IMG_GetError());
        SDL_Quit();
        return 1;
    }
    if (!lw::ensureDirExists(lw::kMapDataDir)) {
        spdlog::warn("map_editor: map directory '{}' is unavailable", lw::kMapDataDir);
    }
    if (!lw::ensureDirExists(lw::kScenarioDataDir)) {
        spdlog::warn("map_editor: scenario directory '{}' is unavailable",
                     lw::kScenarioDataDir);
    }
    SDL_Window* window = SDL_CreateWindow("领土战争地图编辑器", SDL_WINDOWPOS_CENTERED,
                                          SDL_WINDOWPOS_CENTERED, kWindowWidth, kWindowHeight,
                                          SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (!window) {
        spdlog::critical("SDL_CreateWindow failed: {}", SDL_GetError());
        IMG_Quit();
        SDL_Quit();
        return 1;
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer) {
        spdlog::critical("SDL_CreateRenderer failed: {}", SDL_GetError());
        SDL_DestroyWindow(window);
        IMG_Quit();
        SDL_Quit();
        return 1;
    }
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_RenderSetLogicalSize(renderer, kWindowWidth, kWindowHeight);
    if (!lw::ui::initImGui(window, renderer)) {
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        IMG_Quit();
        SDL_Quit();
        return 1;
    }

    {
        lw::math::ScreenTransform transform{24.0, kPanelWidth, model.geometry().worldHeight()};
        lw::render::Camera camera;
        camera.configure(transform, kWindowWidth, kWindowHeight, model.geometry().worldWidth(),
                         model.geometry().worldHeight(), kPanelWidth, 0,
                         kWindowWidth - kPanelWidth, kWindowHeight);
        lw::render::CityRenderer cityRenderer(renderer, camera);
        lw::Config editorConfig = config;
        if (!editorConfig.factions.empty()) {
            editorConfig.factions[0].color = {232, 216, 120};
            editorConfig.factions[0].secondary = {232, 216, 120};
        }
        // 编辑器已把城市格渲染成黄色地块，基建外廓细线是多余的 → 两种细线线宽置 0
        // （CityRenderer 对 thickness <= 0 直接跳过，见 render/CityRenderer.cpp drawHullSegs）。
        editorConfig.render.city.lineThickness = 0.0;
        editorConfig.render.capital.lineThickness = 0.0;
        cityRenderer.bake(editorConfig);
        lw::render::MapRenderer mapRenderer(renderer, camera, config.render.mountain,
                                            config.render.river, config.render.swamp,
                                            config.render.sea);
        const std::vector<std::array<int, 3>> editorColors =
            terrainEditorColors(config);
        mapRenderer.bake(editorColors);
        lw::Map previewMap;
        lw::render::CityRenderer::Frame cityFrame;
        bool cityFrameDirty = true;
        double cityFrameZoom = -1.0;
        double cityFramePanX = 0.0;
        double cityFramePanY = 0.0;
        bool previewDirty = true;
        bool quit = false;
        bool leftPainting = false;
        bool scenarioTerritoryStroke = false;
        bool rightPanning = false;
        int lastMouseX = 0;
        int lastMouseY = 0;
        int selectedTiling = static_cast<int>(model.tiling());
        int inputLength = model.cols() > 0 ? model.cols() : config.map.width;
        int inputWidth = model.rows() > 0 ? model.rows() : config.map.height;
        int paintChoice = static_cast<int>(lw::MapTerrain::Land);
        int brushMode = 0;
        int brushSize = 1;
        bool eraseCityMarks = false;
        // 河并入"填充内容"（2026-09-28 细节改进 ①）：paintChoice == kRiverPaintChoice 时鼠标编辑
        // 走河逻辑（边级 + "最近边"命中），不走格笔刷；eraseRiverMarks 在其中切换画/擦。
        bool eraseRiverMarks = false;
        // 单主干（2026-09-29 重做）：按下期间只采样实时画，松手时才结算成一条最长主干。
        bool singleTrunkRiver = false;
        bool savePopup = false;
        bool largeOperationPopup = false;
        bool disconnectedRiverPopup = false;  // 笔画图不连通：等用户选"再画一轮/按分量分别求"
        bool riverTimeoutPopup = false;       // 单主干限时 2s 超时，用了最远点对兜底
        bool rebindPopup = false;
        bool pendingScenarioSave = false;
        bool saveResult = false;
        std::string saveError;
        char savePath[512] = {};
        std::strncpy(savePath, lw::kDefaultEditorMapPath.c_str(), sizeof(savePath) - 1);
        char loadPath[512] = {};
        std::strncpy(loadPath, inputPath.c_str(), sizeof(loadPath) - 1);
        char scenarioPath[512] = {};
        const std::string defaultScenarioPath =
            std::string(lw::kScenarioDataDir) + "/edited.jsonc";
        std::strncpy(scenarioPath, defaultScenarioPath.c_str(), sizeof(scenarioPath) - 1);
        char scenarioMapPath[512] = {};
        std::strncpy(scenarioMapPath, inputPath.c_str(), sizeof(scenarioMapPath) - 1);

        EditorMode editorMode = EditorMode::Map;
        ScenarioTool scenarioTool = ScenarioTool::Territory;
        bool scenarioAvailable = false;
        bool scenarioBindingMismatch = false;
        bool scenarioEraseTerritory = false;
        int selectedScenarioFaction = 0;
        int selectedUnitType = static_cast<int>(lw::ArmyType::normal);
        int selectedScenarioUnit = -1;
        bool unitFacingEnabled = false;
        float unitFacingRad = 0.0f;
        std::vector<char> territoryStrokeVisited;
        std::string scenarioError;
        lw::ui::AddFactionPickerState scenarioFactionPicker;
        ScenarioInitialValueEdit initialValueEdit;
        int initialValueErrorFaction = 0;
        ScenarioInitialValueEdit::Setter initialValueErrorSetter = nullptr;
        std::string initialValueError;

        // 弹窗打开时 ImGui 只把"悬停在弹窗上"算作 WantCaptureMouse，点在弹窗外的地图上会漏到
        // 编辑逻辑里；单主干的两个弹窗未答复前必须完全挡住地图编辑。
        const auto modalInputBlocked = [&]() {
            return disconnectedRiverPopup || riverTimeoutPopup;
        };
        const auto mapPointer = [&](int x, int y) {
            return !modalInputBlocked() && isMapPointer(x, y);
        };
        // 弹窗统一屏幕居中（ImGui 默认会把 popup 顶到最上面），并给长文本一个换行宽度下限。
        const auto beginCenteredModal = [](const char* name, float minTextWidth) {
            const ImVec2 center = ImGui::GetMainViewport()->GetCenter();
            ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
            if (minTextWidth > 0.0f)
                ImGui::SetNextWindowSizeConstraints(ImVec2(minTextWidth, 0.0f),
                                                    ImVec2(FLT_MAX, FLT_MAX));
            return ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_AlwaysAutoResize);
        };

        const auto resetCameraForModel = [&]() {
            const lw::TilingGeom scenarioGeometry{
                scenarioModel.mapDefinition().tiling, scenarioModel.mapDefinition().cols,
                scenarioModel.mapDefinition().rows};
            const lw::TilingGeom& geometry =
                editorMode == EditorMode::Map ? model.geometry() : scenarioGeometry;
            transform.mapHeight = geometry.worldHeight();
            camera.configure(transform, kWindowWidth, kWindowHeight, geometry.worldWidth(),
                             geometry.worldHeight(),
                             kPanelWidth, 0, kWindowWidth - kPanelWidth, kWindowHeight);
            camera.reset();
            selectedTiling = static_cast<int>(model.tiling());
            previewDirty = true;
            cityFrameDirty = true;
        };
        const auto snapDimension = [](int value, int multiple) {
            const int step = std::max(1, multiple);
            value = std::clamp(value, 32, 200);
            int snapped = ((value + step / 2) / step) * step;
            if (snapped < 32) snapped = ((32 + step - 1) / step) * step;
            if (snapped > 200) snapped = (200 / step) * step;
            return std::max(step, snapped);
        };
        const auto configureFromInputDimensions = [&]() {
            int ra = 1, rb = 1;
            const bool restricted = lw::tableInputRestriction(selectedTiling, ra, rb);
            if (restricted) {
                inputLength = snapDimension(inputLength, ra);
                inputWidth = snapDimension(inputWidth, rb);
            } else {
                inputLength = std::clamp(inputLength, 32, 200);
                inputWidth = std::clamp(inputWidth, 32, 200);
            }
            int canonicalCols = inputLength;
            int canonicalRows = inputWidth;
            lw::chooseTableDomain(selectedTiling, inputLength, inputWidth, canonicalCols,
                                  canonicalRows);
            if (model.tiling() == static_cast<lw::TilingType>(selectedTiling)
                && model.cols() == canonicalCols && model.rows() == canonicalRows)
                return;
            std::string configureError;
            if (!model.configureCanonical(static_cast<lw::TilingType>(selectedTiling),
                                          canonicalCols, canonicalRows, &configureError)) {
                spdlog::error("map_editor: {}", configureError);
                return;
            }
            resetCameraForModel();
        };
        std::string loadError;
        const auto load = [&]() {
            if (editorMode != EditorMode::Map) return;
            loadError.clear();
            std::string error;
            if (!model.loadFromFile(loadPath, &error)) {
                loadError = error;
                return;
            }
            inputLength = model.cols();
            inputWidth = model.rows();
            saveError.clear();
            resetCameraForModel();
        };
        const auto commitScenarioInitialValueEdit = [&]() {
            if (!initialValueEdit.setter) return;
            const ScenarioInitialValueEdit edit = initialValueEdit;
            initialValueEdit = {};

            const char* begin = edit.text.data();
            const char* end = begin + std::strlen(begin);
            std::optional<double> value;
            if (begin != end) {
                double parsed = 0.0;
                const auto result = std::from_chars(begin, end, parsed);
                if (result.ec != std::errc{} || result.ptr != end
                    || !std::isfinite(parsed) || parsed < 0.0) {
                    initialValueErrorFaction = edit.factionId;
                    initialValueErrorSetter = edit.setter;
                    initialValueError = std::string(edit.label) + "应为有限的非负数字。";
                    return;
                }
                value = parsed;
            }
            (scenarioModel.*edit.setter)(edit.factionId, value);
        };
        const auto showsTerrainPreview = [&]() {
            return editorMode == EditorMode::Map || !scenarioAvailable;
        };
        const auto refreshPresentation = [&]() {
            editorConfig = config;
            if (showsTerrainPreview()) {
                if (!editorConfig.factions.empty()) {
                    editorConfig.factions[0].color = {232, 216, 120};
                    editorConfig.factions[0].secondary = {232, 216, 120};
                }
                editorConfig.render.city.lineThickness = 0.0;
                editorConfig.render.capital.lineThickness = 0.0;
                mapRenderer.bake(terrainEditorColors(config));
            } else {
                mapRenderer.bake(scenarioColors(config));
            }
            cityRenderer.bake(editorConfig);
        };
        const auto createScenario = [&]() {
            commitScenarioInitialValueEdit();
            scenarioError.clear();
            if (!scenarioModel.createFromMap(scenarioMapPath, config, &scenarioError)) return;
            initialValueError.clear();
            scenarioAvailable = true;
            scenarioBindingMismatch = false;
            selectedScenarioFaction = 0;
            selectedScenarioUnit = -1;
            editorMode = EditorMode::Scenario;
            refreshPresentation();
            resetCameraForModel();
            previewDirty = true;
        };
        const auto openScenario = [&]() {
            commitScenarioInitialValueEdit();
            scenarioError.clear();
            if (!scenarioModel.load(scenarioPath, config, &scenarioError)) return;
            initialValueError.clear();
            scenarioAvailable = true;
            scenarioBindingMismatch = scenarioModel.fingerprintMismatch();
            const std::string resolvedMapPath =
                (std::filesystem::path(lw::kMapDataDir)
                 / scenarioModel.scenario().mapPath)
                    .generic_string();
            std::strncpy(scenarioMapPath, resolvedMapPath.c_str(),
                         sizeof(scenarioMapPath) - 1);
            scenarioMapPath[sizeof(scenarioMapPath) - 1] = '\0';
            selectedScenarioFaction = scenarioModel.scenario().factions.empty()
                                          ? 0
                                          : scenarioModel.scenario().factions.front().id;
            selectedScenarioUnit = -1;
            editorMode = EditorMode::Scenario;
            refreshPresentation();
            resetCameraForModel();
            previewDirty = true;
        };
        const auto rebindScenario = [&]() {
            commitScenarioInitialValueEdit();
            scenarioError.clear();
            if (!scenarioAvailable
                || !scenarioModel.rebindMap(scenarioMapPath, config, &scenarioError))
                return false;
            refreshPresentation();
            resetCameraForModel();
            scenarioBindingMismatch = false;
            previewDirty = true;
            return true;
        };
        const auto updatePreview = [&]() {
            if (editorMode == EditorMode::Scenario && !scenarioAvailable) {
                previewDirty = false;
                cityFrameDirty = true;
                return;
            }
            const lw::MapDefinition definition =
                editorMode == EditorMode::Map ? model.toDefinition()
                                              : scenarioModel.scenario().mapDefinition;
            previewMap.configureCanonical(definition.tiling, definition.cols, definition.rows);
            previewMap.setCityConfig(config.city);
            std::string previewError;
            if (!previewMap.loadFromDefinition(definition, &previewError))
                spdlog::warn("map_editor preview: {}", previewError);
            if (editorMode == EditorMode::Map) {
                for (int index = 0; index < previewMap.cellCount(); ++index) {
                    auto& cell = previewMap.atIndex(index);
                    cell.terrain = model.terrainAt(index);
                    cell.belongi = static_cast<int>(cell.terrain);
                    if (model.cityMarked(index)) cell.belongi = 4;
                }
                mapRenderer.bake(terrainEditorColors(config));
            } else {
                for (int index = 0; index < previewMap.cellCount(); ++index)
                    previewMap.atIndex(index).belongi = scenarioModel.ownerAt(index);
                const std::vector<int> cityOwners =
                    cityOwnerMap(previewMap, scenarioModel.scenario());
                for (int id = 0; id < previewMap.cityCount(); ++id)
                    previewMap.city(id).ownerId =
                        cityOwners[static_cast<std::size_t>(id)];
                mapRenderer.bake(scenarioColors(config));
            }
            previewDirty = false;
            cityFrameDirty = true;
            mapRenderer.invalidateWaveCache();
        };
        const auto syncPreviewCell = [&](int index) {
            if (editorMode != EditorMode::Map) return false;
            if (previewMap.cellCount() != model.cellCount() || index < 0
                || index >= previewMap.cellCount())
                return false;
            auto& cell = previewMap.atIndex(index);
            cell.terrain = model.terrainAt(index);
            cell.belongi = static_cast<int>(cell.terrain);
            if (model.cityMarked(index)) cell.belongi = 4;
            mapRenderer.invalidateWaveCache();
            return true;
        };
        const auto editMapAt = [&](int x, int y) {
            if (editorMode != EditorMode::Map) return;
            if (!mapPointer(x, y)) return;
            const double worldX = camera.toWorldX(x);
            const double worldY = camera.toWorldY(y);
            const int index = model.geometry().worldToCell(worldX, worldY);
            if (index < 0) return;
            if (paintChoice == kRiverPaintChoice) {
                // 河：先取鼠标落点唯一一条边、再判合法（不合法就丢弃，不退到更远的边）。
                // 勾选"单主干"时只采样（实时画上），松手时才结算成一条主干。
                const int changed =
                    eraseRiverMarks
                        ? model.eraseRiverNearest(index, worldX, worldY)
                        : (singleTrunkRiver
                               ? model.paintRiverSample(index, worldX, worldY)
                               : model.paintRiverNearest(index, worldX, worldY));
                if (changed > 0) previewDirty = true;
                return;
            }
            const bool cityEdit = paintChoice == kCityPaintChoice;
            const std::vector<int> affected = brushMode == 0 && !cityEdit
                                                  ? brushCells(model, index, brushSize)
                                                  : std::vector<int>{};
            const bool removesCity = !cityEdit && brushMode == 0 && std::any_of(
                affected.begin(), affected.end(),
                [&](int cell) { return model.cityMarked(cell); });
            bool changed = false;
            if (cityEdit) {
                if (brushMode == 1) {
                    changed = model.floodFillCityMarks(index, !eraseCityMarks);
                } else {
                    for (const int cell : brushCells(model, index, brushSize))
                        if (model.setCityMark(cell, !eraseCityMarks)) changed = true;
                }
            } else {
                if (brushMode == 1) {
                    changed = model.floodFillTerrain(
                        index, static_cast<lw::MapTerrain>(paintChoice));
                } else {
                    for (const int cell : affected)
                        if (model.paintCell(cell, static_cast<lw::MapTerrain>(paintChoice)))
                            changed = true;
                }
            }
            if (changed > 0) {
                const bool fullPreview = cityEdit || removesCity || brushMode == 1;
                if (fullPreview) {
                    previewDirty = true;
                } else {
                    for (const int cell : affected)
                        if (!syncPreviewCell(cell)) previewDirty = true;
                }
                if (model.lastCityMarkIncrease() > 30) largeOperationPopup = true;
            }
        };
        const auto scenarioCellAt = [&](int x, int y) {
            if (editorMode != EditorMode::Scenario || !scenarioAvailable
                || !mapPointer(x, y))
                return -1;
            return previewMap.geom().worldToCell(camera.toWorldX(x), camera.toWorldY(y));
        };
        const auto editScenarioAt = [&](int x, int y) {
            scenarioError.clear();
            const int cell = scenarioCellAt(x, y);
            if (cell < 0 || selectedScenarioFaction <= 0) return;
            if (scenarioTool == ScenarioTool::Territory) {
                if (cell >= static_cast<int>(territoryStrokeVisited.size())
                    || territoryStrokeVisited[static_cast<std::size_t>(cell)])
                    return;
                territoryStrokeVisited[static_cast<std::size_t>(cell)] = 1;
                const bool changed =
                    scenarioEraseTerritory
                        ? scenarioModel.eraseTerritory(cell)
                        : scenarioModel.paintTerritory(selectedScenarioFaction, cell,
                                                       &scenarioError);
                if (changed) previewDirty = true;
                return;
            }
            if (scenarioTool == ScenarioTool::Capital) {
                if (scenarioModel.setCapital(selectedScenarioFaction, cell, &scenarioError)) {
                    previewDirty = true;
                }
                return;
            }
            if (scenarioTool == ScenarioTool::UnitSelection) {
                selectedScenarioUnit = -1;
                for (int index = static_cast<int>(scenarioModel.scenario().units.size()) - 1;
                     index >= 0; --index) {
                    if (scenarioModel.scenario().units[static_cast<std::size_t>(index)].cell
                        == cell) {
                        selectedScenarioUnit = index;
                        break;
                    }
                }
                return;
            }
            const int newIndex =
                static_cast<int>(scenarioModel.scenario().units.size());
            if (scenarioModel.addUnit(
                    selectedScenarioFaction, selectedUnitType, cell,
                    unitFacingEnabled
                        ? std::optional<double>(static_cast<double>(unitFacingRad))
                        : std::nullopt,
                    &scenarioError)) {
                selectedScenarioUnit = newIndex;
                previewDirty = true;
            }
        };
        const auto save = [&]() {
            if (editorMode != EditorMode::Map) return;
            saveError.clear();
            saveResult = model.saveToFile(savePath, &saveError);
            if (!saveResult) spdlog::error("map_editor save: {}", saveError);
            savePopup = false;
            ImGui::CloseCurrentPopup();
        };
        const auto saveScenario = [&]() {
            commitScenarioInitialValueEdit();
            scenarioError.clear();
            if (!scenarioAvailable) return;
            if (!scenarioModel.save(scenarioPath, config, &scenarioError)) {
                if (scenarioModel.requiresMapRebind()) {
                    pendingScenarioSave = true;
                    rebindPopup = true;
                }
                return;
            }
            pendingScenarioSave = false;
        };

        while (!quit) {
            SDL_Event event;
            while (SDL_PollEvent(&event)) {
                lw::ui::processImGuiEvent(event);
                if (event.type == SDL_QUIT) quit = true;
                if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_z &&
                    (event.key.keysym.mod & KMOD_CTRL) && !ImGui::GetIO().WantCaptureKeyboard) {
                    if (editorMode == EditorMode::Map) {
                        if (model.undo()) previewDirty = true;
                    } else if (scenarioModel.undo()) {
                        previewDirty = true;
                        selectedScenarioUnit = std::min(
                            selectedScenarioUnit,
                            static_cast<int>(scenarioModel.scenario().units.size()) - 1);
                    }
                }
                if (event.type == SDL_MOUSEBUTTONDOWN) {
                    if (event.button.button == SDL_BUTTON_LEFT) {
                        leftPainting = mapPointer(event.button.x, event.button.y);
                        if (leftPainting) {
                            if (editorMode == EditorMode::Map) {
                                model.beginBatch();
                                model.beginRiverStroke();  // 单主干：开始/继续一轮采样
                                editMapAt(event.button.x, event.button.y);
                            } else if (scenarioAvailable) {
                                commitScenarioInitialValueEdit();
                                scenarioTerritoryStroke =
                                    scenarioTool == ScenarioTool::Territory;
                                if (scenarioTerritoryStroke) {
                                    scenarioModel.beginBatch();
                                    territoryStrokeVisited.assign(
                                        static_cast<std::size_t>(scenarioModel.cellCount()),
                                        0);
                                }
                                editScenarioAt(event.button.x, event.button.y);
                            }
                        }
                    } else if (event.button.button == SDL_BUTTON_RIGHT &&
                               mapPointer(event.button.x, event.button.y)) {
                        rightPanning = true;
                        lastMouseX = event.button.x;
                        lastMouseY = event.button.y;
                    }
                } else if (event.type == SDL_MOUSEBUTTONUP) {
                    if (event.button.button == SDL_BUTTON_LEFT) {
                        if (leftPainting && editorMode == EditorMode::Map) {
                            // 单主干：松手才结算。必须在 endBatch() 之前，让"删枝"和本次笔画
                            // 同属一次撤销。不连通 → 弹窗让用户选；超时 → 弹窗告知。
                            const lw::editor::MapEditorModel::RiverStrokeOutcome outcome =
                                model.finishRiverStroke();
                            if (outcome.removed > 0) previewDirty = true;
                            if (outcome.status ==
                                lw::editor::MapEditorModel::RiverStrokeStatus::Disconnected)
                                disconnectedRiverPopup = true;
                            if (outcome.timedOut) riverTimeoutPopup = true;
                        }
                        if (leftPainting && editorMode == EditorMode::Map
                            && model.endBatch()) {
                            previewDirty = true;
                            if (model.lastCityMarkIncrease() > 30) largeOperationPopup = true;
                        }
                        if (leftPainting && scenarioTerritoryStroke
                            && editorMode == EditorMode::Scenario
                            && scenarioModel.endBatch()) {
                            previewDirty = true;
                        }
                        scenarioTerritoryStroke = false;
                        territoryStrokeVisited.clear();
                        leftPainting = false;
                    }
                    if (event.button.button == SDL_BUTTON_RIGHT) rightPanning = false;
                } else if (event.type == SDL_MOUSEMOTION) {
                    if (rightPanning) {
                        camera.pan(event.motion.x - lastMouseX, event.motion.y - lastMouseY);
                        cityFrameDirty = true;
                        lastMouseX = event.motion.x;
                        lastMouseY = event.motion.y;
                    } else if (leftPainting) {
                        if (editorMode == EditorMode::Map)
                            editMapAt(event.motion.x, event.motion.y);
                        else
                            editScenarioAt(event.motion.x, event.motion.y);
                    }
                } else if (event.type == SDL_MOUSEWHEEL && !modalInputBlocked() &&
                           !ImGui::GetIO().WantCaptureMouse) {
                    int mouseX = 0, mouseY = 0;
                    SDL_GetMouseState(&mouseX, &mouseY);
                    camera.zoomAt(mouseX, mouseY, std::pow(1.12, event.wheel.y));
                    cityFrameDirty = true;
                }
            }

            if (previewDirty) updatePreview();
            if (cityFrameDirty || cityFrameZoom != camera.zoom() || cityFramePanX != camera.panX()
                || cityFramePanY != camera.panY()) {
                cityFrame = cityRenderer.compute(previewMap, editorConfig.render);
                cityFrameDirty = false;
                cityFrameZoom = camera.zoom();
                cityFramePanX = camera.panX();
                cityFramePanY = camera.panY();
            }
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            const std::vector<std::array<int, 3>> activeColors =
                showsTerrainPreview() ? editorColors : scenarioColors(config);
            mapRenderer.draw(previewMap, activeColors);
            // 细节改进 ③：格线不再压在有河的格边上（drawGrid 内部跳过），故格线后画。
            if (camera.cellPx() >= kGridLineMinCellPx) mapRenderer.drawGrid(previewMap);
            // 单主干：本次采样到的边（含被重新描到的旧河）用靛蓝重画——它们接下来会参与主干
            // 计算；已结算的正式河仍是黑色，两者重叠时显示靛蓝。
            if (!model.riverStrokeEdges().empty())
                mapRenderer.drawRiverOverlay(previewMap, model.riverStrokeEdges(),
                                             kStrokeRiverColor);
            cityRenderer.drawFrame(cityFrame, editorConfig.render);
            if (editorMode == EditorMode::Scenario && scenarioAvailable) {
                const auto& units = scenarioModel.scenario().units;
                for (int index = 0; index < static_cast<int>(units.size()); ++index)
                    if (units[static_cast<std::size_t>(index)].cell >= 0
                        && units[static_cast<std::size_t>(index)].cell
                               < previewMap.cellCount())
                        drawUnitMarker(renderer, camera, previewMap.geom(),
                                       units[static_cast<std::size_t>(index)], config,
                                       index == selectedScenarioUnit);
                for (const lw::ScenarioFaction& faction :
                     scenarioModel.scenario().factions) {
                    const auto city = std::find_if(
                        previewMap.cities().begin(), previewMap.cities().end(),
                        [&](const lw::City& value) {
                            return value.baseIndex == faction.capitalAnchor;
                        });
                    if (city != previewMap.cities().end())
                        drawCapitalMarker(renderer, camera, *city, false);
                }
            }

            lw::ui::beginImGuiFrame();
            ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(static_cast<float>(kPanelWidth),
                                            static_cast<float>(kWindowHeight)), ImGuiCond_Always);
            ImGui::Begin("地图编辑器###map-editor", nullptr,
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoCollapse);
            ImGui::TextUnformatted("地图编辑器");
            ImGui::Separator();
            int modeChoice = editorMode == EditorMode::Map ? 0 : 1;
            ImGui::TextUnformatted("编辑模式");
            ImGui::RadioButton("地形地图", &modeChoice, 0);
            ImGui::SameLine();
            ImGui::RadioButton("初始局势", &modeChoice, 1);
            if (modeChoice != (editorMode == EditorMode::Map ? 0 : 1)) {
                commitScenarioInitialValueEdit();
                editorMode = modeChoice == 0 ? EditorMode::Map : EditorMode::Scenario;
                refreshPresentation();
                if (editorMode == EditorMode::Map || scenarioAvailable)
                    resetCameraForModel();
                previewDirty = true;
            }
            if (editorMode == EditorMode::Map) {
            ImGui::TextUnformatted("密铺模式");
            if (ImGui::BeginCombo("##tiling", tilingNameZh(model.tiling()))) {
                for (int value = 0; value < lw::kTilingTypeCount; ++value) {
                    const bool selected = value == selectedTiling;
                    if (ImGui::Selectable(tilingNameZh(static_cast<lw::TilingType>(value)), selected)) {
                        selectedTiling = value;
                        configureFromInputDimensions();
                    }
                    if (selected) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            int ra = 1, rb = 1;
            const bool restricted = lw::tableInputRestriction(selectedTiling, ra, rb);
            ImGui::SetNextItemWidth(110.0f);
            const bool lengthChanged = ImGui::InputInt("长", &inputLength, restricted ? ra : 1, 8);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110.0f);
            const bool widthChanged = ImGui::InputInt("宽", &inputWidth, restricted ? rb : 1, 8);
            if (lengthChanged || widthChanged) configureFromInputDimensions();
            ImGui::Text("周期域：%d × %d", model.cols(), model.rows());
            ImGui::Separator();
            ImGui::TextUnformatted("填充内容");
            for (int value = 0; value <= kRiverPaintChoice; ++value) {
                if (value > 0) ImGui::SameLine();
                const char* label = value < 4   ? terrainLabel(static_cast<lw::MapTerrain>(value))
                                    : value == kCityPaintChoice ? "城"
                                                                : "河";
                ImGui::RadioButton(label, &paintChoice, value);
            }
            if (paintChoice == kCityPaintChoice)
                ImGui::Checkbox("擦除城市标记", &eraseCityMarks);
            const bool riverPaint = paintChoice == kRiverPaintChoice;
            if (riverPaint) {
                ImGui::Checkbox("擦除河流", &eraseRiverMarks);
                ImGui::BeginDisabled(eraseRiverMarks);
                ImGui::Checkbox("单主干（松手后取最长路径）", &singleTrunkRiver);
                ImGui::EndDisabled();
                ImGui::TextUnformatted("提示：点击/拖拽选最近的边；河边两侧必须都是陆地。");
            }
            // 离开"单主干画河"就作废待合并笔迹（已画上的边保留）。其它编辑操作由模型自行作废。
            if (!(riverPaint && singleTrunkRiver && !eraseRiverMarks)) model.discardRiverStroke();
            ImGui::TextUnformatted("画笔（河不使用画笔）");
            ImGui::BeginDisabled(riverPaint);
            ImGui::RadioButton("单点笔刷", &brushMode, 0);
            ImGui::SameLine();
            ImGui::RadioButton("填充笔刷", &brushMode, 1);
            ImGui::EndDisabled();
            ImGui::BeginDisabled(riverPaint || brushMode == 1);
            ImGui::SetNextItemWidth(125.0f);
            ImGui::SliderInt("笔刷大小", &brushSize, 1, 12);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(55.0f);
            ImGui::InputInt("##brush-size-input", &brushSize, 1, 2);
            brushSize = std::clamp(brushSize, 1, 12);
            ImGui::EndDisabled();
            if (ImGui::Button("撤销 (Ctrl+Z)")) {
                if (model.undo()) previewDirty = true;
            }
            ImGui::Separator();
            ImGui::Text("格子数：%d", model.cellCount());
            ImGui::Text("城市标记：%d", cityMarkCount(model));
            ImGui::Text("已分派城市：%d", static_cast<int>(model.resolvedCities().size()));
            if (model.hasUnresolvedMarks()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.2f, 1.0f));
                ImGui::Text("未分派城市格：%d", model.unresolvedMarkCount());
                ImGui::PopStyleColor();
            }
            if (model.hasMountainCoastViolations()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.2f, 1.0f));
                ImGui::Text("临海山地：%d", model.mountainCoastViolationCount());
                ImGui::PopStyleColor();
            }
            ImGui::Text("河段：%d", static_cast<int>(model.rivers().size()));
            ImGui::Separator();
            ImGui::InputText("读取路径", loadPath, sizeof(loadPath));
            if (ImGui::Button("读取地图")) load();
            if (!loadError.empty()) ImGui::TextWrapped("读取失败：%s", loadError.c_str());
            ImGui::Separator();
            ImGui::InputText("保存路径", savePath, sizeof(savePath));
            if (ImGui::Button("保存地图")) {
                savePopup = model.hasUnresolvedMarks() || model.hasMountainCoastViolations();
                if (!savePopup) save();
            }
            if (!saveError.empty()) ImGui::TextWrapped("保存失败：%s", saveError.c_str());
            } else {
                if (!ImGui::IsAnyItemActive()) commitScenarioInitialValueEdit();
                ImGui::TextWrapped("初始局势模式只编辑底图上的势力、城市归属、首都、经济和科技初值；底图地形保持只读。");
                ImGui::Separator();
                ImGui::InputText("底图路径", scenarioMapPath, sizeof(scenarioMapPath));
                if (ImGui::Button("从底图新建局势")) createScenario();
                if (ImGui::Button("确认重绑当前底图")) {
                    pendingScenarioSave = false;
                    rebindPopup = true;
                }
                if (!scenarioAvailable) {
                    ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.2f, 1.0f),
                                       "尚未打开或新建初始局势。");
                } else {
                    if (scenarioModel.faction(selectedScenarioFaction) == nullptr
                        && !scenarioModel.scenario().factions.empty()) {
                        selectedScenarioFaction =
                            scenarioModel.scenario().factions.front().id;
                    }
                    if (selectedScenarioUnit
                        >= static_cast<int>(scenarioModel.scenario().units.size())) {
                        selectedScenarioUnit =
                            static_cast<int>(scenarioModel.scenario().units.size()) - 1;
                    }
                    const lw::ScenarioDefinition& scenario = scenarioModel.scenario();
                    ImGui::Text("底图：%s", scenario.mapPath.c_str());
                    ImGui::Text("摘要：%s", scenario.mapFingerprint.c_str());
                    if (scenarioBindingMismatch)
                        ImGui::TextColored(
                            ImVec4(1.0f, 0.65f, 0.2f, 1.0f),
                            "底图摘要已变化。请检查旧索引后点击“确认重绑当前底图”。");
                    const auto& validationWarnings =
                        scenarioModel.validation().warnings;
                    if (!validationWarnings.empty()) {
                        ImGui::TextColored(
                            ImVec4(1.0f, 0.65f, 0.2f, 1.0f),
                            "校验问题：%d 项",
                            static_cast<int>(validationWarnings.size()));
                        ImGui::Indent();
                        for (const std::string& warning : validationWarnings)
                            ImGui::BulletText("%s", warning.c_str());
                        ImGui::Unindent();
                    } else if (!scenarioModel.sourceError().empty()) {
                        ImGui::TextWrapped("%s", scenarioModel.sourceError().c_str());
                    }
                    if (ImGui::Button("重新检查局势")) {
                        scenarioError.clear();
                        scenarioModel.review(config, &scenarioError);
                        scenarioBindingMismatch =
                            scenarioModel.fingerprintMismatch();
                    }

                    ImGui::Separator();
                    ImGui::TextUnformatted("参战势力");
                    std::vector<int> participantIds;
                    participantIds.reserve(scenario.factions.size());
                    for (const lw::ScenarioFaction& participant : scenario.factions)
                        participantIds.push_back(participant.id);
                    if (ImGui::Button("添加参战势力", ImVec2(-1.0f, 0.0f))) {
                        scenarioFactionPicker.error.clear();
                        ImGui::OpenPopup("添加参战势力##scenario-faction-picker");
                    }
                    lw::ui::AddFactionPickerResult pickedParticipant;
                    if (lw::ui::drawAddFactionPopup(
                            config, "添加参战势力##scenario-faction-picker",
                            participantIds, false, scenarioFactionPicker,
                            &pickedParticipant)) {
                        if (scenarioModel.addFaction(pickedParticipant.factionId)) {
                            selectedScenarioFaction = pickedParticipant.factionId;
                            selectedScenarioUnit = -1;
                            previewDirty = true;
                        } else {
                            scenarioError = "该势力无法加入当前局势";
                        }
                    }
                    int removeFactionId = 0;
                    for (const lw::ScenarioFaction& scenarioFaction : scenario.factions) {
                        const bool validFaction =
                            scenarioFaction.id > 0
                            && scenarioFaction.id < static_cast<int>(config.factions.size());
                        const std::array<int, 3> color =
                            validFaction
                                ? config.factions[static_cast<std::size_t>(
                                      scenarioFaction.id)]
                                      .color
                                : std::array<int, 3>{255, 80, 80};
                        ImGui::PushID(scenarioFaction.id);
                        ImGui::ColorButton(
                            "##faction-color",
                            ImVec4(color[0] / 255.0f, color[1] / 255.0f,
                                   color[2] / 255.0f, 1.0f),
                            ImGuiColorEditFlags_NoTooltip, ImVec2(16.0f, 16.0f));
                        ImGui::SameLine();
                        const bool selected =
                            selectedScenarioFaction == scenarioFaction.id;
                        const bool nameClicked =
                            validFaction
                                ? lw::ui::factionNameSelectable(
                                      config.factions[static_cast<std::size_t>(
                                          scenarioFaction.id)],
                                      selected, "##scenario-faction")
                                : ImGui::Selectable(
                                      ("ID " + std::to_string(scenarioFaction.id)).c_str(),
                                      selected);
                        if (nameClicked) {
                            selectedScenarioFaction = scenarioFaction.id;
                            selectedScenarioUnit = -1;
                        }
                        ImGui::SameLine();
                        if (scenarioFaction.capitalAnchor < 0)
                            ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.32f, 1.0f),
                                               "首都缺失");
                        else
                            ImGui::Text("首都 #%d", scenarioFaction.capitalAnchor);
                        ImGui::SameLine();
                        if (ImGui::SmallButton("移除")) removeFactionId = scenarioFaction.id;
                        ImGui::PopID();
                    }
                    if (removeFactionId > 0) {
                        commitScenarioInitialValueEdit();
                        scenarioModel.removeFaction(removeFactionId);
                        selectedScenarioFaction =
                            scenarioModel.scenario().factions.empty()
                                ? 0
                                : scenarioModel.scenario().factions.front().id;
                        selectedScenarioUnit = -1;
                        previewDirty = true;
                    }

                    if (lw::ScenarioFaction* active =
                            scenarioModel.faction(selectedScenarioFaction)) {
                        ImGui::Separator();
                        if (initialValueEdit.setter
                            && initialValueEdit.factionId != active->id)
                            commitScenarioInitialValueEdit();
                        ImGui::TextUnformatted(factionName(config, active->id));
                        ImGui::PushID(active->id);
                        const auto drawInitialValue = [&](const char* label,
                                                          double defaultValue,
                                                          std::optional<double> value,
                                                          ScenarioInitialValueEdit::Setter setter) {
                            const bool editing = initialValueEdit.setter == setter;
                            std::array<char, 128> text{};
                            if (editing) {
                                text = initialValueEdit.text;
                            } else if (value) {
                                const std::string formatted = formatScenarioInitialValue(*value);
                                std::copy(formatted.begin(), formatted.end(), text.begin());
                            }

                            const std::string hint = "默认 " + formatScenarioInitialValue(defaultValue);
                            ImGui::SetNextItemWidth(180.0f);
                            const bool submitted = ImGui::InputTextWithHint(
                                label, hint.c_str(), text.data(), text.size(),
                                ImGuiInputTextFlags_EnterReturnsTrue);
                            const bool inputActive = ImGui::IsItemActive();
                            if (!editing && (inputActive || submitted)) {
                                commitScenarioInitialValueEdit();
                                if (initialValueErrorFaction == active->id
                                    && initialValueErrorSetter == setter)
                                    initialValueError.clear();
                                initialValueEdit.setter = setter;
                                initialValueEdit.factionId = active->id;
                                initialValueEdit.label = label;
                            }
                            if (initialValueEdit.setter == setter) {
                                initialValueEdit.text = text;
                                if (submitted || !inputActive) commitScenarioInitialValueEdit();
                            }
                        };
                        drawInitialValue("初始资金", config.economy.initialEconomy, active->economy,
                                         &lw::editor::ScenarioEditorModel::setEconomy);
                        drawInitialValue("初始科技点", 0.0, active->techPoints,
                                         &lw::editor::ScenarioEditorModel::setTechPoints);
                        ImGui::PopID();
                        ImGui::TextWrapped("留空使用默认值。按回车或点到别处应用。");
                        if (initialValueErrorFaction == active->id && !initialValueError.empty())
                            ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.32f, 1.0f),
                                               "%s", initialValueError.c_str());
                        if (ImGui::CollapsingHeader("初始科技等级")) {
                            for (const lw::Config::Tech::TechDef& tech : config.tech.techs) {
                                const auto found = std::find_if(
                                    active->techLevels.begin(), active->techLevels.end(),
                                    [&](const auto& entry) {
                                        return entry.first == tech.id;
                                    });
                                int level =
                                    found == active->techLevels.end() ? 0 : found->second;
                                ImGui::PushID(tech.id.c_str());
                                ImGui::SetNextItemWidth(105.0f);
                                if (ImGui::BeginCombo("##level", std::to_string(level).c_str())) {
                                    for (int value = 0;
                                         value <= static_cast<int>(tech.levels.size());
                                         ++value) {
                                        const std::string label =
                                            value == 0 ? "未解锁" : "等级 " + std::to_string(value);
                                        if (ImGui::Selectable(label.c_str(), value == level))
                                            scenarioModel.setTechLevel(
                                                selectedScenarioFaction, tech.id, value);
                                    }
                                    ImGui::EndCombo();
                                }
                                ImGui::SameLine();
                                ImGui::TextUnformatted(tech.name.c_str());
                                ImGui::PopID();
                            }
                        }
                    }

                    ImGui::Separator();
                    ImGui::TextUnformatted("联盟");
                    std::vector<int> allianceParticipants;
                    allianceParticipants.reserve(scenario.factions.size());
                    for (const lw::ScenarioFaction& participant : scenario.factions)
                        allianceParticipants.push_back(participant.id);
                    lw::ui::drawAllianceEditor(
                        config, "scenario-alliances", allianceParticipants,
                        scenario.alliances,
                        [&](const std::vector<std::vector<int>>& groups) {
                            if (!scenarioModel.setAllianceGroups(groups)) return false;
                            previewDirty = true;
                            return true;
                        },
                        &scenarioError);

                    ImGui::Separator();
                    ImGui::TextUnformatted("编辑工具");
                    int tool = static_cast<int>(scenarioTool);
                    ImGui::RadioButton("领土", &tool,
                                       static_cast<int>(ScenarioTool::Territory));
                    ImGui::SameLine();
                    ImGui::RadioButton("首都", &tool,
                                       static_cast<int>(ScenarioTool::Capital));
                    ImGui::RadioButton("放置兵", &tool,
                                       static_cast<int>(ScenarioTool::UnitPlacement));
                    ImGui::SameLine();
                    ImGui::RadioButton("选择兵", &tool,
                                       static_cast<int>(ScenarioTool::UnitSelection));
                    scenarioTool = static_cast<ScenarioTool>(tool);
                    if (scenarioTool == ScenarioTool::Territory) {
                        ImGui::Checkbox("擦回中立", &scenarioEraseTerritory);
                        ImGui::TextUnformatted("左键拖刷；任意城市基建格会整城赋权，每次拖拽一次撤销。");
                    } else if (scenarioTool == ScenarioTool::Capital) {
                        ImGui::TextUnformatted("左键点选当前势力完整持有的城市。");
                    }
                    if (scenarioTool == ScenarioTool::UnitPlacement) {
                        if (ImGui::BeginCombo("兵种##scenario-unit-type",
                                              config.unitDisplayName(selectedUnitType)
                                                  .c_str())) {
                            for (int type = 0; type < lw::kArmyTypeCount; ++type) {
                                const std::string name = config.unitDisplayName(type);
                                if (ImGui::Selectable(name.c_str(), selectedUnitType == type))
                                    selectedUnitType = type;
                            }
                            ImGui::EndCombo();
                        }
                        ImGui::Checkbox("指定朝向", &unitFacingEnabled);
                        ImGui::BeginDisabled(!unitFacingEnabled);
                        ImGui::SetNextItemWidth(190.0f);
                        ImGui::SliderAngle("朝向", &unitFacingRad,
                                           -180.0f, 180.0f);
                        ImGui::EndDisabled();
                        ImGui::TextUnformatted("左键落格放置；未指定朝向时由开局专用随机子流生成。");
                    }
                    if (!scenario.units.empty()) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("初始兵列表");
                        for (int index = 0;
                             index < static_cast<int>(scenario.units.size()); ++index) {
                            const lw::ScenarioUnit& unit =
                                scenario.units[static_cast<std::size_t>(index)];
                            ImGui::PushID(index);
                            const std::string label =
                                std::to_string(index + 1) + ". "
                                + factionName(config, unit.faction) + " / "
                                + config.unitDisplayName(unit.type) + " @ "
                                + std::to_string(unit.cell);
                            if (ImGui::Selectable(label.c_str(),
                                                  index == selectedScenarioUnit)) {
                                selectedScenarioUnit = index;
                            }
                            ImGui::PopID();
                        }
                        if (selectedScenarioUnit >= 0
                            && selectedScenarioUnit
                                   < static_cast<int>(scenario.units.size())) {
                            lw::ScenarioUnit selected =
                                scenario.units[static_cast<std::size_t>(
                                    selectedScenarioUnit)];
                            bool exactFacing = selected.facingRad.has_value();
                            float facing =
                                static_cast<float>(selected.facingRad.value_or(0.0));
                            ImGui::Checkbox("选中兵指定朝向", &exactFacing);
                            ImGui::BeginDisabled(!exactFacing);
                            ImGui::SetNextItemWidth(190.0f);
                            ImGui::SliderAngle("选中兵朝向##selected-facing",
                                               &facing, -180.0f, 180.0f);
                            ImGui::EndDisabled();
                            if (ImGui::Button("应用兵属性")) {
                                scenarioModel.updateUnit(
                                    selectedScenarioUnit, selected.faction, selected.type,
                                    selected.cell,
                                    exactFacing
                                        ? std::optional<double>(static_cast<double>(facing))
                                                : std::nullopt,
                                    &scenarioError);
                            }
                            ImGui::SameLine();
                            if (ImGui::Button("删除选中兵")) {
                                scenarioModel.removeUnit(selectedScenarioUnit);
                                selectedScenarioUnit = std::min(
                                    selectedScenarioUnit,
                                    static_cast<int>(
                                        scenarioModel.scenario().units.size())
                                        - 1);
                                previewDirty = true;
                            }
                        }
                    }
                }
                if (!scenarioError.empty())
                    ImGui::TextWrapped("局势操作失败：%s", scenarioError.c_str());
                ImGui::Separator();
                ImGui::InputText("局势路径", scenarioPath, sizeof(scenarioPath));
                if (ImGui::Button("打开局势")) openScenario();
                ImGui::SameLine();
                if (ImGui::Button("保存局势")) saveScenario();
                ImGui::BeginDisabled(!scenarioAvailable);
                if (ImGui::Button("撤销局势操作 (Ctrl+Z)")) {
                    if (scenarioModel.undo()) {
                        previewDirty = true;
                        selectedScenarioUnit = std::min(
                            selectedScenarioUnit,
                            static_cast<int>(
                                scenarioModel.scenario().units.size())
                                - 1);
                    }
                }
                ImGui::EndDisabled();
            }
            ImGui::End();

            if (savePopup) ImGui::OpenPopup("确认保存");
            if (beginCenteredModal("确认保存", 0.0f)) {
                ImGui::TextUnformatted("保存当前地图？");
                if (model.hasUnresolvedMarks())
                    ImGui::TextWrapped("未分派城市格将保留为城格颜色，但不会生成城市记录。");
                if (model.hasMountainCoastViolations())
                    ImGui::TextWrapped("存在临海山地，请确认保存。");
                if (ImGui::Button("确定", ImVec2(120.0f, 0.0f))) save();
                ImGui::SameLine();
                if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                    savePopup = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            if (largeOperationPopup) ImGui::OpenPopup("确认大范围城市操作");
            if (beginCenteredModal("确认大范围城市操作", 0.0f)) {
                ImGui::TextUnformatted("本次操作增加了超过 30 个城市格。");
                if (ImGui::Button("确定操作", ImVec2(120.0f, 0.0f))) {
                    largeOperationPopup = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("取消操作", ImVec2(120.0f, 0.0f))) {
                    if (model.undo()) previewDirty = true;
                    largeOperationPopup = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            // 单主干：笔画图不连通 → 先不结算。选"再画一轮"保留已画的边，下一轮合并计算；
            // 选"按分量分别求"立即在每个连通分量内各取一条主干。
            if (disconnectedRiverPopup) ImGui::OpenPopup("单主干：笔画不连通");
            if (beginCenteredModal("单主干：笔画不连通", kModalMinTextWidth)) {
                ImGui::TextUnformatted("本次笔画由多个互不相连的部分组成。");
                ImGui::TextWrapped(
                    "「再画一轮」：保留已画的边，再画一轮后两轮合并计算。"
                    "「按分量分别求」：立即在每个连通分量内各取一条主干。");
                if (ImGui::Button("再画一轮", ImVec2(120.0f, 0.0f))) {
                    model.continueRiverStroke();
                    disconnectedRiverPopup = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("按分量分别求", ImVec2(120.0f, 0.0f))) {
                    const lw::editor::MapEditorModel::RiverStrokeOutcome outcome =
                        model.resolveRiverStrokePerComponent();
                    if (outcome.removed > 0) previewDirty = true;
                    if (outcome.timedOut) riverTimeoutPopup = true;
                    disconnectedRiverPopup = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            // 单主干：2s 限时内没算出最长简单路径 → 已改用多项式兜底路径。
            if (riverTimeoutPopup && !disconnectedRiverPopup) ImGui::OpenPopup("单主干：计算超时");
            if (beginCenteredModal("单主干：计算超时", kModalMinTextWidth)) {
                ImGui::TextWrapped("2 秒内没算出最长简单路径，已改用较快的兜底路径作为本次主干。");
                if (ImGui::Button("确定", ImVec2(120.0f, 0.0f))) {
                    riverTimeoutPopup = false;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndPopup();
            }
            if (rebindPopup) ImGui::OpenPopup("确认底图绑定");
            if (beginCenteredModal("确认底图绑定", kModalMinTextWidth)) {
                ImGui::TextWrapped(
                    "底图内容与局势保存时记录的摘要不同。旧势力格、城市和兵的下标不会自动重映射。"
                    "请先在地图上核对显示，再确认使用当前底图。");
                if (ImGui::Button("确认绑定", ImVec2(140.0f, 0.0f))) {
                    if (rebindScenario()) {
                        rebindPopup = false;
                        if (pendingScenarioSave) saveScenario();
                        ImGui::CloseCurrentPopup();
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("取消", ImVec2(120.0f, 0.0f))) {
                    pendingScenarioSave = false;
                    rebindPopup = false;
                    ImGui::CloseCurrentPopup();
                }
                if (!scenarioError.empty())
                    ImGui::TextWrapped("%s", scenarioError.c_str());
                ImGui::EndPopup();
            }
            lw::ui::renderImGui(renderer);
            SDL_RenderPresent(renderer);
        }
    }

    lw::ui::shutdownImGui();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    IMG_Quit();
    SDL_Quit();
    return 0;
}
