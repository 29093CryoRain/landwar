#include "campaign/Campaign.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "core/Hash.h"
#include "core/Simulation.h"
#include "world/Map.h"

namespace lw {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr int kScenarioVersion = 1;
constexpr int kLevelVersion = 1;

void setError(std::string* error, const std::string& text) {
    if (error) *error = text;
}

std::string baseName(const std::string& path) {
    return fs::path(path).filename().generic_string();
}

bool readJsoncFile(const std::string& path, Json& out, std::string* error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        setError(error, path + ": 无法打开文件");
        return false;
    }
    try {
        out = Json::parse(input, nullptr, true, true);
    } catch (const Json::exception& ex) {
        setError(error, path + ": JSON 解析失败: " + ex.what());
        return false;
    }
    if (!out.is_object()) {
        setError(error, path + ": 根节点必须是对象");
        return false;
    }
    return true;
}

bool safeRelativePath(const std::string& path, const std::string& suffix,
                      const std::string& field, std::string* error) {
    if (path.empty()) {
        setError(error, field + ": 路径不能为空");
        return false;
    }
    const fs::path parsed(path);
    const bool hasWindowsDrivePrefix =
        path.size() >= 2 && path[1] == ':'
        && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z'));
    if (path.find('\\') != std::string::npos || path.starts_with('/')
        || parsed.is_absolute() || parsed.has_root_name() || parsed.has_root_directory()
        || hasWindowsDrivePrefix) {
        setError(error, field + ": 路径必须是相对路径，并使用 '/' 分隔符");
        return false;
    }
    for (const fs::path& part : fs::path(path)) {
        if (part == "..") {
            setError(error, field + ": 路径不能越过内容目录");
            return false;
        }
    }
    if (!suffix.empty() && fs::path(path).extension() != suffix) {
        setError(error, field + ": 扩展名应为 " + suffix);
        return false;
    }
    return true;
}

bool pathWithinRoot(const fs::path& root, const fs::path& candidate) {
    auto rootPart = root.begin();
    auto candidatePart = candidate.begin();
    for (; rootPart != root.end(); ++rootPart, ++candidatePart) {
        if (candidatePart == candidate.end() || *rootPart != *candidatePart) return false;
    }
    return true;
}

bool resolveContentPath(const std::string& directory, const std::string& relative,
                        const std::string& suffix, const std::string& field,
                        std::string& out, std::string* error) {
    if (!safeRelativePath(relative, suffix, field, error)) return false;

    std::error_code ec;
    fs::path root = fs::weakly_canonical(fs::path(directory), ec);
    if (ec) {
        ec.clear();
        root = fs::absolute(fs::path(directory), ec).lexically_normal();
    }
    if (ec || root.empty()) {
        setError(error, field + ": 无法解析内容目录: " + directory);
        return false;
    }
    fs::path candidate = fs::weakly_canonical(root / fs::path(relative), ec);
    if (ec) {
        ec.clear();
        candidate = (root / fs::path(relative)).lexically_normal();
    }
    if (ec || !pathWithinRoot(root, candidate)) {
        setError(error, field + ": 解析后的路径越出了内容目录: " + relative);
        return false;
    }
    out = candidate.generic_string();
    return true;
}

bool requireFile(const std::string& path, const std::string& field, std::string* error) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        setError(error, field + ": 引用的文件不存在: " + path);
        return false;
    }
    return true;
}

bool requireString(const Json& object, const char* key, const std::string& field,
                   std::string& out, bool nonempty, std::string* error) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()
        || (nonempty && it->get_ref<const std::string&>().empty())) {
        setError(error, field + "." + key + (nonempty ? ": 应为非空字符串"
                                                      : ": 应为字符串"));
        return false;
    }
    out = it->get<std::string>();
    return true;
}

bool jsonInt32(const Json& value, int& out) {
    if (value.is_number_unsigned()) {
        const std::uint64_t number = value.get<std::uint64_t>();
        if (number > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) return false;
        out = static_cast<int>(number);
        return true;
    }
    if (value.is_number_integer()) {
        const std::int64_t number = value.get<std::int64_t>();
        if (number < std::numeric_limits<int>::min()
            || number > std::numeric_limits<int>::max())
            return false;
        out = static_cast<int>(number);
        return true;
    }
    return false;
}

bool requiredInt(const Json& object, const char* key, const std::string& field, int& out,
                 std::string* error) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer()) {
        setError(error, field + "." + key + ": 应为整数");
        return false;
    }
    if (!jsonInt32(*it, out)) {
        setError(error, field + "." + key + ": 整数超出 signed 32-bit 范围: "
                           + it->dump());
        return false;
    }
    return true;
}

bool optionalNumber(const Json& object, const char* key, const std::string& field,
                    std::optional<double>& out, bool nonnegative, std::string* error) {
    const auto it = object.find(key);
    if (it == object.end()) return true;
    if (!it->is_number()) {
        setError(error, field + "." + key + ": 应为数字");
        return false;
    }
    const double value = it->get<double>();
    if (!std::isfinite(value) || (nonnegative && value < 0.0)) {
        setError(error, field + "." + key + ": 应为有限非负数");
        return false;
    }
    out = value;
    return true;
}

void warnUnknownKeys(const Json& object, const std::string& field,
                     std::initializer_list<const char*> allowed) {
    if (!object.is_object()) return;
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (it.key().starts_with('_')) continue;
        const bool known = std::any_of(
            allowed.begin(), allowed.end(),
            [&](const char* key) { return it.key() == key; });
        if (!known) spdlog::warn("{}: 未知字段 '{}'", field, it.key());
    }
}

int unitTypeFromName(const std::string& name) {
    for (int i = 0; i < kArmyTypeCount; ++i) {
        if (armyTypeName(static_cast<ArmyType>(i)) == name) return i;
    }
    return -1;
}

