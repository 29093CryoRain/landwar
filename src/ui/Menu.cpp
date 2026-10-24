// Menu.cpp — 主菜单 + 二级「选择地图」界面（开发计划 P1/P6）。
#include "ui/Menu.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>

#ifdef _WIN32
#include <windows.h>  // FindFirstFileA（枚举地图文件；避免 std::filesystem——MSYS2 运行时
                      // libstdc++-6.dll 不导出其符号，会导致 STATUS_ENTRYPOINT_NOT_FOUND）
#else
#include <filesystem>
#endif

#include "core/GameDefs.h"
#include "core/Random.h"
#include "render/MapPreview.h"
#include "ui/UiScale.h"
#include "ui/UiText.h"
#include "world/MapGenerator.h"
#include "world/tiling/Tiling.h"

namespace lw::ui {

namespace {

// 菜单基准宽度（uiScale=1 时）；窗口/控件显式宽度都按 uiScale 缩放（FontGlobalScale 只放大
// 字形，像素宽不会跟着变——见 DebugPanel 同款处理）。
constexpr float kBaseMenuWidth = 620.0f;
// 选图页更宽（预装缩略图 + 参数区并排）。
constexpr float kBaseMapSelectWidth = 800.0f;
// 预览缩略图目标宽度（像素；实际纹理 = cell×宽 × cell×高）。
constexpr int kPreviewW = 180;
// 新增势力选择器的固定布局：候选项和简介各自滚动，内容数量/长度不改变外框尺寸。
constexpr float kBaseFactionPickerWidth = 360.0f;
constexpr float kBaseFactionListHeight = 150.0f;
constexpr float kBaseFactionDetailHeight = 64.0f;

// 文件名（去掉 data/ 前缀），用于预装图列表显示。
const char* baseName(const std::string& path) {
    const size_t pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path.c_str() : path.c_str() + pos + 1;
}

// ---- 密度滑条的平方映射（2026-08-06 用户要求：平方形式替代指数/对数）----
// 滑条位置 t∈[0,1] ↔ 密度∈[lo,hi]：density = lo + (hi-lo)·t²。t 小处导数小 → 低端可细调；
// t=1 → hi（上限不变）。山 lo=0（最小值 0）、城 lo=0.0005（最小值不变）。
// 滑条位置存在 MenuState（mtnT/cityT）跨帧稳定——ImGui 直改它，不每帧从密度重算（手感修正）。
constexpr float kMtnLo = 0.0f, kMtnHi = 0.60f;
constexpr float kCityLo = 0.0005f, kCityHi = 0.30f;
// 河密度（河流系统 §9.1）：与山/城同款平方映射；显式 0 = 无河（无河回归）。
constexpr float kRiverLo = 0.0f, kRiverHi = 0.02f;
// 沼泽密度（地形系统 §5.2/§6）：范围 [0,0.6]，与山密度同款平方映射。
constexpr float kSwampLo = kMtnLo, kSwampHi = kMtnHi;
float squareTToDensity(float t, float lo, float hi) {
    return lo + (hi - lo) * t * t;
}
float squareDensityToT(float d, float lo, float hi) {
    if (d <= lo) return 0.0f;
    if (d >= hi) return 1.0f;
    return std::sqrt((d - lo) / (hi - lo));
}

// 把菜单草稿提交回 options（「返回」时调用）。
void commitDrafts(MenuState& st, Options& options) {
    options.map.randomSeed = st.draftSeed;
    if (st.randomMode) {
        options.map.kind = MapSelection::Kind::Random;
        options.map.width = st.randW;
        options.map.height = st.randH;
        options.map.seaRatio = st.seaRatio;
        options.map.mountainDensity = st.mtnDensity;
        options.map.cityDensity = st.cityDensity;
        options.map.riverDensity = st.riverDensity;
        options.map.swampDensity = st.swampDensity;
        options.map.forceCoast = st.forceCoast;
    } else {
        options.map.kind = MapSelection::Kind::File;
        if (!st.draftFile.empty()) options.map.file = st.draftFile;
    }
    // P12：密铺（随机图生成用；预装 .landmap 恒方形）。
    options.map.tiling = tilingName(st.tiling);
}

// 首次进入选图页：从 options 初始化草稿；地图种子未设置（0）→ 自动随机（用户定夺 2026-08）。
void initDrafts(MenuState& st, const Options& options) {
    st.draftSeed = options.map.randomSeed;
    if (st.draftSeed == 0) st.draftSeed = Rng::randomSeed();
    st.randomMode = (options.map.kind == MapSelection::Kind::Random);
    st.draftFile = options.map.file;
    st.randW = options.map.width;
    st.randH = options.map.height;
    st.seaRatio = static_cast<float>(options.map.seaRatio);
    st.mtnDensity = static_cast<float>(options.map.mountainDensity);
    st.cityDensity = static_cast<float>(options.map.cityDensity);
    st.riverDensity = static_cast<float>(options.map.riverDensity);
    st.swampDensity = static_cast<float>(options.map.swampDensity);
    st.mtnT = squareDensityToT(st.mtnDensity, kMtnLo, kMtnHi);   // 密度 → 滑条位置（平方域）
    st.cityT = squareDensityToT(st.cityDensity, kCityLo, kCityHi);
    st.riverT = squareDensityToT(st.riverDensity, kRiverLo, kRiverHi);
    st.swampT = squareDensityToT(st.swampDensity, kSwampLo, kSwampHi);
    st.forceCoast = options.map.forceCoast;
    st.tiling = tilingFromName(options.map.tiling);  // P12：密铺（默认 square）
    st.seededOnce = true;
    st.previews.clear();
}

// 加载预装地图预览（缓存 key = file + seed；未缓存才读盘 + 掷骰 + 渲染）。失败返回 nullptr。
SDL_Texture* filePreview(MenuState& st, SDL_Renderer* ren, const Config& cfg,
                          const std::string& file, int* outW, int* outH) {
    const std::string key = file + "#" + std::to_string(st.draftSeed);
    if (SDL_Texture* cached = st.previews.lookup(key, outW, outH)) return cached;
    MapDefinition definition;
    std::string error;
    if (!MapDefinition::loadFromFile(file, definition, &error)) {
        spdlog::warn("menu preview: load '{}' failed: {}", file, error);
        return nullptr;
    }
    Config c = cfg;
    c.map.width = definition.cols;
    c.map.height = definition.rows;
    c.map.tiling = tilingName(definition.tiling);
    Map map;
    map.configure(c.map);
    map.setCityConfig(c.city);
    if (!map.loadFromDefinition(definition, &error)) {
        spdlog::warn("menu preview: load '{}' failed: {}", file, error);
        return nullptr;
    }
    return st.previews.get(ren, key, map, kPreviewW, cfg.render.river, outW, outH);
}

// 生成随机图（确定性：seed+params）并直接预览内存定义。
bool generateRandomMap(MenuState& st, const Config& cfg, SDL_Renderer* ren) {
    const MapGenParams p{st.randW, st.randH, st.seaRatio, st.mtnDensity, st.cityDensity,
                         st.riverDensity, st.swampDensity, st.forceCoast, st.tiling,
                         cfg.map.forceCoastRangeMultiplier, cfg.map.forceCoastStrengthMultiplier};
    st.genKey = MapGenerator::defaultPath(st.draftSeed, p, cfg.river.gen, cfg.map)
                + cfg.toJson();  // 配置热重载后不复用旧地形预览。
    st.genError.clear();
    MapDefinition definition;
    if (!MapGenerator::generate(st.draftSeed, p, definition, cfg.city, cfg.river.gen, cfg.map)) {
        st.genError = "随机图生成失败";
        return false;
    }
    Config c = cfg;
    c.map.width = definition.cols;
    c.map.height = definition.rows;
    c.map.tiling = tilingName(definition.tiling);
    Map map;
    map.configure(c.map);
    map.setCityConfig(c.city);
    std::string error;
    if (!map.loadFromDefinition(definition, &error)) {
        st.genError = "随机图加载失败: " + error;
        return false;
    }
    int tw = 0, th = 0;
    if (!st.previews.get(ren, st.genKey, map, kPreviewW, cfg.render.river, &tw, &th)) {
        st.genError = "随机图预览渲染失败";
        return false;
    }
    return true;
}

// 主屏：地图摘要 + 选择地图入口 + 势力配置 + 开始/退出。
// mapFiles 仅在二级选图屏（drawMapSelectScreen）使用，主屏不需（保留签名对称）。
void drawMainScreen(MenuState& st, Options& options, const Config& cfg,
                    [[maybe_unused]] const std::vector<std::string>& mapFiles, float& uiScale,
                    MenuResult& res) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::max(420.0f, kBaseMenuWidth * uiScale), 0.0f),
                             ImGuiCond_Always);
    if (!ImGui::Begin("###menu", nullptr,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        ImGui::End();
        return;
    }
    ImGui::TextUnformatted("领土战争");
    ImGui::Separator();

    // ---- 地图选择（P6：二级选图界面入口）----
    ImGui::TextUnformatted("地图");
    char summary[96];
    if (options.map.kind == MapSelection::Kind::Random) {
        std::snprintf(summary, sizeof(summary), "随机地图 (seed: %u) %dx%d", options.map.randomSeed,
                      options.map.width, options.map.height);
    } else {
        std::snprintf(summary, sizeof(summary), "%s", baseName(options.map.file));
    }
    ImGui::TextUnformatted(summary);
    ImGui::SameLine();
    if (ImGui::Button("选择地图…", ImVec2(scaled(kButtonWidth, uiScale), 0.0f))) {
        st.screen = MenuState::Screen::MapSelect;
        if (!st.seededOnce) initDrafts(st, options);
    }

    ImGui::Separator();
    ImGui::TextUnformatted("势力配置");

    const int factionCount = std::max(0, static_cast<int>(cfg.factions.size()) - 1);
    // 旧 options.json 是按 ID 排列的槽位；首次进入新菜单时转换为紧凑的已选列表。
    options.factions.erase(
        std::remove_if(options.factions.begin(), options.factions.end(),
                       [&](const FactionSlot& slot) {
                           return !slot.enabled || slot.factionId <= 0
                                  || slot.factionId > factionCount;
                       }),
        options.factions.end());
    std::vector<bool> seen(static_cast<size_t>(factionCount + 1), false);
    options.factions.erase(
        std::remove_if(options.factions.begin(), options.factions.end(),
                       [&](const FactionSlot& slot) {
                           const size_t id = static_cast<size_t>(slot.factionId);
                           if (seen[id]) return true;
                           seen[id] = true;
                           return false;
                       }),
        options.factions.end());

    // 联盟归一化：成员必须是本局已选势力，且一个势力只保留在最先出现的联盟里
    //（Options::validate 会拒绝非法组合，此处把菜单可产生的最小合法态修好）。
    {
        std::vector<bool> inGame(static_cast<size_t>(factionCount + 1), false);
        for (const auto& slot : options.factions)
            inGame[static_cast<size_t>(slot.factionId)] = true;
        std::vector<bool> used(static_cast<size_t>(factionCount + 1), false);
        for (auto& group : options.alliances) {
            std::vector<int> kept;
            for (int fid : group) {
                if (fid <= 0 || fid > factionCount || !inGame[static_cast<size_t>(fid)]) continue;
                if (used[static_cast<size_t>(fid)]) continue;
                used[static_cast<size_t>(fid)] = true;
                kept.push_back(fid);
            }
            group = std::move(kept);
        }
    }

    const char* aiItems[] = {"默认AI", "玩家"};
    // ---- 已选势力列表：条目顺序就是加入顺序 ----
    char buf[96];
    ImGui::BeginChild("##faction-list", ImVec2(0.0f, scaled(220.0f, uiScale)), true);
    const float aiWidth = scaled(kDropdownWidth, uiScale);
    if (ImGui::BeginTable("##selected-factions", 3,
                          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableSetupColumn("势力");
        ImGui::TableSetupColumn("AI", ImGuiTableColumnFlags_WidthFixed, aiWidth);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed,
                                ImGui::CalcTextSize("移除").x
                                    + 2.0f * ImGui::GetStyle().FramePadding.x);
    for (size_t i = 0; i < options.factions.size();) {
        auto& slot = options.factions[i];
        const auto& faction = cfg.factions[static_cast<size_t>(slot.factionId)];
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        drawFactionName(faction);
        if (!faction.description.empty()) {
            ImGui::SameLine();
            ImGui::Text("%s", faction.description.c_str());
        }
        ImGui::TableSetColumnIndex(1);
        std::snprintf(buf, sizeof(buf), "##ai%zu", i);
        int ai = slot.aiId;
        if (ImGui::Combo(buf, &ai, aiItems, 2)) slot.aiId = ai;
        ImGui::TableSetColumnIndex(2);
        std::snprintf(buf, sizeof(buf), "移除##remove%zu", i);
        if (ImGui::SmallButton(buf)) {
            options.factions.erase(options.factions.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    // ---- 列表尾部固定的添加势力条 ----
    if (ImGui::Button("添加势力", ImVec2(-1.0f, 0.0f)))
        ImGui::OpenPopup("添加势力##add-faction");
    // 选择器保持普通弹窗行为，不遮罩主界面；候选数量和简介长度只能增加子区域的滚动内容，
    // 不能把弹窗本身撑大。
    ImGui::SetNextWindowSize(ImVec2(scaled(kBaseFactionPickerWidth, uiScale), 0.0f),
                             ImGuiCond_Appearing);
    if (ImGui::BeginPopup("添加势力##add-faction")) {
        static int addFactionId = 0;
        static int addAiId = 0;
        const auto isSelected = [&](int id) {
            return std::any_of(options.factions.begin(), options.factions.end(),
                               [id](const FactionSlot& slot) { return slot.factionId == id; });
        };
        if (addFactionId <= 0 || addFactionId > factionCount || isSelected(addFactionId)) {
            addFactionId = 0;
            for (int id = 1; id <= factionCount; ++id)
                if (!isSelected(id)) {
                    addFactionId = id;
                    break;
                }
        }
        ImGui::TextUnformatted("选择势力");
        if (ImGui::BeginChild("##available-factions",
                              ImVec2(0.0f, scaled(kBaseFactionListHeight, uiScale)), true)) {
            bool hasAvailable = false;
            if (ImGui::BeginTable("##available-factions-grid", 3,
                                  ImGuiTableFlags_SizingStretchSame |
                                      ImGuiTableFlags_BordersInnerV)) {
                for (int id = 1; id <= factionCount; ++id) {
                    if (isSelected(id)) continue;
                    hasAvailable = true;
                    ImGui::TableNextColumn();
                    const auto& faction = cfg.factions[static_cast<size_t>(id)];
                    std::snprintf(buf, sizeof(buf), "##pick-faction-%d", id);
                    if (factionNameSelectable(faction, id == addFactionId, buf))
                        addFactionId = id;
                }
                ImGui::EndTable();
            }
            if (!hasAvailable) ImGui::TextUnformatted("没有可添加的势力");
        }
        ImGui::EndChild();

        ImGui::Separator();
        ImGui::TextUnformatted("势力简介");
        if (ImGui::BeginChild("##faction-detail",
                              ImVec2(0.0f, scaled(kBaseFactionDetailHeight, uiScale)), false)) {
            if (addFactionId > 0) {
                const auto& faction = cfg.factions[static_cast<size_t>(addFactionId)];
                drawFactionName(faction);
                if (!faction.description.empty())
                    ImGui::TextWrapped("%s", faction.description.c_str());
            }
        }
        ImGui::EndChild();

        ImGui::SetNextItemWidth(aiWidth);
        ImGui::Combo("AI", &addAiId, aiItems, 2);
        ImGui::BeginDisabled(addFactionId <= 0);
        const float actionWidth =
            (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        if (ImGui::Button("确定", ImVec2(actionWidth, 0.0f))) {
            options.factions.push_back(FactionSlot{addFactionId, true, addAiId});
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(actionWidth, 0.0f))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::Separator();
    // ---- 联盟配置（《兵运动与盟友系统开发文档》§5.3）：列表式，一个联盟一行； ----
    // 成员互为盟友；未加入任何联盟的势力与所有人敌对。成员只从"本局已选且未入盟"里挑。
    ImGui::TextUnformatted("联盟配置");
    ImGui::TextUnformatted("（同联盟互为盟友；未加入联盟的势力与所有人敌对）");
    const auto factionInAlliance = [&](int id) {
        for (const auto& group : options.alliances)
            if (std::find(group.begin(), group.end(), id) != group.end()) return true;
        return false;
    };
    ImGui::BeginChild("##alliance-list", ImVec2(0.0f, scaled(120.0f, uiScale)), true);
    for (size_t g = 0; g < options.alliances.size();) {
        ImGui::PushID(static_cast<int>(g));
        auto& group = options.alliances[g];
        std::snprintf(buf, sizeof(buf), "联盟 %zu", g + 1);
        ImGui::TextUnformatted(buf);
        ImGui::SameLine();
        for (size_t m = 0; m < group.size();) {
            ImGui::PushID(static_cast<int>(m));
            const int fid = group[m];
            if (fid > 0 && fid <= factionCount)
                drawFactionName(cfg.factions[static_cast<size_t>(fid)]);
            else
                ImGui::TextUnformatted("?");
            ImGui::SameLine();
            if (ImGui::SmallButton("×##remove-member")) {
                group.erase(group.begin() + static_cast<std::ptrdiff_t>(m));
                ImGui::PopID();
                continue;
            }
            ImGui::PopID();
            ImGui::SameLine();
            ++m;
        }
        if (ImGui::Button("添加势力##add-member")) ImGui::OpenPopup("选择联盟势力");
        ImGui::SameLine();
        if (ImGui::SmallButton("移除联盟")) {
            options.alliances.erase(options.alliances.begin() + static_cast<std::ptrdiff_t>(g));
            ImGui::PopID();
            continue;
        }
        if (ImGui::BeginPopup("选择联盟势力")) {
            ImGui::TextUnformatted("选择势力");
            bool any = false;
            for (const auto& slot : options.factions) {
                const int fid = slot.factionId;
                if (fid <= 0 || fid > factionCount || factionInAlliance(fid)) continue;
                any = true;
                std::snprintf(buf, sizeof(buf), "##pick-ally-%d", fid);
                if (factionNameSelectable(cfg.factions[static_cast<size_t>(fid)], false, buf))
                    group.push_back(fid);
            }
            if (!any) ImGui::TextUnformatted("没有可加入的势力");
            ImGui::EndPopup();
        }
        ImGui::PopID();
        ++g;
    }
    ImGui::EndChild();
    if (ImGui::Button("增加联盟", ImVec2(-1.0f, 0.0f))) options.alliances.emplace_back();

    ImGui::Separator();
    std::string err;
    const bool valid = options.validate(&err);
    if (!valid) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
        ImGui::TextUnformatted(err.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::BeginDisabled(!valid);
    if (ImGui::Button("开始游戏", ImVec2(scaled(kButtonWidth, uiScale), 0.0f))) res.started = true;
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("退出", ImVec2(scaled(kButtonWidth, uiScale), 0.0f))) res.quit = true;
    ImGui::End();
}

// 二级选图屏：预装图（带预览）/ 随机图（参数）+ 地图种子编辑 + 返回提交。
void drawMapSelectScreen(MenuState& st, SDL_Renderer* ren, Options& options, const Config& cfg,
                         const std::vector<std::string>& mapFiles, float& uiScale) {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::max(500.0f, kBaseMapSelectWidth * uiScale), 0.0f),
                             ImGuiCond_Always);
    if (!ImGui::Begin("###map-select", nullptr,
                      ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysVerticalScrollbar)) {
        ImGui::End();
        return;
    }

    if (ImGui::Button("← 返回")) {
        commitDrafts(st, options);
        st.screen = MenuState::Screen::Main;
    }
    ImGui::Separator();

    // ---- 地图随机种子（一套：预装图山/城骰子 + 随机图生成共用；编辑/随机 → 预览失效重生成）----
    ImGui::TextUnformatted("地图随机种子");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(scaled(kButtonWidth, uiScale));
    const std::uint32_t seedBefore = st.draftSeed;
    ImGui::InputScalar("##draftseed", ImGuiDataType_U32, &st.draftSeed, nullptr, nullptr, "%u");
    ImGui::SameLine();
    if (ImGui::Button("随机##seed")) st.draftSeed = Rng::randomSeed();
    if (st.draftSeed != seedBefore) st.previews.clear();  // 种子变了 → 全部预览重生成

    ImGui::Separator();
    int mode = st.randomMode ? 1 : 0;
    ImGui::TextUnformatted("类型");
    ImGui::SameLine();
    ImGui::RadioButton("预装地图##t", &mode, 0);
    ImGui::SameLine();
    ImGui::RadioButton("随机地图##t", &mode, 1);
    st.randomMode = (mode == 1);

    if (!st.randomMode) {
        // ---- 预装地图列表：缩略图 + 可点选文件名（预览 = 当前种子掷出山/城后的地形图）----
        ImGui::TextUnformatted("预装地图（预览为当前种子掷出山/城后的地形图）");
        ImGui::BeginChild("##maplist", ImVec2(0.0f, 320.0f * uiScale), true);
        for (size_t i = 0; i < mapFiles.size(); ++i) {
            const std::string& file = mapFiles[i];
            int tw = 0, th = 0;
            SDL_Texture* t = filePreview(st, ren, cfg, file, &tw, &th);
            if (t) {
                // 预览随 UI 缩放（2026-08 修：此前恒按纹理原生尺寸显示）。
                ImGui::Image(reinterpret_cast<ImTextureID>(t),
                             ImVec2(static_cast<float>(tw) * uiScale,
                                    static_cast<float>(th) * uiScale));
                ImGui::SameLine();
            }
            char label[256];
            std::snprintf(label, sizeof(label), "%s##m%d", baseName(file), static_cast<int>(i));
            const bool selected = (st.draftFile == file);
            const float rowH = th > 0 ? static_cast<float>(th) : 0.0f;
            if (ImGui::Selectable(label, selected, 0, ImVec2(0.0f, rowH))) st.draftFile = file;
        }
        ImGui::EndChild();
    } else {
        // ---- 随机地图参数 ----
        ImGui::TextUnformatted("随机地图参数");
        // P12：密铺模式下拉（六/三角随机图；预装 .landmap 恒为方形）。
        // 2026-08-16：加入全部 7 种阿基米德密铺与 7 种 Laves 密铺。
        // 2026-08-23 用户修订：半正密铺前加 "Arch" 字样；半正密铺与对应 Laves 密铺
        //（对偶）按同一顶点构型顺序排列（33336、33434、3464、3636、31212、4612、488）。
        static const char* kTilingItems[17] = {
            "正方形", "六边形", "三角形",
            "Arch 3.3.3.3.6", "Arch 3.3.4.3.4", "Arch 3.4.6.4", "Arch 3.6.3.6",
            "Arch 3.12.12", "Arch 4.6.12", "Arch 4.8.8",
            "Laves 3.3.3.3.6", "Laves 3.3.4.3.4", "Laves 3.4.6.4", "Laves 3.6.3.6",
            "Laves 3.12.12", "Laves 4.6.12", "Laves 4.8.8"};
        static const TilingType kTilingValues[17] = {
            TilingType::Square,      TilingType::Hex,        TilingType::Tri,
            TilingType::Arch33336,   TilingType::Arch33434,  TilingType::Arch3464,
            TilingType::Arch3636,    TilingType::Arch31212,  TilingType::Arch4612,
            TilingType::Arch488,
            TilingType::Laves33336,  TilingType::Laves33434, TilingType::Laves3464,
            TilingType::Laves3636,   TilingType::Laves31212, TilingType::Laves4612,
            TilingType::Laves488};
        int tilingIdx = 0;
        for (int i = 0; i < 17; ++i)
            if (st.tiling == kTilingValues[i]) tilingIdx = i;
        ImGui::SetNextItemWidth(scaled(kDropdownWidth, uiScale));
        if (ImGui::Combo("密铺模式", &tilingIdx, kTilingItems, 17)) {
            st.tiling = kTilingValues[tilingIdx];
            st.previews.clear();  // 密铺变了 → 预览失效
        }
        ImGui::SetNextItemWidth(scaled(kDropdownWidth, uiScale));
        // 周期域映射把用户长宽转换为周期块列/行；步进由映射输入限制统一计算。
        // 表驱动密铺：输入限制（算法一硬编码）——长须为 Ra 倍数、宽须为 Rb 倍数，使
        // 长*宽 = 总格数 精确守恒且映射单调（cols∝长、rows∝宽）。菜单按 Ra/Rb 设"-/+"步进。
        int Ra = 1, Rb = 1;
        const bool hasLimit = tableInputRestriction(static_cast<int>(st.tiling), Ra, Rb);
        const int wStep = hasLimit ? Ra : 1;
        ImGui::InputInt("长", &st.randW, wStep, 8);
        const int hStep = hasLimit ? Rb : 1;
        ImGui::SetNextItemWidth(scaled(kDropdownWidth, uiScale));
        ImGui::InputInt("宽", &st.randH, hStep, 8);
        st.randW = std::clamp(st.randW, 32, 200);
        st.randH = std::clamp(st.randH, 32, 200);
        if (hasLimit) {
            // 长/宽四舍五入到合法区间 [32,200] 内的最近 Ra/Rb 倍数。
            const auto snapMenuDimension = [](int v, int base) {
                int r = ((v + base / 2) / base) * base;
                if (r < 32) r = ((32 + base - 1) / base) * base;
                if (r > 200) r = (200 / base) * base;
                return std::max(base, r);
            };
            st.randW = snapMenuDimension(st.randW, Ra);
            st.randH = snapMenuDimension(st.randH, Rb);
        }
        // 强制边缘为海（在陆地占比条上方，用户要求调换位置，2026-08-06）。
        ImGui::Checkbox("强制边缘为海", &st.forceCoast);
        // 陆地占比：显式小数（1.00 = 全陆地；配合强制边缘为海 → 只有一圈海）。此前用 "%.0f%%"
        // 把 0.x 四舍五入成 "0%"/"1%" 显示错误 → 改回小数（用户反馈，2026-08-06）。
        float landRatio = 1.0f - st.seaRatio;
        if (ImGui::SliderFloat("陆地占比", &landRatio, 0.10f, 1.00f, "%.2f"))  // 下界 0.10（2026-08-06）
            st.seaRatio = 1.0f - landRatio;
        // 山/城密度：平方映射（低端精细、上限不变）。滑条位置存 st.mtnT/cityT 跨帧稳定。
        // **关键**：滑条标签必须静态（ImGui 用完整标签哈希作 ID，标签带动态值 → 拖动中 ID 每帧变
        // → ActiveId 失配 → 只能点不能拖，2026-08-06 用户反馈）；实际密度值放旁边单独文本显示。
        ImGui::SliderFloat("山密度##mtn", &st.mtnT, 0.0f, 1.0f, "");
        st.mtnDensity = squareTToDensity(st.mtnT, kMtnLo, kMtnHi);  // 每帧派生（滑条为唯一输入）
        ImGui::SameLine();
        ImGui::TextDisabled("%.4f", st.mtnDensity);

        ImGui::SliderFloat("城密度##city", &st.cityT, 0.0f, 1.0f, "");
        st.cityDensity = squareTToDensity(st.cityT, kCityLo, kCityHi);
        ImGui::SameLine();
        ImGui::TextDisabled("%.4f", st.cityDensity);

        // 河密度（河流系统 §9.1）：**河流尝试数 = round(密度 × 陆地格数)**（与城密度同为"占陆地格"
        // 语义，§14 决策 D2）；拉到底（0）= 无河，可用于无河回归对照。括号内是按精确格数分位
        // 阈值估算的陆地格数（forceCoast 会再削掉一圈边缘格，故只作数量级提示）。
        ImGui::SliderFloat("河密度##river", &st.riverT, 0.0f, 1.0f, "");
        st.riverDensity = squareTToDensity(st.riverT, kRiverLo, kRiverHi);
        ImGui::SameLine();
        ImGui::TextDisabled("%.4f", st.riverDensity);
        ImGui::SameLine();
        const int estCells = TilingGeom{st.tiling, st.randW, st.randH}.cellCount();
        const int estLand =
            estCells - std::min(static_cast<int>(static_cast<double>(estCells) * st.seaRatio),
                                estCells - 1);
        ImGui::TextDisabled("(约 %d 条)",
                            static_cast<int>(std::llround(
                                static_cast<double>(st.riverDensity) * estLand)));
        // 沼泽密度：与山密度同范围/同平方映射；0 = 关闭。
        ImGui::SliderFloat("沼泽密度##swamp", &st.swampT, 0.0f, 1.0f, "");
        st.swampDensity = squareTToDensity(st.swampT, kSwampLo, kSwampHi);
        ImGui::SameLine();
        ImGui::TextDisabled("%.4f", st.swampDensity);
        if (ImGui::Button("生成并预览")) generateRandomMap(st, cfg, ren);

        int tw = 0, th = 0;
        if (SDL_Texture* t = st.previews.lookup(st.genKey, &tw, &th)) {
            // 预览随 UI 缩放（2026-08 修：此前恒按纹理原生尺寸显示）。
            ImGui::Image(reinterpret_cast<ImTextureID>(t),
                         ImVec2(static_cast<float>(tw) * uiScale, static_cast<float>(th) * uiScale));
            // 2026-08 斜周期（33336 系）：预览为"旋转到常规矩形"后的地图（非平行四边形原位）。
            if (TilingGeom{st.tiling, st.randW, st.randH}.hasSkewedPeriod())
                ImGui::TextDisabled("预览的是旋转后的地图");
        }
        if (!st.genError.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
            ImGui::TextUnformatted(st.genError.c_str());
            ImGui::PopStyleColor();
        }
    }

    ImGui::Separator();
    char sbuf[64];
    std::snprintf(sbuf, sizeof(sbuf), "主随机种子（只读）: %u", st.mainSeed);
    ImGui::TextUnformatted(sbuf);
    ImGui::End();
}

}  // namespace

// ---- PreviewCache ----

void PreviewCache::release() {
    for (auto& e : items) {
        if (e.tex) SDL_DestroyTexture(e.tex);
    }
    items.clear();
}

void PreviewCache::clear() {
    release();
}

SDL_Texture* PreviewCache::get(SDL_Renderer* ren, const std::string& key, const Map& map,
                               int previewW, const Config::Render::River& river, int* outW,
                               int* outH) {
    // 命中缓存直接返回（w/h 以首次渲染为准）。
    for (auto& e : items) {
        if (e.key == key) {
            if (outW) *outW = e.w;
            if (outH) *outH = e.h;
            return e.tex;
        }
    }
    Entry e;
    e.key = key;
    e.tex = render::renderMapPreview(ren, map, previewW, river);
    if (!e.tex) return nullptr;
    // 预览显示尺寸 = 实际纹理尺寸（2026-08：斜周期 33336 系预览为"旋转到常规矩形"，
    // 其纹理不是按 worldWidth/Height AABB 生成的，故不再估算纵横比，直接查纹理实际像素）。
    {
        Uint32 fmt = 0;
        int acc = 0;
        SDL_QueryTexture(e.tex, &fmt, &acc, &e.w, &e.h);
        e.w = std::max(1, e.w);
        e.h = std::max(1, e.h);
    }
    items.push_back(e);
    if (outW) *outW = e.w;
    if (outH) *outH = e.h;
    return e.tex;
}

// 查询缓存而不渲染（供随机图/预装图显示阶段）。返回 nullptr = 未生成/已失效。
SDL_Texture* PreviewCache::lookup(const std::string& key, int* outW, int* outH) {
    for (auto& e : items) {
        if (e.key == key) {
            if (outW) *outW = e.w;
            if (outH) *outH = e.h;
            return e.tex;
        }
    }
    return nullptr;
}

std::vector<std::string> enumerateMapFiles(const std::string& dataDir) {
    std::vector<std::string> out;
#ifdef _WIN32
    const std::string pattern = dataDir + "/*.landmap";
    WIN32_FIND_DATAA fd;
    HANDLE hFind = FindFirstFileA(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        spdlog::warn("map scan '{}' failed (FindFirstFileA)", pattern);
        return out;
    }
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            // 统一正斜杠。
            out.push_back(dataDir + "/" + fd.cFileName);
        }
    } while (FindNextFileA(hFind, &fd) != 0);
    FindClose(hFind);
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::directory_iterator it(dataDir, ec);
    const fs::directory_iterator end;
    for (; it != end && !ec; it.increment(ec)) {
        const auto& entry = *it;
        if (!entry.is_regular_file(ec) && !ec) continue;
        if (entry.path().extension() == ".landmap")
            out.push_back(dataDir + "/" + entry.path().filename().string());
    }
    if (ec)
        spdlog::warn("map scan '{}' failed: {}", dataDir, ec.message());
#endif
    std::sort(out.begin(), out.end());
    return out;
}

MenuResult drawMenu(MenuState& st, SDL_Renderer* ren, Options& options, const Config& cfg,
                    const std::vector<std::string>& mapFiles, float& uiScale) {
    MenuResult res;
    if (st.screen == MenuState::Screen::MapSelect) {
        drawMapSelectScreen(st, ren, options, cfg, mapFiles, uiScale);
    } else {
        drawMainScreen(st, options, cfg, mapFiles, uiScale, res);
    }

    // ---- 独立的 UI 缩放条（左下角；左端中部锚定，拖拽时不会因缩放而"逃逸"鼠标）----
    // 单独一个无装饰小窗，避免随主菜单缩放/移动导致滑条跑开。每帧按当前 uiScale 反算
    // 窗口位置，使滑条【左端中部】固定在屏幕 (anchorX, anchorY)，缩放只向上下/右扩展。
    {
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const float frameH = ImGui::GetFrameHeight();   // 滑条高度（随字形缩放）
        const ImVec2 pad = ImGui::GetStyle().WindowPadding;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float labelW = ImGui::CalcTextSize("UI缩放").x;
        const float sliderW = scaled(kSliderWidth, uiScale);  // 长度随缩放倍率（共享基准 220）
        const float anchorX = 8.0f;                 // 滑条左端 x（固定）
        const float anchorY = display.y - 24.0f;    // 滑条垂直中部 y（固定）
        // 窗口左上角：使滑条左端 = anchorX、滑条垂直中部 = anchorY。
        ImGui::SetNextWindowPos(ImVec2(anchorX - pad.x, anchorY - pad.y - frameH * 0.5f));
        // 窗口宽恰好容纳滑条+标签（+4 缓冲防裁切）；高 0 = 随内容。
        ImGui::SetNextWindowSize(
            ImVec2(pad.x * 2.0f + sliderW + gap + labelW + 4.0f, 0.0f));
        ImGui::Begin("###ui-scale", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings);
        ImGui::SetNextItemWidth(sliderW);
        ImGui::SliderFloat("UI缩放", &uiScale, kMinUiScale, kMaxUiScale, "%.2f");
        ImGui::End();
    }

    return res;
}

}  // namespace lw::ui
