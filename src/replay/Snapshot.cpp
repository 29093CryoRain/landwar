// Snapshot.cpp — Simulation 全状态 JSON 序列化/反序列化（Phase 6）。
// 序列化内容：config（完整，与 loadFromJson 对称）、map 网格/首都/城市注册表、factions 运行时状态、
// 回合顺序、待产兵队列、entt registry（兵 + 特效全部组件）、rng mt 状态、ttime、goSea 概率。
// 还原时用全新 registry + create(hint)：entt 在索引空闲时精确复刻实体 id（含回收的版本位）。
#include "replay/Snapshot.h"

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "core/Simulation.h"
#include "sim/components.h"
#include "world/Faction.h"
#include "world/Map.h"

namespace lw {

namespace {
using Json = nlohmann::json;

constexpr int kSnapshotVersion = 16;  // v16：建筑注册表 + 每势力建筑事项队列（建筑系统 §4.1）
                                      // v14：盟友 allianceId；v11：三种规则密铺统一使用周期块索引
                                      // v12：map.rivers（河流系统 §5.3）
                                      // v13：兵组件 moveCarry（过河停顿结转，二期反馈）

void setErr(std::string* err, const std::string& msg) {
    if (err) *err = msg;
}

bool validEntityId(std::uint32_t id);

Json serializeCityIconFits(const Config& config) {
    Json fits;
    fits["iconFitScale"] = Json::object();
    for (const auto& [tiling, levels] : config.render.city.iconFitScale) {
        for (const auto& [level, value] : levels)
            fits["iconFitScale"][tiling][std::to_string(level)] = value;
    }
    fits["iconFitOffsetY"] = Json::object();
    for (const auto& [tiling, offsets] : config.render.city.iconFitOffsetY) {
        auto& records = fits["iconFitOffsetY"][tiling] = Json::array();
        for (const auto& offset : offsets) {
            Json record = {{"iconLevel", offset.iconLevel},
                           {"variant", offset.variant},
                           {"bases", offset.bases},
                           {"value", offset.value}};
            records.push_back(std::move(record));
        }
    }
    return fits;
}

bool restoreCityIconFits(Config& config, const Json& fits, std::string* err) {
    if (!fits.is_object() || !fits.contains("iconFitScale")
        || !fits["iconFitScale"].is_object() || !fits.contains("iconFitOffsetY")
        || !fits["iconFitOffsetY"].is_object()) {
        setErr(err, "snapshot: bad city icon fits");
        return false;
    }

    config.render.city.iconFitScale.clear();
    for (auto it = fits["iconFitScale"].begin(); it != fits["iconFitScale"].end(); ++it) {
        if (!it.value().is_object()) {
            setErr(err, "snapshot: bad city icon fit scale");
            return false;
        }
        for (auto lv = it.value().begin(); lv != it.value().end(); ++lv) {
            if (!lv.value().is_number()) {
                setErr(err, "snapshot: bad city icon fit scale value");
                return false;
            }
            int level = 0;
            try {
                level = std::stoi(lv.key());
            } catch (...) {
                setErr(err, "snapshot: bad city icon fit level");
                return false;
            }
            if (level < 1 || level > 10) {
                setErr(err, "snapshot: city icon fit level out of range");
                return false;
            }
            config.render.city.iconFitScale[it.key()][level] = lv.value().get<double>();
        }
    }

    config.render.city.iconFitOffsetY.clear();
    for (auto it = fits["iconFitOffsetY"].begin(); it != fits["iconFitOffsetY"].end(); ++it) {
        if (!it.value().is_array()) {
            setErr(err, "snapshot: bad city icon offsets");
            return false;
        }
        for (const auto& record : it.value()) {
            if (!record.is_object() || !record.contains("iconLevel")
                || !record["iconLevel"].is_number() || !record.contains("variant")
                || !record["variant"].is_number() || !record.contains("bases")
                || !record["bases"].is_array() || !record.contains("value")
                || !record["value"].is_number()) {
                setErr(err, "snapshot: bad city icon offset record");
                return false;
            }
            Config::Render::City::IconFitOffsetY offset;
            offset.iconLevel = record["iconLevel"].get<int>();
            offset.variant = record["variant"].get<int>();
            offset.value = record["value"].get<double>();
            for (const auto& base : record["bases"]) {
                if (!base.is_number()) {
                    setErr(err, "snapshot: bad city icon offset base");
                    return false;
                }
                offset.bases.push_back(base.get<int>());
            }
            config.render.city.iconFitOffsetY[it.key()].push_back(std::move(offset));
        }
    }
    return true;
}

bool validateSnapshotShape(const Json& root, std::string* err) {
    const auto fail = [err](const std::string& message) {
        setErr(err, "snapshot: " + message);
        return false;
    };
    const auto objectMember = [&](const Json& object, const char* key, const char* path) {
        if (!object.contains(key) || !object.at(key).is_object())
            return fail(std::string("missing object ") + path);
        return true;
    };
    const auto arrayMember = [&](const Json& object, const char* key, const char* path) {
        if (!object.contains(key) || !object.at(key).is_array())
            return fail(std::string("missing array ") + path);
        return true;
    };
    const auto numberMember = [&](const Json& object, const char* key, const char* path) {
        if (!object.contains(key) || !object.at(key).is_number())
            return fail(std::string("missing number ") + path);
        return true;
    };
    const auto integerMember = [&](const Json& object, const char* key, const char* path) {
        if (!object.contains(key) || !object.at(key).is_number_integer())
            return fail(std::string("missing integer ") + path);
        return true;
    };
    const auto unsignedMember = [&](const Json& object, const char* key, const char* path) {
        if (!object.contains(key) || !object.at(key).is_number_unsigned())
            return fail(std::string("missing unsigned integer ") + path);
        return true;
    };

    if (!root.is_object()) return fail("root is not an object");
    if (!root.contains("version") || !root["version"].is_number_integer()
        || root["version"].get<int>() != kSnapshotVersion)
        return fail("unsupported version");
    for (const auto& [key, type, path] : std::initializer_list<std::tuple<const char*, int, const char*>>{
             {"config", 0, "config"}, {"map", 0, "map"}, {"rng", 0, "rng"},
             {"factions", 1, "factions"}, {"turnOrder", 1, "turnOrder"},
             {"selectedFactionIds", 1, "selectedFactionIds"},
             {"allianceIds", 1, "allianceIds"},
             {"pendingSpawns", 1, "pendingSpawns"}, {"registry", 0, "registry"},
             {"stats", 0, "stats"},
             {"cityIconFits", 0, "cityIconFits"}}) {
        if (type == 0) {
            if (!objectMember(root, key, path)) return false;
        } else if (!arrayMember(root, key, path)) {
            return false;
        }
    }
    if (!numberMember(root, "goSeaProbability", "goSeaProbability")
        || !unsignedMember(root, "tickCount", "tickCount")
        || !unsignedMember(root, "mapSeed", "mapSeed")
        || !unsignedMember(root, "nextEntityId", "nextEntityId")
        || !root.contains("unificationEmitted") || !root["unificationEmitted"].is_boolean())
        return false;

    const Json& config = root["config"];
    if (!objectMember(config, "map", "config.map") || !config.contains("units")
        || !config["units"].is_array() || !config.contains("factions")
        || !config["factions"].is_array())
        return fail("config shape mismatch");
    const size_t factionCount = config["factions"].size();
    if (factionCount < 2 || factionCount > static_cast<size_t>(kMaxFactionCount))
        return fail("invalid faction count");
    const Json& map = root["map"];
    if (!integerMember(map, "width", "map.width") || !integerMember(map, "height", "map.height")
        || map["width"].get<int>() <= 0 || map["height"].get<int>() <= 0)
        return fail("invalid map dimensions");
    for (const auto& key :
         {"capitalsX", "capitalsY", "capitalsB", "cells", "cities", "rivers", "buildings"})
        if (!arrayMember(map, key, (std::string("map.") + key).c_str())) return false;
    if (map["capitalsX"].size() != map["capitalsY"].size()
        || map["capitalsX"].size() != map["capitalsB"].size())
        return fail("capital arrays size mismatch");
    for (const auto& key : {"capitalsX", "capitalsY", "capitalsB"})
        for (const auto& value : map[key])
            if (!value.is_number_integer()) return fail(std::string("bad ") + key);
    for (const auto& cell : map["cells"]) {
        // 建筑 §2：格记录带 buildingId（v16 起为 5 元组）。
        if (!cell.is_array() || cell.size() != 5 || !cell[0].is_number_integer()
            || !cell[1].is_boolean() || !cell[2].is_boolean() || !cell[3].is_number_integer()
            || !cell[4].is_number_integer())
            return fail("bad map cell");
    }
    // 建筑注册表：{id,type,owner,cell,facing,counter}。
    for (const auto& b : map["buildings"]) {
        if (!b.is_array() || b.size() != 6) return fail("bad building record");
        for (int i = 0; i < 6; ++i)
            if (!b[static_cast<size_t>(i)].is_number()) return fail("bad building record value");
        if (!b[0].is_number_integer() || !b[1].is_number_integer() || !b[2].is_number_integer()
            || !b[3].is_number_integer() || !b[5].is_number_integer())
            return fail("bad building record integer");
    }
    for (const auto& city : map["cities"]) {
        if (!city.is_array() || city.size() != 12) return fail("bad city record");
        for (int i = 0; i < 12; ++i)
            if (!city[static_cast<size_t>(i)].is_number()) return fail("bad city record value");
    }
    // 河流系统 §5.3：map.rivers = [[cell,edge],...]（与地图文件同编码）。
    for (const auto& river : map["rivers"]) {
        if (!river.is_array() || river.size() != 2 || !river[0].is_number_integer()
            || !river[1].is_number_integer())
            return fail("bad map river record");
    }

    const Json& rng = root["rng"];
    if (!rng.contains("state") || !rng["state"].is_string())
        return fail("bad rng state");
    if (!rng.contains("seed") || !rng["seed"].is_number_unsigned()) return fail("bad rng seed");

    if (root["factions"].size() != factionCount)
        return fail("factions size mismatch");
    std::vector<bool> selected(static_cast<size_t>(factionCount), false);
    for (const auto& value : root["selectedFactionIds"]) {
        if (!value.is_number_integer() || value.get<int>() <= 0
            || value.get<int>() >= static_cast<int>(factionCount)
            || selected[static_cast<size_t>(value.get<int>())])
            return fail("bad selected faction list");
        selected[static_cast<size_t>(value.get<int>())] = true;
    }
    for (const auto& faction : root["factions"]) {
        if (!faction.is_object()) return fail("bad faction record");
        for (const auto& key : {"id", "selected", "alive", "aiId", "color", "cityCount", "landCount",
                                "numArmyProduced", "economy", "economyRate", "techRate",
                                "maxCityLevel", "freeArmyChance", "spawnAngle", "spawnAngleSet",
                                "capital", "armyCost", "producedCost",
                                "unitPreference", "cityIds", "tech",
                                "buildingCount", "buildingCost", "buildingProducedCost",
                                "buildingPreference", "buildQueue"}) {
            if (!faction.contains(key)) return fail(std::string("missing faction.") + key);
        }
        if (!faction["id"].is_number_integer()
            || faction["id"].get<int>() < 0
            || faction["id"].get<int>() >= static_cast<int>(factionCount)
            || !faction["selected"].is_boolean()
            || faction["selected"].get<bool>()
                   != selected[static_cast<size_t>(faction["id"].get<int>())]
            || !faction["alive"].is_boolean()
            || !faction["aiId"].is_number_integer() || !faction["color"].is_array()
            || !faction["economyRate"].is_number() || !faction["techRate"].is_number()
            || !faction["maxCityLevel"].is_number() || !faction["spawnAngle"].is_number()
            || !faction["spawnAngleSet"].is_boolean()
            || faction["color"].size() != 3 || !faction["capital"].is_object()
            || !faction["armyCost"].is_array() || faction["armyCost"].size() != kArmyTypeCount
            || !faction["producedCost"].is_array()
            || faction["producedCost"].size() != kArmyTypeCount
            || !faction["unitPreference"].is_array()
            || faction["unitPreference"].size() != kArmyTypeCount
            || !faction["cityIds"].is_array() || !faction["tech"].is_object())
            return fail("bad faction record");
        for (const auto& key : {"armyCost", "producedCost", "unitPreference"})
            for (const auto& value : faction[key])
                if (!value.is_number()) return fail(std::string("bad faction ") + key);
        // 建筑 §4.1：队列/建筑数/建筑造价数组（长度 = 建筑类型数；队列项 = 4 元组）。
        if (!faction["buildQueue"].is_array() || !faction["buildingCount"].is_number_integer())
            return fail("bad faction buildQueue");
        for (const auto& order : faction["buildQueue"]) {
            if (!order.is_array() || order.size() != 4) return fail("bad build order record");
            for (size_t i = 0; i < order.size(); ++i)
                if (i != 3 && !order[i].is_number_integer())
                    return fail("bad build order integer");
            if (!order[3].is_number()) return fail("bad build order facing");
        }
        for (const auto& key : {"buildingCost", "buildingProducedCost", "buildingPreference"}) {
            const Json& arr = faction[key];
            if (!arr.is_array() || arr.size() != static_cast<size_t>(kBuildingTypeCount))
                return fail(std::string("bad faction ") + key);
            for (const auto& value : arr)
                if (!value.is_number()) return fail(std::string("bad ") + key + " value");
        }
        const Json& capital = faction["capital"];
        for (const auto& key : {"capitalCityId", "designatedCityId", "lostTick", "immediateRelocate"})
            if (!capital.contains(key)) return fail(std::string("missing capital.") + key);
        if (!capital["capitalCityId"].is_number_integer()
            || !capital["designatedCityId"].is_number_integer()
            || !capital["lostTick"].is_number_unsigned()
            || !capital["immediateRelocate"].is_boolean())
            return fail("bad capital state");
        const Json& tech = faction["tech"];
        if (!tech.contains("points") || !tech.contains("threshold") || !tech.contains("levels")
            || !tech.contains("pending") || !tech.contains("candidates")
            || !tech["points"].is_number() || !tech["threshold"].is_number()
            || !tech["levels"].is_array() || !tech["pending"].is_boolean()
            || !tech["candidates"].is_array())
            return fail("bad tech state");
    }

    // turnOrder 只覆盖本局拥有选项槽位的可玩势力；旧 options.json 可能少于当前配置
    // 的势力数量，因此允许长度小于等于配置可玩数量。
    if (root["turnOrder"].size() > factionCount - 1)
        return fail("turn order size mismatch");
    if (root["turnOrder"].size() != root["selectedFactionIds"].size())
        return fail("turn order and selected faction size mismatch");
    for (const auto& value : root["turnOrder"])
        if (!value.is_number_integer() || value.get<int>() < 0
            || value.get<int>() >= static_cast<int>(root["turnOrder"].size()))
            return fail("bad turn order");
    for (const auto& spawn : root["pendingSpawns"])
        if (!spawn.is_array() || spawn.size() != 4 || !spawn[0].is_number_integer()
            || !spawn[1].is_number_integer() || !spawn[2].is_number()
            || !spawn[3].is_number())
            return fail("bad pending spawn");

    const Json& registry = root["registry"];
    if (!arrayMember(registry, "entities", "registry.entities")) return false;
    std::unordered_set<std::uint32_t> ids;
    for (const auto& entity : registry["entities"]) {
        if (!entity.is_object() || !entity.contains("id") || !entity.contains("kind")
            || !entity.contains("pos") || !entity["id"].is_number_unsigned()
            || !entity["kind"].is_number_integer() || !entity["pos"].is_array()
            || entity["pos"].size() != 2 || !entity["pos"][0].is_number()
            || !entity["pos"][1].is_number())
            return fail("bad entity header");
        const auto id = entity["id"].get<std::uint32_t>();
        if (!validEntityId(id) || !ids.insert(id).second) return fail("duplicate entity id");
        const int kind = entity["kind"].get<int>();
        if (kind != 0 && kind != 1 && kind != 2) return fail("bad entity kind");
        for (const auto& key : {"fid"})
            if (!entity.contains(key) || !entity[key].is_number_integer()
            || entity[key].get<int>() < 0
            || entity[key].get<int>() >= static_cast<int>(factionCount))
                return fail("bad entity faction");
        if (!entity.contains("type") || !entity["type"].is_number_integer())
            return fail("bad entity type");
        if (kind == 2) {
            if (entity["type"].get<int>() < 0 || entity["type"].get<int>() >= 3)
                return fail("bad entity effect type");
        } else if (entity["type"].get<int>() < 0
                   || entity["type"].get<int>() >= kArmyTypeCount) {
            return fail("bad entity unit type");
        }
        if (kind == 0) {
            for (const auto& key : {"vel", "speed", "onLand", "radius", "lastLand", "inMountain",
                                    "moveCarry", "allyGate", "dead", "periodCounter"})
                if (!entity.contains(key)) return fail(std::string("missing army field ") + key);
            if (!entity["onLand"].is_boolean() || !entity["inMountain"].is_boolean()
                || !entity["dead"].is_boolean())
                return fail("bad army boolean");
        } else if (kind == 1) {
            for (const auto& key : {"vel", "speed", "radius", "lifespan", "inMountain"})
                if (!entity.contains(key)) return fail(std::string("missing projectile field ") + key);
            if (!entity["inMountain"].is_boolean()) return fail("bad projectile boolean");
        } else {
            for (const auto& key : {"created", "p0", "p1", "p2", "creator"})
                if (!entity.contains(key)) return fail(std::string("missing effect field ") + key);
            if (!entity["creator"].is_array() || entity["creator"].size() != 4)
                return fail("bad effect creator");
        }
    }

    const Json& stats = root["stats"];
    if (!arrayMember(stats, "perFactionUnit", "stats.perFactionUnit")
        || stats["perFactionUnit"].size() != factionCount
        || !unsignedMember(stats, "cutoffTick", "stats.cutoffTick"))
        return fail("stats shape mismatch");
    if (!arrayMember(stats, "perFactionBuilding", "stats.perFactionBuilding")
        || stats["perFactionBuilding"].size() != factionCount)
        return fail("stats building shape mismatch");
    for (const auto& faction : stats["perFactionBuilding"]) {
        if (!faction.is_array() || faction.size() != static_cast<size_t>(kBuildingTypeCount))
            return fail("bad stats building shape");
        for (const auto& entry : faction) {
            if (!entry.is_array() || entry.size() != 3) return fail("bad stats building value");
            for (const auto& value : entry)
                if (!value.is_number_integer()) return fail("bad stats building value");
        }
    }
    for (const auto& faction : stats["perFactionUnit"]) {
        if (!faction.is_array() || faction.size() != kArmyTypeCount) return fail("bad stats shape");
        for (const auto& value : faction)
            if (!value.is_array() || value.size() != 3
                || !value[0].is_number_integer() || !value[1].is_number_integer()
                || !value[2].is_number_integer())
                return fail("bad stats value");
    }
    return true;
}

// 实体 id 合法性：index 必须在 [0, nullIndex) 内（entt::null 的 index 即实体 index 上限）。
bool validEntityId(std::uint32_t id) {
    const auto nullIndex =
        entt::to_entity(entt::entity{std::numeric_limits<std::uint32_t>::max()});
    return entt::to_entity(entt::entity{id}) < nullIndex;
}

}  // namespace

std::string Snapshot::serialize(const Simulation& sim) {
    Json root;
    root["version"] = kSnapshotVersion;
    root["tickCount"] = sim.tickCount();
    root["goSeaProbability"] = sim.goSeaProbability();
    root["nextEntityId"] = sim.nextEntityId_;  // 实体单调 id 分配器（读档后新实体 id 确定）
    root["unificationEmitted"] = sim.unificationEmitted_;
    root["selectedFactionIds"] = sim.selectedFactionIds();
    // 联盟（等价关系）：每个势力一个 allianceId（-1 = 无联盟）；影响战斗/征服，必须入档。
    root["allianceIds"] = Json::array();
    for (int fid = 0; fid < sim.factionCount(); ++fid)
        root["allianceIds"].push_back(sim.faction(fid).allianceId);

    // P11：统计（perFactionUnit + cutoffTick；汇总为派生，读档 recompute 重建）。
    root["stats"]["perFactionBuilding"] = Json::array();
    // 与 perFactionUnit 同形：长度 = **本局势力数**（不是数组容量 kMaxFactionCount）。
    for (int fid = 0; fid < sim.factionCount(); ++fid) {
        Json fj = Json::array();
        for (int bt = 0; bt < kBuildingTypeCount; ++bt) {
            const auto& s =
                sim.stats().perFactionBuilding[static_cast<size_t>(fid)][static_cast<size_t>(bt)];
            fj.push_back({s.kills, s.lands, s.produced});
        }
        root["stats"]["perFactionBuilding"].push_back(std::move(fj));
    }
    root["stats"]["perFactionUnit"] = Json::array();
    for (int fid = 0; fid < sim.factionCount(); ++fid) {
        Json fj = Json::array();
        for (int ut = 0; ut < kArmyTypeCount; ++ut) {
            const auto& s =
                sim.stats().perFactionUnit[static_cast<size_t>(fid)][static_cast<size_t>(ut)];
            fj.push_back({s.kills, s.lands, s.produced});
        }
        root["stats"]["perFactionUnit"].push_back(std::move(fj));
    }
    root["stats"]["cutoffTick"] = sim.stats().cutoffTick;

    root["config"] = Json::parse(sim.config().toJson());
    // city_icon_fits.json 是运行时外置资产，不依赖当前工作目录即可恢复的状态必须入档。
    root["cityIconFits"] = serializeCityIconFits(sim.config());

    root["rng"]["seed"] = sim.rng().seedValue();
    root["rng"]["state"] = sim.rng().state();
    // P6：地图种子值（读档后主面板显示用；mapRng_ 状态不序列化——init 后不再消费）。
    root["mapSeed"] = sim.mapSeed();

    // ---- map：网格 + 首都 + 城市注册表（P13：cityId 取代 city bool，注册表单列）----
    // P12：cells 按**格下标序**序列化（方 = y*width+x 同旧序；六/三 = 密铺格序）；密铺类型
    // 由 config.map.tiling（快照自带 config）决定；城市增 baseIndex（形状锚点，权威）。
    const auto& map = sim.map();
    root["map"]["width"] = map.width();
    root["map"]["height"] = map.height();
    root["map"]["capitalsX"] = Json::array();
    root["map"]["capitalsY"] = Json::array();
    root["map"]["capitalsB"] = Json::array();
    for (int i = 0; i < map.capitalCount(); ++i) {
        root["map"]["capitalsX"].push_back(map.capitalX(i));
        root["map"]["capitalsY"].push_back(map.capitalY(i));
        root["map"]["capitalsB"].push_back(map.capitalB(i));
    }
    root["map"]["cities"] = Json::array();
    for (const auto& c : map.cities())
        root["map"]["cities"].push_back(
            {c.id, c.ownerId, c.level, c.baseX, c.baseY, c.w, c.h, c.lastProduceArmyN,
             c.lastCapturedTick, c.baseIndex, c.shapeVariant, c.area});
    root["map"]["cells"] = Json::array();
    for (int idx = 0; idx < map.cellCount(); ++idx) {
        const MapCell& c = map.atIndex(idx);
        // 建筑 §2：格记录带 buildingId（与建筑注册表双簿记）。
        root["map"]["cells"].push_back({c.belongi, c.land, c.mountain, c.cityId, c.buildingId});
    }
    // 建筑注册表（建筑 §2）：id 不回收 → 墓碑（id<0）也要序列化以保持下标稳定。
    root["map"]["buildings"] = Json::array();
    for (const Building& b : map.buildings())
        root["map"]["buildings"].push_back(
            {b.id, static_cast<int>(b.type), b.ownerId, b.cellIndex, b.facingRad, b.actionCounter});
    // 河流系统 §5.3：河（规范 (cell,edge) 升序）。旧档不兼容（严格版本匹配）。
    root["map"]["rivers"] = Json::array();
    for (const MapEdgeRef& ref : map.riverEdges())
        root["map"]["rivers"].push_back({ref.cell, ref.edge});

    // ---- factions ----
    root["factions"] = Json::array();
    for (const auto& f : sim.factions()) {
        Json fj;
        fj["id"] = f.id;
        fj["selected"] = f.selected;
        fj["alive"] = f.alive;
        fj["aiId"] = f.aiId;  // 产兵 AI id（P1/P2；读档后玩家势力不退回默认 AI）
        fj["color"] = {f.color[0], f.color[1], f.color[2]};
        fj["cityCount"] = f.cityCount;
        fj["landCount"] = f.landCount;
        fj["numArmyProduced"] = f.numArmyProduced;
        fj["economy"] = f.economy;  // 留存值（库存）
        fj["economyRate"] = f.economyRate;
        fj["techRate"] = f.techRate;
        fj["maxCityLevel"] = f.maxCityLevel;
        fj["freeArmyChance"] = f.freeArmyChance;
        fj["spawnAngle"] = f.spawnAngle;
        fj["spawnAngleSet"] = f.spawnAngleSet;
        // P15：首都迁都状态（CapitalState；v5）。capitalCityId 读档后沿用（初始首都由 init 设）。
        fj["capital"] = {{"capitalCityId", f.capitalState.capitalCityId},
                         {"designatedCityId", f.capitalState.designatedCityId},
                         {"lostTick", f.capitalState.lostTick},
                         {"immediateRelocate", f.capitalState.immediateRelocate}};
        fj["armyCost"] = Json::array();
        fj["producedCost"] = Json::array();  // 公平调度堆的累计花费
        fj["unitPreference"] = Json::array();  // P11 改版：兵种偏好系数（默认 AI 排序键）
        for (int i = 0; i < kArmyTypeCount; ++i) {
            fj["armyCost"].push_back(f.armyCost[static_cast<size_t>(i)]);
            fj["producedCost"].push_back(f.producedCost[static_cast<size_t>(i)]);
            fj["unitPreference"].push_back(f.unitPreference[static_cast<size_t>(i)]);
        }
        fj["cityIds"] = Json::array();  // P13：城市 id 列表（Map 注册表下标）
        for (int cid : f.cityIds) fj["cityIds"].push_back(cid);
        // 建筑 §4.1：建筑队列（**必填**键）与建筑数、建筑造价累计（AI 公平调度堆排序键）。
        fj["buildingCount"] = f.buildingCount;
        fj["buildingCost"] = Json::array();
        fj["buildingProducedCost"] = Json::array();
        fj["buildingPreference"] = Json::array();
        for (int i = 0; i < kBuildingTypeCount; ++i) {
            fj["buildingCost"].push_back(f.buildingCost[static_cast<size_t>(i)]);
            fj["buildingProducedCost"].push_back(f.buildingProducedCost[static_cast<size_t>(i)]);
            fj["buildingPreference"].push_back(f.buildingPreference[static_cast<size_t>(i)]);
        }
        fj["buildQueue"] = Json::array();
        for (const BuildOrder& order : f.buildQueue)
            fj["buildQueue"].push_back({static_cast<int>(order.kind),
                                        static_cast<int>(order.type), order.cellIndex,
                                        order.facingRad});
        // P8：科技状态（buffs 不入快照，读档由 techBuffs(cfg, levels) 重建）。
        fj["tech"] = {{"points", f.tech.points},
                      {"threshold", f.tech.threshold},
                      {"levels", f.tech.levels},
                      {"pending", f.tech.researchPending},
                      {"candidates", f.tech.candidates}};
        root["factions"].push_back(std::move(fj));
    }

    // ---- 回合顺序 / 待产兵 ----
    root["turnOrder"] = sim.turnOrder();
    root["pendingSpawns"] = Json::array();
    for (const auto& ps : sim.pendingSpawns())
        root["pendingSpawns"].push_back({ps.type, ps.factionId, ps.x, ps.y});

    // ---- registry：兵 + 子弹 + 特效 ----
    // P9 修正：实体**按 Position 存储序**（reach）统一序列化（kind 字段区分兵/子弹/特效）。
    // 系统每 tick 的 RNG 抽取顺序由视图迭代序决定，移动/空间哈希以 Position 为驱动存储；
    // 实体销毁的 swap-and-pop 会在各存储留下不同的 packed 序（异构存储），故只有按
    // Position 序原样重建，移动与碰撞候选顺序才能与直跑逐位一致。此前按兵专用存储
    // UnitType 序列化，在子弹混入该存储后（以及旧版兵+特效并存时）顺序已不可复现。
    // 已知限制（P4 起）：兵/子弹/特效各存储 packed 序在实体回收后互不相同，任一单一重建
    // 序都无法同时复现全部 → 复杂轨迹（有死亡+异类实体并存）的**续跑**可能逐 tick 漂移；
    // 当前状态与安静轨迹的续跑逐位一致（见 test_snapshot 注）。
    const auto& reg = sim.registry();
    root["registry"]["entities"] = Json::array();
    if (const auto* ps = reg.storage<comp::Position>(); ps) {
        for (auto elem : ps->reach()) {
            const auto e = std::get<0>(elem);
            Json a;
            a["id"] = entt::to_integral(e);
            const auto& p = reg.get<comp::Position>(e);
            a["pos"] = {p.x, p.y};
            if (reg.all_of<comp::Projectile>(e)) {
                // 子弹
                a["kind"] = 1;
                a["vel"] = reg.get<comp::Velocity>(e).angle;
                a["speed"] = reg.get<comp::Speed>(e).value;
                a["fid"] = reg.get<comp::FactionId>(e).value;
                a["type"] = static_cast<int>(reg.get<comp::UnitType>(e).type);
                a["radius"] = reg.get<comp::Collider>(e).radius;
                a["lifespan"] = reg.get<comp::Projectile>(e).lifespanTicks;
                a["inMountain"] = reg.get<comp::Projectile>(e).inMountain;
            } else if (reg.all_of<comp::UnitType>(e)) {
                // 兵
                a["kind"] = 0;
                a["vel"] = reg.get<comp::Velocity>(e).angle;
                a["speed"] = reg.get<comp::Speed>(e).value;
                a["onLand"] = reg.get<comp::OnLand>(e).value;
                a["fid"] = reg.get<comp::FactionId>(e).value;
                a["type"] = static_cast<int>(reg.get<comp::UnitType>(e).type);
                a["radius"] = reg.get<comp::Collider>(e).radius;
                a["lastLand"] = reg.get<comp::LandHistory>(e).lastLandTime;
                a["inMountain"] = reg.get<comp::MountainState>(e).inMountain;
                // v13：过河停顿结转（0 = 无）。try_get：防御未带该组件的旧实体。
                const auto* moveCarry = reg.try_get<comp::MoveCarry>(e);
                a["moveCarry"] = moveCarry ? moveCarry->value : 0.0;
                // v15：盟友边界闸门统计量（0 = 未受压）。try_get：防御未带该组件的旧实体。
                const auto* allyGate = reg.try_get<comp::AllyGate>(e);
                a["allyGate"] = allyGate ? allyGate->cusum : 0.0;
                a["dead"] = reg.all_of<comp::Dead>(e);
                // P9 行为计数（快照后周期动作继续按原节奏触发）。
                const auto* bh = reg.try_get<comp::Behavior>(e);
                a["periodCounter"] = bh ? bh->counter : 0;
            } else {
                // 特效
                a["kind"] = 2;
                a["fid"] = reg.get<comp::FactionId>(e).value;
                a["type"] = static_cast<int>(reg.get<comp::CombatEffectTypeId>(e).type);
                a["created"] = reg.get<comp::CombatEffectTimer>(e).createdTick;
                const auto& ep = reg.get<comp::CombatEffectParams>(e);
                a["p0"] = ep.p0;
                a["p1"] = ep.p1;
                a["p2"] = ep.p2;
                const auto& creator = reg.get<comp::Creator>(e);
                // P11：creator.unitType（击杀/占领 credit 链）入快照。
                a["creator"] = {creator.x, creator.y, creator.factionId, creator.unitType};
            }
            root["registry"]["entities"].push_back(std::move(a));
        }
    }

    return root.dump(2);
}

bool Snapshot::deserializeInto(Simulation& sim, const std::string& json, std::string* err) {
    Json root;
    try {
        root = Json::parse(json);
    } catch (const std::exception&) {
        setErr(err, "snapshot: invalid JSON");
        return false;
    }
    if (!root.is_object() || root.value("version", 0) != kSnapshotVersion) {
        setErr(err, "snapshot: unsupported version");
        return false;
    }
    if (!validateSnapshotShape(root, err)) return false;

    // ---- config（快照自带完整配置，与 loadFromJson 对称，往返无损）----
    sim.config_ = Config::loadFromJson(root.at("config").dump());
    if (!restoreCityIconFits(sim.config_, root.at("cityIconFits"), err))
        return false;
    sim.selectedFactionIds_ = root.at("selectedFactionIds").get<std::vector<int>>();

    // ---- rng：恢复 mt19937 完整内部状态（seed 仅供展示/复现，序列以 state 为准）----
    const auto& rj = root["rng"];
    sim.rng_ = std::make_unique<Rng>(rj.at("seed").get<std::uint32_t>());
    if (!sim.rng_->setState(rj["state"].get<std::string>())) {
        if (err) *err = "snapshot rng state is corrupt";
        return false;
    }
    // P6：地图种子值恢复（主面板显示；mapRng_ 仅在 init 时消费，读档后无需重建状态）。
    sim.mapSeed_ = root.at("mapSeed").get<std::uint32_t>();

    // ---- map：网格 + 首都 + 城市注册表（P13/P12）----
    const auto& mj = root.at("map");
    Map& m = sim.map_;
    m.width_ = mj.at("width").get<int>();
    m.height_ = mj.at("height").get<int>();
    sim.config_.map.width = m.width_;
    sim.config_.map.height = m.height_;
    // P12：密铺几何（来自快照 config）。
    m.geom_ = TilingGeom{tilingFromName(sim.config_.map.tiling), m.width_, m.height_};
    m.capitalX_ = mj.at("capitalsX").get<std::vector<int>>();
    m.capitalY_ = mj.at("capitalsY").get<std::vector<int>>();
    m.capitalB_ = mj.at("capitalsB").get<std::vector<int>>();
    m.cityConfig_ = sim.config_.city;  // 城市形状表与快照 config 保持一致
    m.cities_.clear();
    for (const auto& cj : mj.at("cities")) {
            City c;
            c.id = cj[0].get<int>();
            c.ownerId = cj[1].get<int>();
            c.level = cj[2].get<double>();
            c.baseX = cj[3].get<int>();
            c.baseY = cj[4].get<int>();
            c.w = cj[5].get<int>();
            c.h = cj[6].get<int>();
            c.lastProduceArmyN = cj[7].get<int>();
            c.lastCapturedTick = cj[8].get<std::uint64_t>();
            c.baseIndex = cj[9].get<int>();
            c.shapeVariant = cj[10].get<int>();
            c.area = cj[11].get<double>();
            m.cities_.push_back(c);
    }
    m.recomputeCityGeometry();  // P12：baseIndex/几何中心/AABB（方 = 旧式同值）
    // P12：cells 按密铺格序（方 = width*height 同旧；六/三 = 密铺 cellCount）。
    const size_t cellCount = static_cast<size_t>(m.geom_.cellCount());
    const auto& cells = mj.at("cells");
    if (cells.size() != cellCount) {
        setErr(err, "snapshot: map cells size mismatch");
        return false;
    }
    m.cells_.assign(cellCount, MapCell{});
    for (size_t i = 0; i < cellCount; ++i) {
        const auto& c = cells[i];
        MapCell& out = m.cells_[i];
        out.belongi = c[0].get<int>();
        out.land = c[1].get<bool>();
        out.mountain = c[2].get<bool>();
        out.cityId = c[3].get<int>();
        out.buildingId = c[4].get<int>();
    }
    // 建筑 §2：注册表整体重建（下标即 id，含墓碑 id<0 → 下标稳定性逐位保留）。
    m.buildings_.clear();
    for (const auto& bj : mj.at("buildings")) {
        Building b;
        b.id = bj[0].get<int>();
        b.type = static_cast<BuildingType>(bj[1].get<int>());
        b.ownerId = bj[2].get<int>();
        b.cellIndex = bj[3].get<int>();
        b.facingRad = bj[4].get<double>();
        b.actionCounter = bj[5].get<int>();
        m.buildings_.push_back(b);
    }
    // 河流系统 §5.3：河（cells 已就绪 → 用与 Map 相同的合法性检查重建边要素索引）。
    {
        std::vector<MapEdgeRef> rivers;
        rivers.reserve(mj.at("rivers").size());
        for (const auto& rj : mj.at("rivers"))
            rivers.push_back({rj[0].get<int>(), rj[1].get<int>()});
        std::string riverErr;
        if (!m.setRiversFromDefinition(rivers, &riverErr)) {
            setErr(err, "snapshot: invalid map rivers (" + riverErr + ")");
            return false;
        }
    }

    // ---- factions ----
    sim.factions_.clear();
    for (const auto& fj : root.at("factions")) {
        Faction f;
        f.id = fj.at("id").get<int>();
        f.selected = fj.at("selected").get<bool>();
        f.alive = fj.at("alive").get<bool>();
        f.aiId = fj.at("aiId").get<int>();
        const auto& color = fj.at("color");
        for (int i = 0; i < 3; ++i)
            f.color[static_cast<size_t>(i)] = color[i].get<int>();
        f.cityCount = fj.at("cityCount").get<int>();
        f.landCount = fj.at("landCount").get<int>();
        f.numArmyProduced = fj.at("numArmyProduced").get<int>();
        f.economy = fj.at("economy").get<double>();
        f.economyRate = fj.at("economyRate").get<double>();
        f.techRate = fj.at("techRate").get<double>();
        f.maxCityLevel = fj.at("maxCityLevel").get<double>();
        f.freeArmyChance = fj.at("freeArmyChance").get<double>();
        f.spawnAngle = fj.at("spawnAngle").get<double>();
        f.spawnAngleSet = fj.at("spawnAngleSet").get<bool>();
        const auto& capital = fj.at("capital");
        f.capitalState.capitalCityId = capital.at("capitalCityId").get<int>();
        f.capitalState.designatedCityId = capital.at("designatedCityId").get<int>();
        f.capitalState.lostTick = capital.at("lostTick").get<std::uint64_t>();
        f.capitalState.immediateRelocate = capital.at("immediateRelocate").get<bool>();
        const auto& ac = fj.at("armyCost");
        const auto& pc = fj.at("producedCost");  // 公平调度堆的累计花费
        for (int i = 0; i < kArmyTypeCount; ++i) {
            f.armyCost[static_cast<size_t>(i)] = ac[i].get<double>();
            f.producedCost[static_cast<size_t>(i)] = pc[i].get<double>();
        }
        const auto& up = fj.at("unitPreference");
        for (int i = 0; i < kArmyTypeCount; ++i)
            f.unitPreference[static_cast<size_t>(i)] = up[i].get<double>();
        f.cityIds.clear();
        for (const auto& cid : fj.at("cityIds")) f.cityIds.push_back(cid.get<int>());
        f.cityCount = static_cast<int>(f.cityIds.size());  // 与 cityIds 一致（防分叉）
        // 建筑 §4.1：队列 + 建筑数 + 建筑造价累计（AI 排序键）。
        f.buildingCount = fj.at("buildingCount").get<int>();
        const auto& bc = fj.at("buildingCost");
        const auto& bpc = fj.at("buildingProducedCost");
        const auto& bp = fj.at("buildingPreference");
        for (int i = 0; i < kBuildingTypeCount; ++i) {
            f.buildingCost[static_cast<size_t>(i)] = bc[i].get<double>();
            f.buildingProducedCost[static_cast<size_t>(i)] = bpc[i].get<double>();
            f.buildingPreference[static_cast<size_t>(i)] = bp[i].get<double>();
        }
        f.buildQueue.clear();
        for (const auto& order : fj.at("buildQueue")) {
            BuildOrder o;
            o.kind = static_cast<BuildOrder::Kind>(order[0].get<int>());
            o.type = static_cast<BuildingType>(order[1].get<int>());
            o.cellIndex = order[2].get<int>();
            o.facingRad = order[3].get<double>();
            f.buildQueue.push_back(o);
        }
        // P8：科技状态。
        f.tech = TechState{};
        const auto& tech = fj.at("tech");
        f.tech.points = tech.at("points").get<double>();
        f.tech.threshold = tech.at("threshold").get<double>();
        f.tech.levels = tech.at("levels").get<std::vector<int>>();
        f.tech.researchPending = tech.at("pending").get<bool>();
        f.tech.candidates = tech.at("candidates").get<std::vector<int>>();
        sim.factions_.push_back(std::move(f));
    }
    // P7/P8：buffs 不入快照（初始 buff 恒可自定义重建；科技 buff 从 tech.levels 重建）→
    // 读档后从势力定义 + 科技等级重建 buffs + mods，与直跑一致（快照字节不变）。
    for (auto& f : sim.factions_) {
        const size_t fi = static_cast<size_t>(f.id);
        if (fi < sim.config_.factions.size()) {
            f.name = sim.config_.factions[fi].name;
            f.bombRadiusBonus = sim.config_.factions[fi].bombRadiusBonus;
            f.mineTriggerBombRadiusBonus = sim.config_.factions[fi].mineTriggerBombRadiusBonus;
            f.rebuildBuffsFromDef(sim.config_.factions[fi], sim.config_);
        }
    }

    // 盟友（等价关系）：与势力数等长；-1 = 无联盟。读档后战斗/征服判定依赖它。
    const std::vector<int> allianceIds = root.at("allianceIds").get<std::vector<int>>();
    if (allianceIds.size() != sim.factions_.size()) {
        setErr(err, "snapshot: allianceIds size mismatch");
        return false;
    }
    for (size_t i = 0; i < allianceIds.size(); ++i)
        sim.factions_[i].allianceId = allianceIds[i];

    // ---- 回合顺序 / 待产兵 ----
    sim.turnOrder_ = root.at("turnOrder").get<std::vector<int>>();
    sim.pendingSpawns_.clear();
    for (const auto& pj : root.at("pendingSpawns"))
        sim.pendingSpawns_.push_back(
            {pj[0].get<int>(), pj[1].get<int>(), pj[2].get<double>(), pj[3].get<double>()});

    // ---- registry：全新 registry 使 create(hint) 精确还原实体 id ----
    // 按序列化数组原序（= 原始 Position 存储序）重建，保持移动/空间哈希候选顺序与直跑一致。
    sim.registry_ = entt::registry{};
    auto& reg = sim.registry_;
    const auto& regJ = root.at("registry");
    for (const auto& ej : regJ.at("entities")) {
        const std::uint32_t id = ej.at("id").get<std::uint32_t>();
        if (!validEntityId(id)) {
            setErr(err, "snapshot: entity id out of range");
            return false;
        }
        auto e = reg.create(entt::entity{id});
        const int kind = ej.at("kind").get<int>();
        const auto& pos = ej.at("pos");
            reg.emplace<comp::Position>(e, pos[0].get<double>(), pos[1].get<double>());
        if (kind == 1) {  // 子弹
            reg.emplace<comp::CombatEntity>(e);
            reg.emplace<comp::Velocity>(e, ej.at("vel").get<double>());
            reg.emplace<comp::Speed>(e, ej.at("speed").get<double>());
            reg.emplace<comp::FactionId>(e, ej.at("fid").get<int>());
            reg.emplace<comp::UnitType>(e, static_cast<ArmyType>(ej.at("type").get<int>()));
            reg.emplace<comp::Collider>(e, ej.at("radius").get<double>());
            reg.emplace<comp::Projectile>(e, comp::Projectile{ej.at("lifespan").get<int>(),
                                                               ej.at("inMountain").get<bool>()});
        } else if (kind == 0) {  // 兵
            reg.emplace<comp::Velocity>(e, ej.at("vel").get<double>());
            reg.emplace<comp::Speed>(e, ej.at("speed").get<double>());
            reg.emplace<comp::OnLand>(e, ej.at("onLand").get<bool>());
            reg.emplace<comp::FactionId>(e, ej.at("fid").get<int>());
            reg.emplace<comp::UnitType>(e, static_cast<ArmyType>(ej.at("type").get<int>()));
            reg.emplace<comp::Collider>(e, ej.at("radius").get<double>());
            reg.emplace<comp::LandHistory>(e, ej.at("lastLand").get<int>());
            reg.emplace<comp::MountainState>(e, ej.at("inMountain").get<bool>());
            reg.emplace<comp::MoveCarry>(e, comp::MoveCarry{ej.at("moveCarry").get<double>()});
            reg.emplace<comp::AllyGate>(e, comp::AllyGate{ej.at("allyGate").get<double>()});
            // P9 行为：静态字段从兵种定义 + 武器 profile 重填（与 spawnArmy 一致），
            // 仅 counter 从快照恢复。
            const int armyType = ej.at("type").get<int>();
            const auto& udef = sim.config_.units[static_cast<size_t>(armyType)];
            const auto& weapon = sim.config().unitWeapon(armyType);
            reg.emplace<comp::Behavior>(e, comp::Behavior{udef.deathEffect, weapon.periodic,
                                                          weapon.periodTicks,
                                                           ej.at("periodCounter").get<int>()});
            if (ej.at("dead").get<bool>()) reg.emplace<comp::Dead>(e);
        } else {  // 特效
            reg.emplace<comp::CombatEntity>(e);
            reg.emplace<comp::CombatEffect>(e);
            reg.emplace<comp::FactionId>(e, ej.at("fid").get<int>());
            reg.emplace<comp::CombatEffectTypeId>(
                e, static_cast<CombatEffectType>(ej.at("type").get<int>()));
            reg.emplace<comp::CombatEffectTimer>(e, ej.at("created").get<int>());
            reg.emplace<comp::CombatEffectParams>(e, ej.at("p0").get<double>(), ej.at("p1").get<double>(),
                                            ej.at("p2").get<double>());
            const auto& cr = ej.at("creator");
            reg.emplace<comp::Creator>(e,
                                       comp::Creator{cr[0].get<double>(), cr[1].get<double>(),
                                                      cr[2].get<int>(), cr[3].get<int>()});
        }
    }

    sim.goSeaProbability_ = root.at("goSeaProbability").get<double>();
    sim.tickCount_ = root.at("tickCount").get<std::uint64_t>();
    sim.unificationEmitted_ = root.at("unificationEmitted").get<bool>();

    // P11：统计（perFactionUnit + cutoffTick；汇总为派生，读档重建）。
    const auto& st = root.at("stats");
    const auto& pu = st.at("perFactionUnit");
    for (int fid = 0; fid < sim.factionCount(); ++fid) {
        for (int ut = 0; ut < kArmyTypeCount; ++ut) {
            const auto& v = pu[static_cast<size_t>(fid)][static_cast<size_t>(ut)];
            auto& s = sim.stats_.perFactionUnit[static_cast<size_t>(fid)]
                                                [static_cast<size_t>(ut)];
            s.kills = v[0].get<int>();
            s.lands = v[1].get<int>();
            s.produced = v[2].get<int>();
        }
    }
    {
        int fid = 0;
        for (const auto& fj : st.at("perFactionBuilding")) {
            for (int bt = 0; bt < kBuildingTypeCount; ++bt) {
                auto& s = sim.stats_.perFactionBuilding[static_cast<size_t>(fid)]
                                                      [static_cast<size_t>(bt)];
                s.kills = fj[static_cast<size_t>(bt)][0].get<int>();
                s.lands = fj[static_cast<size_t>(bt)][1].get<int>();
                s.produced = fj[static_cast<size_t>(bt)][2].get<int>();
            }
            ++fid;
        }
    }
    sim.stats_.cutoffTick = st.at("cutoffTick").get<std::uint64_t>();
    sim.stats_.recompute();
    sim.nextEntityId_ = root.at("nextEntityId").get<std::uint32_t>();
    return true;
}

bool Snapshot::deserialize(Simulation& sim, const std::string& json, std::string* err) {
    // Parse and rebuild into an isolated candidate. A malformed snapshot must not leave a
    // partially overwritten simulation behind.
    Simulation candidate;
    try {
        if (!deserializeInto(candidate, json, err)) return false;
    } catch (const std::exception& e) {
        setErr(err, std::string("snapshot: invalid data: ") + e.what());
        return false;
    } catch (...) {
        setErr(err, "snapshot: invalid data");
        return false;
    }
    sim = std::move(candidate);
    return true;
}

bool Snapshot::saveToFile(const Simulation& sim, const std::string& path, std::string* err) {
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        setErr(err, "snapshot: cannot open '" + path + "' for writing");
        return false;
    }
    ofs << serialize(sim);
    if (!ofs.good()) {
        setErr(err, "snapshot: write failed for '" + path + "'");
        return false;
    }
    return true;
}

bool Snapshot::loadFromFile(Simulation& sim, const std::string& path, std::string* err) {
    std::ifstream ifs(path);
    // MinGW：文件不存在须用 is_open() 判断（Phase 1 已踩坑）。
    if (!ifs.is_open()) {
        setErr(err, "snapshot: file '" + path + "' not found");
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return deserialize(sim, oss.str(), err);
}

}  // namespace lw