bool secondsToTicks(double seconds, double tickRate, const std::string& field,
                    std::uint64_t& ticks, std::string* error) {
    if (!std::isfinite(seconds) || seconds <= 0.0 || !std::isfinite(tickRate)
        || tickRate <= 0.0) {
        setError(error, field + ": 应为有限正数");
        return false;
    }
    const double product = std::ceil(seconds * tickRate);
    constexpr double kUint64Limit = 18446744073709551616.0;  // 2^64
    if (!std::isfinite(product) || product < 1.0 || product >= kUint64Limit) {
        setError(error, field + ": 时长超出支持的 tick 范围");
        return false;
    }
    ticks = static_cast<std::uint64_t>(product);
    return true;
}

bool parseOptionalDuration(const Json& object, const char* key, const std::string& field,
                           double tickRate, std::optional<double>& seconds,
                           std::uint64_t& ticks, std::string* error) {
    const auto it = object.find(key);
    if (it == object.end()) return true;
    if (!it->is_number()) {
        setError(error, field + "." + key + ": 应为有限正数");
        return false;
    }
    const double value = it->get<double>();
    if (!secondsToTicks(value, tickRate, field + "." + key, ticks, error)) return false;
    seconds = value;
    return true;
}

bool parseObjective(const Json& root, double tickRate, CampaignObjective& out,
                    const std::string& field, std::string* error) {
    if (!root.is_object()) {
        setError(error, field + ": 应为对象");
        return false;
    }
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (it.key().starts_with('_')) continue;
        const bool known =
            it.key() == "type" || it.key() == "description"
            || it.key() == "timeLimitSeconds" || it.key() == "durationSeconds"
            || it.key() == "targetFaction" || it.key() == "cityAnchor"
            || it.key() == "cityAnchors";
        if (!known) {
            setError(error, field + "." + it.key() + ": 未知目标字段");
            return false;
        }
    }
    std::string type;
    if (!requireString(root, "type", field, type, true, error)
        || !requireString(root, "description", field, out.description, true, error)) {
        return false;
    }
    if (!objectiveTypeFromName(type, out.type)) {
        setError(error, field + ".type: 未知目标类型 '" + type + "'");
        return false;
    }
    if (!parseOptionalDuration(root, "timeLimitSeconds", field, tickRate,
                               out.timeLimitSeconds, out.timeLimitTicks, error)
        || !parseOptionalDuration(root, "durationSeconds", field, tickRate,
                                  out.durationSeconds, out.durationTicks, error)) {
        return false;
    }
    const bool hasTarget = root.contains("targetFaction");
    const bool hasCityAnchor = root.contains("cityAnchor");
    const bool hasCityAnchors = root.contains("cityAnchors");
    const bool hasCity = hasCityAnchor || hasCityAnchors;
    int targetFaction = -1;
    int cityAnchor = -1;
    if (hasTarget) {
        if (!requiredInt(root, "targetFaction", field, targetFaction, error)) return false;
        out.targetFaction = targetFaction;
    }
    if (hasCityAnchor && hasCityAnchors) {
        setError(error,
                 field + ".cityAnchors: 不能与 cityAnchor 同时使用");
        return false;
    }
    if (hasCityAnchor) {
        if (!requiredInt(root, "cityAnchor", field, cityAnchor, error)) return false;
        out.cityAnchors.push_back(cityAnchor);
    }
    if (hasCityAnchors) {
        const Json& anchors = root["cityAnchors"];
        if (!anchors.is_array()) {
            setError(error, field + ".cityAnchors: 应为整数数组");
            return false;
        }
        if (anchors.empty()) {
            setError(error, field + ".cityAnchors: 至少需要一个城市锚点");
            return false;
        }
        std::unordered_set<int> seen;
        for (std::size_t i = 0; i < anchors.size(); ++i) {
            int anchor = -1;
            if (!anchors[i].is_number_integer()) {
                setError(error, field + ".cityAnchors[" + std::to_string(i)
                                   + "]: 应为整数");
                return false;
            }
            if (!jsonInt32(anchors[i], anchor)) {
                setError(error, field + ".cityAnchors[" + std::to_string(i)
                                   + "]: 整数超出 signed 32-bit 范围: "
                                   + anchors[i].dump());
                return false;
            }
            if (seen.insert(anchor).second) out.cityAnchors.push_back(anchor);
        }
    }

    switch (out.type) {
        case CampaignObjectiveType::Unify:
            if (out.durationSeconds) {
                setError(error, field + ".durationSeconds: 不适用于目标类型 unify");
                return false;
            }
            if (hasTarget) {
                setError(error, field + ".targetFaction: 不适用于目标类型 unify");
                return false;
            }
            if (hasCity) {
                setError(error, field
                                   + (hasCityAnchors ? ".cityAnchors" : ".cityAnchor")
                                   + ": 不适用于目标类型 unify");
                return false;
            }
            break;
        case CampaignObjectiveType::Survive:
            if (!out.durationSeconds) {
                setError(error, field + ".durationSeconds: 目标类型 survive 需要该字段");
                return false;
            }
            if (out.timeLimitSeconds) {
                setError(error,
                         field + ".timeLimitSeconds: 不适用于目标类型 survive");
                return false;
            }
            if (hasTarget) {
                setError(error, field + ".targetFaction: 不适用于目标类型 survive");
                return false;
            }
            if (hasCity) {
                setError(error, field
                                   + (hasCityAnchors ? ".cityAnchors" : ".cityAnchor")
                                   + ": 不适用于目标类型 survive");
                return false;
            }
            break;
        case CampaignObjectiveType::Eliminate:
        case CampaignObjectiveType::Rescue:
            if (!hasTarget) {
                setError(error, field + ".targetFaction: 目标类型 "
                                   + objectiveTypeName(out.type) + " 需要该字段");
                return false;
            }
            if (out.durationSeconds) {
                setError(error, field + ".durationSeconds: 不适用于目标类型 "
                                   + objectiveTypeName(out.type));
                return false;
            }
            if (hasCity) {
                setError(error, field
                                   + (hasCityAnchors ? ".cityAnchors" : ".cityAnchor")
                                   + ": 不适用于目标类型 "
                                   + objectiveTypeName(out.type));
                return false;
            }
            break;
        case CampaignObjectiveType::CaptureCity:
            if (!hasCity) {
                setError(error, field
                                   + ".cityAnchors: 目标类型 captureCity 至少需要该字段"
                                     "（为兼容旧内容仍接受 cityAnchor）");
                return false;
            }
            if (out.durationSeconds) {
                setError(error,
                         field + ".durationSeconds: 不适用于目标类型 captureCity");
                return false;
            }
            if (hasTarget) {
                setError(error,
                         field + ".targetFaction: 不适用于目标类型 captureCity");
                return false;
            }
            break;
    }
    return true;
}

