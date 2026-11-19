// Options.cpp — 菜单选项 json 序列化（开发计划 P1）。
#include "core/Options.h"

#include <spdlog/spdlog.h>

#include <fstream>
#include <sstream>
#include <utility>

#include <nlohmann/json.hpp>

namespace lw {

namespace {

using Json = nlohmann::json;

inline constexpr int kOptionsVersion = 2;
inline constexpr int kLegacyFirstFactionId = kCampaignPlayerFaction;
inline constexpr int kLegacyLastFactionId =
    kLegacyFirstFactionId + kPlayerFactionCount - 1;
inline constexpr int kLegacyConflictingFactionId =
    kLegacyFirstFactionId + kPlayerFactionCount;

bool getBool(const Json& j, const char* key, bool def) {
    if (j.contains(key) && j[key].is_boolean()) return j[key].get<bool>();
    return def;
}
int getInt(const Json& j, const char* key, int def) {
    if (j.contains(key) && j[key].is_number()) return j[key].get<int>();
    return def;
}
std::string getStr(const Json& j, const char* key, const std::string& def) {
    if (j.contains(key) && j[key].is_string()) return j[key].get<std::string>();
    return def;
}
float getFloat(const Json& j, const char* key, float def) {
    if (j.contains(key) && j[key].is_number()) return j[key].get<float>();
    return def;
}
double getDouble(const Json& j, const char* key, double def) {
    if (j.contains(key) && j[key].is_number()) return j[key].get<double>();
    return def;
}

int migrateLegacyFactionId(int factionId) {
    return factionId >= kLegacyFirstFactionId && factionId <= kLegacyLastFactionId
               ? factionId + 1
               : factionId;
}

bool isLegacyConflictingFactionId(int factionId) {
    return factionId == kLegacyConflictingFactionId;
}

// v1 使用 1..8 表示自由模式可选势力。v2 将 1 固定保留给战役，并把旧列表整体
// 迁移到 2..9。无版本文件中的 9 与迁移后的旧 8 冲突，无法可靠区分，故移除；
// 10+ 已是新扩展编号，原样保留。
void migrateLegacyOptions(Json& root) {
    if (root.contains("factions") && root["factions"].is_array()) {
        Json migratedFactions = Json::array();
        int slotIndex = 0;
        for (Json slot : root["factions"]) {
            const int originalFallbackId = slotIndex + 1;
            if (slot.is_object()) {
                const int factionId = getInt(slot, "id", originalFallbackId);
                if (isLegacyConflictingFactionId(factionId)) {
                    ++slotIndex;
                    continue;
                }
                slot["id"] = migrateLegacyFactionId(factionId);
            }
            migratedFactions.push_back(std::move(slot));
            ++slotIndex;
        }
        root["factions"] = std::move(migratedFactions);
    }
    if (root.contains("alliances") && root["alliances"].is_array()) {
        Json migratedAlliances = Json::array();
        for (Json group : root["alliances"]) {
            if (!group.is_array()) {
                migratedAlliances.push_back(std::move(group));
                continue;
            }
            Json migratedGroup = Json::array();
            for (Json& member : group) {
                if (member.is_number_integer()) {
                    const int factionId = member.get<int>();
                    if (isLegacyConflictingFactionId(factionId)) continue;
                    member = migrateLegacyFactionId(factionId);
                }
                migratedGroup.push_back(std::move(member));
            }
            migratedAlliances.push_back(std::move(migratedGroup));
        }
        root["alliances"] = std::move(migratedAlliances);
    }
}

Options optionsFromParsedJson(const Json& root) {
    Options o;

    if (root.contains("factions") && root["factions"].is_array()) {
        o.factions.clear();
        int i = 0;
        for (const auto& slotJson : root["factions"]) {
            if (i >= kMaxFactionCount - 1) break;
            // i 表示数组槽位，非 object 元素也要递增，否则后续旧格式条目的回退 id 会整体偏移（L4）。
            if (!slotJson.is_object()) {
                ++i;
                continue;
            }
            FactionSlot slot;
            // 新格式用 id；旧 options.json 没有 id 时按旧数组位置映射 1..8。
            slot.factionId = getInt(slotJson, "id", i + 1);
            slot.enabled = getBool(slotJson, "enabled", true);
            slot.aiId = getInt(slotJson, "aiId", 0);
            o.factions.push_back(slot);
            ++i;
        }
    }

    // 联盟（等价关系）：数组的数组；缺键回退空 = 无联盟。空组保留以维持往返对称。
    if (root.contains("alliances") && root["alliances"].is_array()) {
        for (const auto& groupJson : root["alliances"]) {
            if (!groupJson.is_array()) continue;
            std::vector<int> group;
            for (const auto& memberJson : groupJson) {
                if (memberJson.is_number_integer()) group.push_back(memberJson.get<int>());
            }
            o.alliances.push_back(std::move(group));
        }
    }

    if (root.contains("map") && root["map"].is_object()) {
        const auto& mapJson = root["map"];
        // 缺 kind 键时保持 MapSelection 默认（Random），不再硬编码回退 "file"（L3）。
        if (mapJson.contains("kind") && mapJson["kind"].is_string()) {
            o.map.kind = (mapJson["kind"].get<std::string>() == "random")
                             ? MapSelection::Kind::Random
                             : MapSelection::Kind::File;
        }
        o.map.file = getStr(mapJson, "file", o.map.file);
        o.map.randomSeed = static_cast<std::uint32_t>(getInt(mapJson, "randomSeed", 0));
        // P6 随机图参数：缺键回退默认（旧 options.json 无这些键也能读）。
        o.map.width = getInt(mapJson, "width", o.map.width);
        o.map.height = getInt(mapJson, "height", o.map.height);
        // 用 double 读（float 读会损失精度 → EXPECT_DOUBLE_EQ 往返失败）。
        o.map.seaRatio = getDouble(mapJson, "seaRatio", o.map.seaRatio);
        o.map.mountainDensity = getDouble(mapJson, "mountainDensity", o.map.mountainDensity);
        o.map.cityDensity = getDouble(mapJson, "cityDensity", o.map.cityDensity);
        o.map.riverDensity = getDouble(mapJson, "riverDensity", o.map.riverDensity);
        o.map.swampDensity = getDouble(mapJson, "swampDensity", o.map.swampDensity);
        o.map.forceCoast = getBool(mapJson, "forceCoast", false);
        o.map.tiling = getStr(mapJson, "tiling", o.map.tiling);
    }

    // 面板布局（P3；缺键回退空 → 新装/旧 options.json 无面板状态，用默认布局）。
    if (root.contains("panels") && root["panels"].is_array()) {
        for (const auto& pj : root["panels"]) {
            if (!pj.is_object()) continue;
            PanelLayout p;
            p.id = getStr(pj, "id", "");
            if (p.id.empty()) continue;
            p.visible = getBool(pj, "visible", false);
            p.x = getFloat(pj, "x", 0.0f);
            p.y = getFloat(pj, "y", 0.0f);
            p.w = getFloat(pj, "w", 0.0f);
            p.h = getFloat(pj, "h", 0.0f);
            o.panels.push_back(p);
        }
    }

    return o;
}

}  // namespace

Options::Options() : factions(static_cast<size_t>(kPlayerFactionCount)) {
    for (int i = 0; i < kPlayerFactionCount; ++i)
        factions[static_cast<size_t>(i)].factionId = kCampaignPlayerFaction + 1 + i;
}

bool Options::validate(std::string* err) const {
    int players = 0;
    int selectedCount = 0;
    std::vector<bool> seen(static_cast<size_t>(kMaxFactionCount), false);
    for (const auto& slot : factions) {
        if (slot.factionId <= 0 || slot.factionId >= kMaxFactionCount) {
            if (err) *err = "势力 ID 无效";
            return false;
        }
        if (seen[static_cast<size_t>(slot.factionId)]) {
            if (err) *err = "势力不能重复加入";
            return false;
        }
        seen[static_cast<size_t>(slot.factionId)] = true;
        if (slot.enabled) ++selectedCount;
        if (slot.enabled && slot.aiId == 1) ++players;
    }
    if (selectedCount == 0) {
        if (err) *err = "至少选择一个势力";
        return false;
    }
    if (players > 1) {
        if (err) *err = "最多只能有一个势力由玩家操控 (aiId=1)";
        return false;
    }
    // 联盟：成员必须是本局已选势力，且一个势力至多属于一个联盟（等价关系）。
    std::vector<bool> allied(static_cast<size_t>(kMaxFactionCount), false);
    for (const auto& group : alliances) {
        for (int fid : group) {
            if (fid <= 0 || fid >= kMaxFactionCount) {
                if (err) *err = "联盟成员势力 ID 无效";
                return false;
            }
            if (!seen[static_cast<size_t>(fid)]) {
                if (err) *err = "联盟成员必须是本局已选势力";
                return false;
            }
            if (allied[static_cast<size_t>(fid)]) {
                if (err) *err = "势力不能加入多个联盟";
                return false;
            }
            allied[static_cast<size_t>(fid)] = true;
        }
    }
    return true;
}

Options Options::loadFromJson(const std::string& jsonText) {
    Json root;
    try {
        root = Json::parse(jsonText);
    } catch (const std::exception& e) {
        spdlog::warn("options.json parse failed ({}), using defaults", e.what());
        return Options{};
    }
    return optionsFromParsedJson(root);
}

Options Options::loadFromFile(const std::string& path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        spdlog::info("options file '{}' not found, using defaults", path);
        return Options{};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string text = oss.str();

    Json root;
    try {
        root = Json::parse(text);
    } catch (const std::exception& e) {
        spdlog::warn("options file '{}' parse failed ({}), using defaults", path, e.what());
        return Options{};
    }
    if (root.is_object()) {
        const int version =
            root.contains("optionsVersion") && root["optionsVersion"].is_number_integer()
                ? root["optionsVersion"].get<int>()
                : 1;
        if (version < kOptionsVersion) {
            migrateLegacyOptions(root);
            spdlog::info("options file '{}' migrated to version {}", path, kOptionsVersion);
        }
    }
    return optionsFromParsedJson(root);
}

std::string Options::toJson() const {
    Json j;
    j["optionsVersion"] = kOptionsVersion;
    j["factions"] = Json::array();
    for (const auto& slot : factions) {
        j["factions"].push_back({{"id", slot.factionId},
                                  {"enabled", slot.enabled},
                                  {"aiId", slot.aiId}});
    }
    // 联盟（等价关系）：与 loadFromJson 键严格对称。
    j["alliances"] = Json::array();
    for (const auto& group : alliances) j["alliances"].push_back(group);
    // P6 随机图参数：与 loadFromJson 键严格对称（快照/options 往返依赖）。
    j["map"] = {{"kind", map.kind == MapSelection::Kind::Random ? "random" : "file"},
                {"file", map.file},
                {"randomSeed", map.randomSeed},
                {"width", map.width},
                {"height", map.height},
                {"seaRatio", map.seaRatio},
                {"mountainDensity", map.mountainDensity},
                {"cityDensity", map.cityDensity},
                {"riverDensity", map.riverDensity},
                {"swampDensity", map.swampDensity},
                {"forceCoast", map.forceCoast},
                {"tiling", map.tiling}};
    // 面板布局（P3）：与 loadFromJson 键严格对称。
    j["panels"] = Json::array();
    for (const auto& p : panels) {
        j["panels"].push_back({{"id", p.id},
                               {"visible", p.visible},
                               {"x", p.x},
                               {"y", p.y},
                               {"w", p.w},
                               {"h", p.h}});
    }
    return j.dump(2);
}

void Options::saveToFile(const std::string& path) const {
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        spdlog::warn("options save to '{}' failed (write error?)", path);
        return;
    }
    ofs << toJson();
    spdlog::info("options saved to '{}'", path);
}

}  // namespace lw