bool factionParticipates(const ScenarioDefinition& scenario, int factionId) {
    return std::any_of(scenario.factions.begin(), scenario.factions.end(),
                       [&](const ScenarioFaction& faction) { return faction.id == factionId; });
}

int allianceFor(const ScenarioDefinition& scenario, int factionId) {
    for (std::size_t i = 0; i < scenario.alliances.size(); ++i) {
        if (std::find(scenario.alliances[i].begin(), scenario.alliances[i].end(), factionId)
            != scenario.alliances[i].end()) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::optional<int> cityOwnerAtAnchor(const ScenarioDefinition& scenario, const Config& config,
                                     int anchor) {
    Map map;
    map.configureCanonical(scenario.mapDefinition.tiling, scenario.mapDefinition.cols,
                           scenario.mapDefinition.rows);
    map.setCityConfig(config.city);
    std::string error;
    if (!map.loadFromDefinition(scenario.mapDefinition, &error)) return std::nullopt;
    std::vector<int> owners(static_cast<std::size_t>(map.cellCount()), 0);
    for (const ScenarioFaction& faction : scenario.factions) {
        for (int cell : faction.cells) {
            if (cell >= 0 && cell < map.cellCount()) owners[static_cast<std::size_t>(cell)] = faction.id;
        }
    }
    for (const City& city : map.cities()) {
        if (city.baseIndex != anchor) continue;
        int owner = 0;
        for (int cell : map.cityCells(city)) {
            const int value = owners[static_cast<std::size_t>(cell)];
            if (value == 0) return std::nullopt;
            if (owner == 0) owner = value;
            if (owner != value) return std::nullopt;
        }
        return owner;
    }
    return std::nullopt;
}

bool validateScenario(const Config& config, ScenarioDefinition& scenario,
                      const std::string& field, bool allowFingerprintMismatch,
                      ScenarioEditValidation* validation, std::string* error) {
    const bool collectEditorDiagnostics = validation != nullptr && allowFingerprintMismatch;
    const auto report = [&](const std::string& issue) {
        if (validation) validation->warnings.push_back(issue);
        if (collectEditorDiagnostics) return true;
        setError(error, issue);
        return false;
    };
    if (!scenario.mapDefinition.validate(error)) {
        if (error) *error = field + ".map: 底图校验失败: " + *error;
        return false;
    }
    std::string fingerprintError;
    const std::string fingerprint =
        computeMapFingerprint(scenario.mapDefinition, config, &fingerprintError);
    if (fingerprint.empty()) {
        setError(error, field + ".mapFingerprint: " + fingerprintError);
        return false;
    }
    if (validation) {
        validation->storedMapFingerprint = scenario.mapFingerprint;
        validation->currentMapFingerprint = fingerprint;
        validation->fingerprintMismatch = fingerprint != scenario.mapFingerprint;
        validation->warnings.clear();
        if (validation->fingerprintMismatch) {
            if (!report(field + ".mapFingerprint: 底图内容已变化（保存值 "
                        + scenario.mapFingerprint + "，当前值 " + fingerprint
                        + "）；请检查旧索引后明确重绑再保存"))
                return false;
        }
    }
    if (fingerprint != scenario.mapFingerprint && validation == nullptr
        && !allowFingerprintMismatch) {
        setError(error, field + ".mapFingerprint: 底图摘要不匹配（当前 " + fingerprint
                           + "，文件记录 " + scenario.mapFingerprint + "）");
        return false;
    }

    const int cellCount = static_cast<int>(scenario.mapDefinition.terrain.size());
    std::vector<int> owners(static_cast<std::size_t>(cellCount), 0);
    std::unordered_set<int> participants;
    for (std::size_t i = 0; i < scenario.factions.size(); ++i) {
        ScenarioFaction& faction = scenario.factions[i];
        const std::string at = field + ".factions[" + std::to_string(i) + "]";
        if (faction.id <= 0 || faction.id >= static_cast<int>(config.factions.size())) {
            if (!report(at + ".id: 未知的已配置势力")) return false;
            continue;
        }
        if (!participants.insert(faction.id).second) {
            if (!report(at + ".id: 重复的势力 ID")) return false;
        }
        if (faction.economy && (!std::isfinite(*faction.economy) || *faction.economy < 0.0)) {
            if (!report(at + ".economy: 应为有限非负数")) return false;
        }
        if (faction.techPoints && (!std::isfinite(*faction.techPoints)
                                   || *faction.techPoints < 0.0)) {
            if (!report(at + ".techPoints: 应为有限非负数"))
                return false;
        }
        for (const auto& [techId, level] : faction.techLevels) {
            const int index = config.tech.techIndex(techId);
            if (index < 0) {
                if (!report(at + ".techLevels." + techId + ": 未知科技 ID"))
                    return false;
                continue;
            }
            const int maximum =
                static_cast<int>(config.tech.techs[static_cast<std::size_t>(index)].levels.size());
            if (level < 1 || level > maximum) {
                if (!report(at + ".techLevels." + techId + ": 等级超出 1.."
                            + std::to_string(maximum)))
                    return false;
            }
        }
        std::sort(faction.cells.begin(), faction.cells.end());
        if (std::adjacent_find(faction.cells.begin(), faction.cells.end()) != faction.cells.end()) {
            if (!report(at + ".cells: 重复的地块下标")) return false;
        }
        for (int cell : faction.cells) {
            if (cell < 0 || cell >= cellCount) {
                if (!report(at + ".cells: 地块下标超出范围: "
                            + std::to_string(cell)))
                    return false;
                continue;
            }
            if (!isLandTerrain(scenario.mapDefinition.terrain[static_cast<std::size_t>(cell)])) {
                if (!report(at + ".cells: 海格 " + std::to_string(cell)))
                    return false;
                continue;
            }
            if (owners[static_cast<std::size_t>(cell)] != 0) {
                if (!report(at + ".cells: 地块 " + std::to_string(cell)
                            + " 同时属于多个势力"))
                    return false;
                continue;
            }
            owners[static_cast<std::size_t>(cell)] = faction.id;
        }
    }
    Map map;
    map.configureCanonical(scenario.mapDefinition.tiling, scenario.mapDefinition.cols,
                           scenario.mapDefinition.rows);
    map.setCityConfig(config.city);
    std::string mapError;
    if (!map.loadFromDefinition(scenario.mapDefinition, &mapError)) {
        setError(error, field + ".map: 底图加载失败: " + mapError);
        return false;
    }
    std::map<int, int> cityOwners;
    for (const City& city : map.cities()) {
        int owner = 0;
        for (int cell : map.cityCells(city)) {
            const int value = owners[static_cast<std::size_t>(cell)];
            if (value == 0) {
                if (owner != 0) {
                    if (!report(field + ": 城市锚点 "
                                + std::to_string(city.baseIndex)
                                + " 未完整指派势力"))
                        return false;
                    owner = 0;
                    break;
                }
                continue;
            }
            if (owner == 0) {
                owner = value;
            } else if (owner != value) {
                if (!report(field + ": 城市锚点 "
                            + std::to_string(city.baseIndex)
                            + " 的归属格分属多个势力"))
                    return false;
                owner = 0;
                break;
            }
        }
        cityOwners[city.baseIndex] = owner;
    }
    std::set<int> capitals;
    for (std::size_t i = 0; i < scenario.factions.size(); ++i) {
        const ScenarioFaction& faction = scenario.factions[i];
        const auto found = cityOwners.find(faction.capitalAnchor);
        if (found == cityOwners.end()) {
            if (!report(field + ".factions[" + std::to_string(i)
                        + "].capital: 锚点不对应任何城市"))
                return false;
            continue;
        }
        if (found->second != faction.id) {
            if (!report(field + ".factions[" + std::to_string(i)
                        + "].capital: 城市未完整属于该势力"))
                return false;
            continue;
        }
        if (!capitals.insert(faction.capitalAnchor).second) {
            if (!report(field + ".factions: 多个势力使用了同一座首都"))
                return false;
        }
    }
    std::unordered_set<int> allied;
    for (std::size_t i = 0; i < scenario.alliances.size(); ++i) {
        for (int factionId : scenario.alliances[i]) {
            if (!participants.contains(factionId)) {
                if (!report(field + ".alliances: 非参战势力 "
                            + std::to_string(factionId)))
                    return false;
                continue;
            }
            if (!allied.insert(factionId).second) {
                if (!report(field + ".alliances: 势力同时属于多个联盟组"))
                    return false;
            }
        }
    }
    if (scenario.units.size() > static_cast<std::size_t>(config.sim.maxArmyGuard)) {
        if (!report(field + ".units: 超出模拟容量")) return false;
    }
    for (std::size_t i = 0; i < scenario.units.size(); ++i) {
        const ScenarioUnit& unit = scenario.units[i];
        const std::string at = field + ".units[" + std::to_string(i) + "]";
        if (!participants.contains(unit.faction)) {
            if (!report(at + ".faction: 不是初始局势的参战势力")) return false;
        }
        if (unit.type < 0 || unit.type >= kArmyTypeCount) {
            if (!report(at + ".type: 未知兵种")) return false;
        }
        if (unit.cell < 0 || unit.cell >= cellCount
            || !isLandTerrain(scenario.mapDefinition.terrain[
                   static_cast<std::size_t>(unit.cell)])) {
            if (!report(at + ".cell: 初始兵必须位于范围内的陆地格"))
                return false;
            continue;
        }
        if (unit.facingRad && !std::isfinite(*unit.facingRad)) {
            if (!report(at + ".facingRad: 应为有限数值")) return false;
        }
    }
    if (collectEditorDiagnostics && error) error->clear();
    return true;
}

bool parseScenarioFile(const std::string& path, const std::string& mapDirectory,
                       const Config& config, ScenarioDefinition& out,
                       bool allowFingerprintMismatch,
                       ScenarioEditValidation* validation, std::string* error) {
    Json root;
    if (!readJsoncFile(path, root, error)) return false;
    warnUnknownKeys(root, path,
                    {"format", "version", "map", "mapFingerprint", "factions",
                     "alliances", "units"});
    std::string format;
    if (!requireString(root, "format", path, format, true, error)) return false;
    if (format != "landwar.scenario") {
        setError(error, path + ".format: 应为 'landwar.scenario'");
        return false;
    }
    const auto version = root.find("version");
    int scenarioVersion = 0;
    if (version == root.end() || !jsonInt32(*version, scenarioVersion)
        || scenarioVersion != kScenarioVersion) {
        setError(error, path + ".version: 应为 1");
        return false;
    }
    ScenarioDefinition parsed;
    parsed.path = path;
    if (!requireString(root, "map", path, parsed.mapPath, true, error)
        || !safeRelativePath(parsed.mapPath, ".landmap", path + ".map", error)
        || !requireString(root, "mapFingerprint", path, parsed.mapFingerprint, true, error)) {
        return false;
    }
    if (parsed.mapFingerprint.size() != 16
        || std::any_of(parsed.mapFingerprint.begin(), parsed.mapFingerprint.end(),
                       [](unsigned char c) {
                           return !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
                       })) {
        setError(error, path + ".mapFingerprint: 应为 16 位小写十六进制摘要");
        return false;
    }
    std::string mapFile;
    if (!resolveContentPath(mapDirectory, parsed.mapPath, ".landmap", path + ".map", mapFile,
                            error)) {
        return false;
    }
    if (!requireFile(mapFile, path + ".map", error)
        || !MapDefinition::loadFromFile(mapFile, parsed.mapDefinition, error)) {
        return false;
    }

    const auto factions = root.find("factions");
    if (factions == root.end() || !factions->is_array() || factions->empty()) {
        setError(error, path + ".factions: 应为非空数组");
        return false;
    }
    for (std::size_t i = 0; i < factions->size(); ++i) {
        const Json& item = (*factions)[i];
        const std::string field = path + ".factions[" + std::to_string(i) + "]";
        if (!item.is_object()) {
            setError(error, field + ": 应为对象");
            return false;
        }
        warnUnknownKeys(item, field,
                        {"id", "cells", "capital", "economy", "techPoints", "techLevels"});
        ScenarioFaction faction;
        if (!requiredInt(item, "id", field, faction.id, error)
            || !requiredInt(item, "capital", field, faction.capitalAnchor, error)
            || !optionalNumber(item, "economy", field, faction.economy, true, error)
            || !optionalNumber(item, "techPoints", field, faction.techPoints, true, error)) {
            return false;
        }
        if (item.contains("cells")) {
            if (!item["cells"].is_array()) {
                setError(error, field + ".cells: 应为数组");
                return false;
            }
            for (std::size_t c = 0; c < item["cells"].size(); ++c) {
                int cell = 0;
                if (!item["cells"][c].is_number_integer()) {
                    setError(error, field + ".cells[" + std::to_string(c)
                                       + "]: 应为整数");
                    return false;
                }
                if (!jsonInt32(item["cells"][c], cell)) {
                    setError(error, field + ".cells[" + std::to_string(c)
                                       + "]: 整数超出 signed 32-bit 范围: "
                                       + item["cells"][c].dump());
                    return false;
                }
                faction.cells.push_back(cell);
            }
        }
        if (item.contains("techLevels")) {
            if (!item["techLevels"].is_object()) {
                setError(error, field + ".techLevels: 应为对象");
                return false;
            }
            for (auto it = item["techLevels"].begin(); it != item["techLevels"].end(); ++it) {
                int level = 0;
                if (!it.value().is_number_integer()) {
                    setError(error, field + ".techLevels." + it.key() + ": 应为整数");
                    return false;
                }
                if (!jsonInt32(it.value(), level)) {
                    setError(error, field + ".techLevels." + it.key()
                                       + ": 整数超出 signed 32-bit 范围: "
                                       + it.value().dump());
                    return false;
                }
                faction.techLevels.emplace_back(it.key(), level);
            }
            std::sort(faction.techLevels.begin(), faction.techLevels.end());
        }
        parsed.factions.push_back(std::move(faction));
    }
    if (root.contains("alliances")) {
        if (!root["alliances"].is_array()) {
            setError(error, path + ".alliances: 应为数组");
            return false;
        }
        for (std::size_t g = 0; g < root["alliances"].size(); ++g) {
            if (!root["alliances"][g].is_array()) {
                setError(error, path + ".alliances[" + std::to_string(g)
                                   + "]: 应为数组");
                return false;
            }
            std::vector<int> group;
            const Json& members = root["alliances"][g];
            for (std::size_t memberIndex = 0; memberIndex < members.size(); ++memberIndex) {
                const Json& member = members[memberIndex];
                int factionId = 0;
                if (!member.is_number_integer()) {
                    setError(error, path + ".alliances[" + std::to_string(g) + "]["
                                       + std::to_string(memberIndex)
                                       + "]: 应为整数势力 ID");
                    return false;
                }
                if (!jsonInt32(member, factionId)) {
                    setError(error, path + ".alliances[" + std::to_string(g) + "]["
                                       + std::to_string(memberIndex)
                                       + "]: 整数超出 signed 32-bit 范围: "
                                       + member.dump());
                    return false;
                }
                group.push_back(factionId);
            }
            parsed.alliances.push_back(std::move(group));
        }
    }
    if (root.contains("units")) {
        if (!root["units"].is_array()) {
            setError(error, path + ".units: 应为数组");
            return false;
        }
        for (std::size_t i = 0; i < root["units"].size(); ++i) {
            const Json& item = root["units"][i];
            const std::string field = path + ".units[" + std::to_string(i) + "]";
            if (!item.is_object()) {
                setError(error, field + ": 应为对象");
                return false;
            }
            warnUnknownKeys(item, field, {"faction", "type", "cell", "facingRad"});
            ScenarioUnit unit;
            std::string type;
            if (!requiredInt(item, "faction", field, unit.faction, error)
                || !requireString(item, "type", field, type, true, error)
                || !requiredInt(item, "cell", field, unit.cell, error)) {
                return false;
            }
            unit.type = unitTypeFromName(type);
            if (unit.type < 0 && validation == nullptr) {
                setError(error, field + ".type: 未知兵种 '" + type + "'");
                return false;
            }
            if (!optionalNumber(item, "facingRad", field, unit.facingRad, false, error))
                return false;
            parsed.units.push_back(unit);
        }
    }
    if (!validateScenario(config, parsed, path, allowFingerprintMismatch, validation, error))
        return false;
    out = std::move(parsed);
    return true;
}

bool parseLevelFile(const std::string& path, const std::string& scenarioDirectory,
                    const std::string& mapDirectory, const Config& config,
                    CampaignLevelContent& out, std::string* error) {
    out.level.path = path;
    Json root;
    if (!readJsoncFile(path, root, error)) return false;
    warnUnknownKeys(root, path,
                    {"format", "version", "id", "name", "description", "cover",
                     "scenario", "seed", "objective",
                     "npcTechOrder", "prerequisites"});
    std::string format;
    if (!requireString(root, "format", path, format, true, error)) return false;
    if (format != "landwar.level") {
        setError(error, path + ".format: 应为 'landwar.level'");
        return false;
    }
    const auto version = root.find("version");
    int levelVersion = 0;
    if (version == root.end() || !jsonInt32(*version, levelVersion)
        || levelVersion != kLevelVersion) {
        setError(error, path + ".version: 应为 1");
        return false;
    }
    CampaignLevel& level = out.level;
    if (!requireString(root, "id", path, level.id, true, error)
        || !requireString(root, "name", path, level.name, true, error)
        || !requireString(root, "description", path, level.description, true, error)
        || !requireString(root, "scenario", path, level.scenarioPath, true, error)
        || !safeRelativePath(level.scenarioPath, ".jsonc", path + ".scenario", error)) {
        return false;
    }
    const auto seed = root.find("seed");
    if (seed == root.end() || !seed->is_number_unsigned()
        || seed->get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max()) {
        setError(error, path + ".seed: 应为无符号 32 位整数");
        return false;
    }
    level.seed = seed->get<std::uint32_t>();
    if (root.contains("cover")) {
        if (!root["cover"].is_string()) {
            setError(error, path + ".cover: 应为字符串");
            return false;
        }
        level.cover = root["cover"].get<std::string>();
        if (!level.cover.empty()) {
            std::string coverPath;
            if (!resolveContentPath(kAssetDataDir, level.cover, "", path + ".cover", coverPath,
                                    error)) {
                return false;
            }
            std::string coverError;
            if (!requireFile(coverPath, path + ".cover", &coverError)) {
                spdlog::warn("{}: 封面文件缺失，将使用地图缩略图", path);
            }
        }
    }
    const auto objective = root.find("objective");
    if (objective == root.end()
        || !parseObjective(*objective, config.sim.tickRate, level.objective,
                           path + ".objective", error)) {
        if (objective == root.end()) setError(error, path + ".objective: 缺少必填字段");
        return false;
    }
    if (root.contains("prerequisites")) {
        if (!root["prerequisites"].is_array()) {
            setError(error, path + ".prerequisites: 应为数组");
            return false;
        }
        for (const Json& value : root["prerequisites"]) {
            if (!value.is_string() || value.get_ref<const std::string&>().empty()) {
                setError(error, path + ".prerequisites: 应为非空关卡 ID");
                return false;
            }
            level.prerequisites.push_back(value.get<std::string>());
        }
    }

    std::string scenarioFile;
    if (!resolveContentPath(scenarioDirectory, level.scenarioPath, ".jsonc",
                            path + ".scenario", scenarioFile, error)) {
        return false;
    }
    if (!requireFile(scenarioFile, path + ".scenario", error)
        || !parseScenarioFile(scenarioFile, mapDirectory, config, out.scenario, false, nullptr,
                              error)) {
        return false;
    }
    if (!factionParticipates(out.scenario, kCampaignPlayerFaction)) {
        setError(error, path + ".scenario: 初始局势必须包含玩家势力 1");
        return false;
    }
    const int playerAlliance = allianceFor(out.scenario, kCampaignPlayerFaction);
    if (level.objective.targetFaction) {
        if (!factionParticipates(out.scenario, *level.objective.targetFaction)) {
            setError(error, path + ".objective.targetFaction: 不是初始局势的参战势力");
            return false;
        }
        const int targetAlliance = allianceFor(out.scenario, *level.objective.targetFaction);
        if (level.objective.type == CampaignObjectiveType::Eliminate
            && (*level.objective.targetFaction == kCampaignPlayerFaction
                || (targetAlliance >= 0 && targetAlliance == playerAlliance))) {
            setError(error, path + ".objective.targetFaction: 歼灭目标属于玩家一方");
            return false;
        }
        if (level.objective.type == CampaignObjectiveType::Rescue
            && (*level.objective.targetFaction == kCampaignPlayerFaction || playerAlliance < 0
                || targetAlliance != playerAlliance)) {
            setError(error, path + ".objective.targetFaction: 营救目标必须是盟友");
            return false;
        }
    }
    if (level.objective.type == CampaignObjectiveType::CaptureCity) {
        if (level.objective.cityAnchors.empty()) {
            setError(error, path + ".objective.cityAnchors: 缺少必填字段");
            return false;
        }
        bool allPlayerSide = true;
        for (int anchor : level.objective.cityAnchors) {
            const std::optional<int> owner = cityOwnerAtAnchor(out.scenario, config, anchor);
            if (!owner) {
                setError(error, path + ".objective.cityAnchors: 锚点 "
                                   + std::to_string(anchor)
                                   + " 未对应完整指派势力的城市");
                return false;
            }
            const int ownerAlliance = allianceFor(out.scenario, *owner);
            const bool alreadyPlayerSide =
                *owner == kCampaignPlayerFaction
                || (playerAlliance >= 0 && ownerAlliance == playerAlliance);
            if (!alreadyPlayerSide) allPlayerSide = false;
        }
        if (allPlayerSide) {
            setError(error, path
                               + ".objective.cityAnchors: 所有目标城市在开局时已属于玩家一方");
            return false;
        }
    }
    if (level.objective.type == CampaignObjectiveType::Unify) {
        bool allAllied = true;
        for (const ScenarioFaction& faction : out.scenario.factions) {
            if (faction.id == kCampaignPlayerFaction) continue;
            const int alliance = allianceFor(out.scenario, faction.id);
            if (playerAlliance < 0 || alliance != playerAlliance) {
                allAllied = false;
                break;
            }
        }
        if (allAllied) {
            setError(error, path + ".objective: 开局时所有参战势力已属于玩家一方");
            return false;
        }
    }
    if (root.contains("npcTechOrder")) {
        if (!root["npcTechOrder"].is_object()) {
            setError(error, path + ".npcTechOrder: 应为对象");
            return false;
        }
        for (auto it = root["npcTechOrder"].begin(); it != root["npcTechOrder"].end(); ++it) {
            int factionId = 0;
            const auto result =
                std::from_chars(it.key().data(), it.key().data() + it.key().size(), factionId);
            if (result.ec != std::errc{} || result.ptr != it.key().data() + it.key().size()
                || !factionParticipates(out.scenario, factionId)
                || factionId == kCampaignPlayerFaction) {
                setError(error, path + ".npcTechOrder." + it.key()
                                   + ": 键必须是初始局势中的非玩家势力 ID");
                return false;
            }
            if (!it.value().is_array()) {
                setError(error, path + ".npcTechOrder." + it.key() + ": 应为数组");
                return false;
            }
            std::vector<int> order;
            for (const Json& tech : it.value()) {
                if (!tech.is_string()) {
                    setError(error, path + ".npcTechOrder." + it.key()
                                       + ": 应为科技 ID 字符串数组");
                    return false;
                }
                const int index = config.tech.techIndex(tech.get<std::string>());
                if (index < 0) {
                    setError(error, path + ".npcTechOrder." + it.key()
                                       + ": 未知科技 '" + tech.get<std::string>() + "'");
                    return false;
                }
                order.push_back(index);
            }
            level.npcTechOrder.emplace_back(factionId, std::move(order));
        }
        std::sort(level.npcTechOrder.begin(), level.npcTechOrder.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    return true;
}

bool findCycle(const CampaignLibrary& library,
               const std::unordered_map<std::string, int>& byId, std::string& cycle) {
    const auto& levels = library.levels();
    std::vector<int> state(levels.size(), 0);
    std::vector<int> stack;
    std::function<bool(int)> visit = [&](int index) {
        state[static_cast<std::size_t>(index)] = 1;
        stack.push_back(index);
        for (const std::string& prerequisite :
             levels[static_cast<std::size_t>(index)].level.prerequisites) {
            const auto found = byId.find(prerequisite);
            if (found == byId.end()) continue;
            const int target = found->second;
            if (state[static_cast<std::size_t>(target)] == 1) {
                const auto begin = std::find(stack.begin(), stack.end(), target);
                for (auto it = begin; it != stack.end(); ++it) {
                    if (it != begin) cycle += " -> ";
                    cycle += levels[static_cast<std::size_t>(*it)].level.id;
                }
                cycle += " -> " + levels[static_cast<std::size_t>(target)].level.id;
                return true;
            }
            if (state[static_cast<std::size_t>(target)] == 0 && visit(target)) return true;
        }
        stack.pop_back();
        state[static_cast<std::size_t>(index)] = 2;
        return false;
    };
    for (std::size_t i = 0; i < levels.size(); ++i)
        if (state[i] == 0 && visit(static_cast<int>(i))) return true;
    return false;
}

}  // namespace

const char* objectiveTypeName(CampaignObjectiveType type) {
    switch (type) {
        case CampaignObjectiveType::Unify: return "unify";
        case CampaignObjectiveType::Survive: return "survive";
        case CampaignObjectiveType::Eliminate: return "eliminate";
        case CampaignObjectiveType::Rescue: return "rescue";
        case CampaignObjectiveType::CaptureCity: return "captureCity";
    }
    return "";
}

bool objectiveTypeFromName(const std::string& name, CampaignObjectiveType& out) {
    for (int i = 0; i <= static_cast<int>(CampaignObjectiveType::CaptureCity); ++i) {
        const auto type = static_cast<CampaignObjectiveType>(i);
        if (name == objectiveTypeName(type)) {
            out = type;
            return true;
        }
    }
    return false;
}

std::string computeMapFingerprint(const MapDefinition& definition, const Config& config,
                                  std::string* error) {
    if (!definition.validate(error)) return {};
    Map map;
    map.configureCanonical(definition.tiling, definition.cols, definition.rows);
    map.setCityConfig(config.city);
    std::string mapError;
    if (!map.loadFromDefinition(definition, &mapError)) {
        setError(error, mapError);
        return {};
    }
    std::vector<std::pair<int, std::vector<int>>> cities;
    for (const City& city : map.cities()) {
        std::vector<int> cells = map.cityCells(city);
        std::sort(cells.begin(), cells.end());
        cities.emplace_back(city.baseIndex, std::move(cells));
    }
    std::sort(cities.begin(), cities.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    Json occupancy = Json::array();
    for (const auto& [anchor, cells] : cities) occupancy.push_back(Json::array({anchor, cells}));
    const std::uint64_t hash = fnv1a64(definition.toJson() + "\n" + occupancy.dump());
    char text[17]{};
    std::snprintf(text, sizeof(text), "%016llx",
                  static_cast<unsigned long long>(hash));
    return text;
}

bool loadScenario(const std::string& path, const Config& config, ScenarioDefinition& out,
                  std::string* error, const std::string& mapDirectory) {
    return parseScenarioFile(path, mapDirectory, config, out, false, nullptr, error);
}

bool loadScenarioForEditing(const std::string& path, const Config& config,
                            ScenarioDefinition& out,
                            ScenarioEditValidation* validation,
                            std::string* error,
                            const std::string& mapDirectory) {
    if (validation) *validation = ScenarioEditValidation{};
    return parseScenarioFile(path, mapDirectory, config, out, true, validation, error);
}

bool validateScenarioForEditing(const Config& config, ScenarioDefinition& scenario,
                                bool requireCurrentMapFingerprint,
                                ScenarioEditValidation* validation,
                                std::string* error) {
    if (validation) *validation = ScenarioEditValidation{};
    const std::string field = scenario.path.empty() ? "scenario" : scenario.path;
    return validateScenario(config, scenario, field, !requireCurrentMapFingerprint,
                            validation, error);
}

bool CampaignLibrary::load(const Config& config, const std::string& levelDirectory,
                           const std::string& scenarioDirectory,
                           const std::string& mapDirectory, std::string* error) {
    const std::vector<std::string> files = enumerateFiles(levelDirectory, ".jsonc");
    if (files.empty()) {
        setError(error, levelDirectory + ": 未找到 .jsonc 关卡文件");
        return false;
    }
    return loadFromFiles(config, files, scenarioDirectory, mapDirectory, error);
}

bool CampaignLibrary::loadFromFiles(const Config& config,
                                    const std::vector<std::string>& levelFiles,
                                    const std::string& scenarioDirectory,
                                    const std::string& mapDirectory,
                                    std::string* error) {
    levels_.clear();
    graphError_.clear();
    for (const std::string& file : levelFiles) {
        CampaignLevelContent content;
        std::string parseError;
        if (!parseLevelFile(file, scenarioDirectory, mapDirectory, config, content,
                            &parseError)) {
            content.level.loadError = parseError;
            if (content.level.id.empty()) content.level.id = baseName(file);
            if (content.level.name.empty()) content.level.name = content.level.id;
            spdlog::error("关卡文件 '{}' 加载失败: {}", file, parseError);
        }
        levels_.push_back(std::move(content));
    }
    validateGraph();
    if (!graphError_.empty()) {
        if (error) *error = graphError_;
    }
    return true;
}

const CampaignLevelContent* CampaignLibrary::find(const std::string& id) const {
    const auto it = std::find_if(levels_.begin(), levels_.end(),
                                 [&](const CampaignLevelContent& item) {
                                     return item.level.id == id;
                                 });
    return it == levels_.end() ? nullptr : &*it;
}

CampaignLevelContent* CampaignLibrary::find(const std::string& id) {
    const auto it = std::find_if(levels_.begin(), levels_.end(),
                                 [&](const CampaignLevelContent& item) {
                                     return item.level.id == id;
                                 });
    return it == levels_.end() ? nullptr : &*it;
}

void CampaignLibrary::validateGraph() {
    std::unordered_map<std::string, int> byId;
    for (std::size_t i = 0; i < levels_.size(); ++i) {
        const std::string& id = levels_[i].level.id;
        if (id.empty()) continue;
        const auto [it, inserted] = byId.emplace(id, static_cast<int>(i));
        if (!inserted) {
            if (!graphError_.empty()) graphError_ += "\n";
            graphError_ += levels_[i].level.path + ": 重复的关卡 ID '" + id + "'（另见 "
                           + levels_[static_cast<std::size_t>(it->second)].level.path + "）";
        }
    }
    for (const CampaignLevelContent& content : levels_) {
        std::set<std::string> seen;
        for (const std::string& prerequisite : content.level.prerequisites) {
            if (prerequisite == content.level.id) {
                if (!graphError_.empty()) graphError_ += "\n";
                graphError_ += content.level.path + ".prerequisites: 自循环 '"
                               + content.level.id + "'";
            }
            if (!seen.insert(prerequisite).second) {
                if (!graphError_.empty()) graphError_ += "\n";
                graphError_ += content.level.path + ".prerequisites: 重复的前置关卡 '"
                               + prerequisite + "'";
            }
            if (!byId.contains(prerequisite)) {
                if (!graphError_.empty()) graphError_ += "\n";
                graphError_ += content.level.path + ".prerequisites: 未知前置关卡 '"
                               + prerequisite + "'";
            }
        }
    }
    std::string cycle;
    if (findCycle(*this, byId, cycle)) {
        if (!graphError_.empty()) graphError_ += "\n";
        graphError_ += "prerequisites: 检测到关卡前置循环: " + cycle;
    }
}

std::vector<std::vector<std::string>> CampaignLibrary::layoutLayers() const {
    std::map<std::string, std::set<std::string>> prerequisites;
    std::map<std::string, std::set<std::string>> dependents;
    for (const CampaignLevelContent& content : levels_) {
        prerequisites[content.level.id];
        for (const std::string& prerequisite : content.level.prerequisites) {
            if (find(prerequisite) == nullptr) continue;
            prerequisites[content.level.id].insert(prerequisite);
            dependents[prerequisite].insert(content.level.id);
        }
    }
    std::vector<std::vector<std::string>> layers;
    std::set<std::string> remaining;
    for (const auto& [id, unused] : prerequisites) remaining.insert(id);
    while (!remaining.empty()) {
        std::vector<std::string> layer;
        for (const std::string& id : remaining)
            if (prerequisites[id].empty()) layer.push_back(id);
        if (layer.empty()) {
            layer.assign(remaining.begin(), remaining.end());
            layers.push_back(layer);
            break;
        }
        for (const std::string& id : layer) remaining.erase(id);
        for (const std::string& id : layer)
            for (const std::string& dependent : dependents[id])
                prerequisites[dependent].erase(id);
        layers.push_back(std::move(layer));
    }
    return layers;
}

bool buildCampaignSimulation(const CampaignLevelContent& content, const Config& config,
                             Simulation& out, std::string* error) {
    const CampaignLevel& level = content.level;
    if (!level.loadError.empty()) {
        setError(error, level.path + ": " + level.loadError);
        return false;
    }
    if (!factionParticipates(content.scenario, kCampaignPlayerFaction)) {
        setError(error, level.path + ".scenario: 初始局势必须包含玩家势力 1");
        return false;
    }
    Simulation simulation(config, level.seed);
    std::string failure;
    if (!simulation.initScenario(kCampaignPlayerFaction, content.scenario)) {
        failure = level.path + ": 初始局势初始化失败";
    }
    if (!failure.empty()) {
        setError(error, failure);
        return false;
    }
    for (const auto& [factionId, order] : level.npcTechOrder) {
        if (factionId > 0 && factionId < simulation.factionCount())
            simulation.faction(factionId).npcTechOrder = order;
    }
    out = std::move(simulation);
    return true;
}

}  // namespace lw
