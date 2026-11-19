#include "core/Simulation.h"

#include <algorithm>
#include <cassert>
#include <chrono>

#include <numeric>
#include <string>
#include <utility>

#include <spdlog/spdlog.h>

#include "sim/systems/BuildingRules.h"
#include "sim/systems/CapitalSystem.h"
#include "sim/systems/DeathSystem.h"
#include "sim/systems/EconomySystem.h"
#include "sim/systems/CombatEffectSystem.h"
#include "sim/systems/MovementSystem.h"
#include "sim/systems/ProductionSystem.h"
#include "sim/systems/ProjectileSystem.h"
#include "sim/systems/SpawnSystem.h"
#include "sim/systems/TechSystem.h"
#include "sim/systems/UnitActionSystem.h"
#include "core/MathUtil.h"
#include "world/MapGenerator.h"

namespace lw {

namespace {
// 内置默认势力表（Config.cpp 内置；当 config_ 未走 loadFromJson 时补齐，保证 0..8 齐全）。
// 走 initDefaultFactions 而非 Config::loadFromJson("{}")：后者会构造完整 Config 并读取
// data/city_shapes.jsonc（隐藏的重复磁盘 I/O，M5）。
std::vector<Config::Faction> defaultFactions() {
    std::vector<Config::Faction> factions;
    initDefaultFactions(factions);
    return factions;
}
}  // namespace

Simulation::Simulation() : rng_(std::make_unique<Rng>()) {}

Simulation::Simulation(const Config& config, std::uint32_t seed)
    : config_(config), rng_(std::make_unique<Rng>(seed)), mapSeed_(seed) {}

Simulation::Simulation(const Config& config, std::uint32_t seed, std::uint32_t mapSeed)
    : config_(config), rng_(std::make_unique<Rng>(seed)), mapSeed_(mapSeed) {}

bool Simulation::init(const Options& options) {
    options_ = options;
    return init();
}

bool Simulation::init() {
    if (config_.factions.size() < 2 || config_.factions.size() > static_cast<size_t>(kMaxFactionCount)) {
        config_.factions = defaultFactions();
    }
    MapDefinition definition;
    if (mapDefinition_) {
        definition = *mapDefinition_;
    } else if (options_.map.kind == MapSelection::Kind::Random && config_.map.file.empty()) {
        const MapGenParams params{options_.map.width,
                                  options_.map.height,
                                  options_.map.seaRatio,
                                  options_.map.mountainDensity,
                                  options_.map.cityDensity,
                                  options_.map.riverDensity,
                                  options_.map.swampDensity,
                                  options_.map.forceCoast,
                                  tilingFromName(options_.map.tiling),
                                  config_.map.forceCoastRangeMultiplier,
                                  config_.map.forceCoastStrengthMultiplier};
        if (!MapGenerator::generate(mapSeed_, params, definition, config_.city,
                                    config_.river.gen, config_.map)) {
            spdlog::error("random map generation failed");
            return false;
        }
    } else {
        std::string error;
        if (!MapDefinition::loadFromFile(config_.map.file, definition, &error)) {
            spdlog::error("map definition load failed: {}", error);
            return false;
        }
    }
    // Native maps own the canonical geometry. Keep config in sync so replay,
    // camera setup, and snapshots all describe the actual map.
    config_.map.width = definition.cols;
    config_.map.height = definition.rows;
    config_.map.tiling = tilingName(definition.tiling);
    map_.configureCanonical(definition.tiling, definition.cols, definition.rows);
    map_.setCityConfig(config_.city);  // 城市等级形状表（P13，思路 9.1）
    std::string mapError;
    if (!map_.loadFromDefinition(definition, &mapError)) {
        spdlog::error("map definition rejected: {}", mapError);
        return false;
    }
    int selectedCount = 0;
    std::vector<bool> selected(static_cast<size_t>(config_.factions.size()), false);
    for (size_t i = 0; i < options_.factions.size(); ++i) {
        const FactionSlot& slot = options_.factions[i];
        const int fid = slot.factionId > 0 ? slot.factionId : static_cast<int>(i) + 1;
        if (slot.enabled && fid > 0 && fid < static_cast<int>(config_.factions.size())
            && !selected[static_cast<size_t>(fid)]) {
            selected[static_cast<size_t>(fid)] = true;
            ++selectedCount;
        }
    }
    if (!map_.placeCapitals(*rng_, selectedCount)) return false;
    initFactions();  // 按当前选项槽位征服首都
    initializeSpawnAngles();  // 开局即确定各势力的首个产兵方向，供 UI 立即显示
    // 中立势力0 landCount 初始 = 无主领地数（2026-08 用户定夺）：随征服递减，全图被占完恰好归 0
    // （原版从 0 起一路减负）。中立不参与排行榜，不影响模拟逻辑。
    factions_[0].landCount = 0;
    for (int idx = 0; idx < map_.cellCount(); ++idx) {
        const MapCell& c = map_.atIndex(idx);
        if (isLandCell(c) && c.belongi == kNeutralFaction) ++factions_[0].landCount;
    }
    processPendingSpawns();  // init 阶段无势力8 免费兵 → 本阶段恒为空
    return true;
}

void Simulation::initializeSpawnAngles() {
    initializeSpawnAngles(*rng_);
}

void Simulation::initializeSpawnAngles(Rng& rng) {
    for (int fid : selectedFactionIds_) {
        Faction& faction = factions_[static_cast<size_t>(fid)];
        faction.spawnAngle = math::getRandomAngle(rng);
        faction.spawnAngleSet = true;
    }
}

bool Simulation::initScenario(int playerFaction, const ScenarioDefinition& scenario) {
    const std::uint32_t seed = rng_->seedValue();
    Simulation staged(config_, seed, mapSeed_);
    if (!staged.initScenarioInPlace(playerFaction, scenario)) return false;
    *this = std::move(staged);
    return true;
}

bool Simulation::initScenarioInPlace(int playerFaction, const ScenarioDefinition& scenario) {
    MapDefinition mapDefinition = scenario.mapDefinition;
    std::string error;
    if (!mapDefinition.validate(&error)) {
        spdlog::error("初始局势底图校验失败: {}", error);
        return false;
    }
    const bool playerParticipates =
        std::any_of(scenario.factions.begin(), scenario.factions.end(),
                    [&](const ScenarioFaction& faction) { return faction.id == playerFaction; });
    if (!playerParticipates) {
        spdlog::error("初始局势玩家势力 {} 不在参战势力中", playerFaction);
        return false;
    }

    config_.map.width = mapDefinition.cols;
    config_.map.height = mapDefinition.rows;
    config_.map.tiling = tilingName(mapDefinition.tiling);
    map_.configureCanonical(mapDefinition.tiling, mapDefinition.cols, mapDefinition.rows);
    map_.setCityConfig(config_.city);
    if (!map_.loadFromDefinition(mapDefinition, &error)) {
        spdlog::error("初始局势底图加载失败: {}", error);
        return false;
    }

    factions_.clear();
    selectedFactionIds_.clear();
    turnOrder_.clear();
    factions_.resize(config_.factions.size());
    for (int id = 0; id < static_cast<int>(config_.factions.size()); ++id) {
        factions_[static_cast<size_t>(id)].initFromDef(
            config_.factions[static_cast<size_t>(id)], config_);
        if (id > 0) factions_[static_cast<size_t>(id)].alive = false;
    }

    for (const ScenarioFaction& definition : scenario.factions) {
        Faction& faction = factions_[static_cast<size_t>(definition.id)];
        faction.selected = true;
        faction.alive = true;
        faction.aiId = definition.id == playerFaction ? 1 : 0;
        selectedFactionIds_.push_back(definition.id);
    }
    for (std::size_t i = 0; i < selectedFactionIds_.size(); ++i)
        turnOrder_.push_back(static_cast<int>(i));
    for (std::size_t group = 0; group < scenario.alliances.size(); ++group) {
        for (int factionId : scenario.alliances[group]) {
            factions_[static_cast<size_t>(factionId)].allianceId = static_cast<int>(group);
        }
    }

    for (const ScenarioFaction& definition : scenario.factions) {
        Faction& faction = factions_[static_cast<size_t>(definition.id)];
        faction.economy = definition.economy.value_or(config_.economy.initialEconomy);
        faction.tech.points = definition.techPoints.value_or(0.0);
        for (const auto& [techId, level] : definition.techLevels) {
            const int index = config_.tech.techIndex(techId);
            if (index >= 0) faction.tech.levels[static_cast<std::size_t>(index)] = level;
        }
        faction.rebuildBuffsFromDef(config_.factions[static_cast<std::size_t>(definition.id)],
                                    config_);
        faction.tech.threshold =
            config_.tech.thresholdBase + config_.tech.thresholdStep * faction.techLevel();
        faction.npcTechCursor = 0;
    }

    for (const ScenarioFaction& definition : scenario.factions)
        for (int cellIndex : definition.cells) map_.atIndex(cellIndex).belongi = definition.id;

    for (Faction& faction : factions_) {
        faction.landCount = 0;
        faction.cityIds.clear();
        faction.cityCount = 0;
        faction.maxCityLevel = 0.0;
    }
    for (int index = 0; index < map_.cellCount(); ++index) {
        const MapCell& cell = map_.atIndex(index);
        if (isLandCell(cell) && cell.belongi > 0)
            ++factions_[static_cast<size_t>(cell.belongi)].landCount;
    }

    for (int cityId = 0; cityId < map_.cityCount(); ++cityId) {
        City& city = map_.city(cityId);
        int owner = 0;
        bool foundOwner = false;
        for (int cellIndex : map_.cityCells(city)) {
            const int cellOwner = map_.atIndex(cellIndex).belongi;
            if (cellOwner == 0) continue;
            if (!foundOwner) {
                owner = cellOwner;
                foundOwner = true;
            } else if (cellOwner != owner) {
                spdlog::error("初始局势城市 {} 的归属格分属多个势力", city.id);
                return false;
            }
        }
        if (foundOwner) {
            for (int cellIndex : map_.cityCells(city)) {
                if (map_.atIndex(cellIndex).belongi == 0) {
                    spdlog::error("初始局势城市 {} 未完整指派势力", city.id);
                    return false;
                }
            }
        }
        city.ownerId = owner;
        if (owner > 0) factions_[static_cast<size_t>(owner)].insertCity(city.id, city.level);
    }
    for (const ScenarioFaction& definition : scenario.factions) {
        Faction& faction = factions_[static_cast<size_t>(definition.id)];
        const auto city = std::find_if(
            map_.cities().begin(), map_.cities().end(),
            [&](const City& value) { return value.baseIndex == definition.capitalAnchor; });
        if (city == map_.cities().end() || city->ownerId != definition.id) {
            spdlog::error("初始局势首都 {} 不属于势力 {}",
                          definition.capitalAnchor, definition.id);
            return false;
        }
        faction.capitalState.capitalCityId = city->id;
        const auto capitalInCityList =
            std::find(faction.cityIds.begin(), faction.cityIds.end(), city->id);
        assert(capitalInCityList != faction.cityIds.end());
        if (capitalInCityList != faction.cityIds.begin()) {
            std::rotate(faction.cityIds.begin(), capitalInCityList, capitalInCityList + 1);
        }
    }
    factions_[kNeutralFaction].landCount = 0;
    for (int index = 0; index < map_.cellCount(); ++index) {
        const MapCell& cell = map_.atIndex(index);
        if (isLandCell(cell) && cell.belongi == kNeutralFaction)
            ++factions_[kNeutralFaction].landCount;
    }

    // 开局方向使用独立子流，预置兵不移动主模拟 RNG 序列。
    Rng initialAngleRng(Rng::deriveSeed(rng_->seedValue(), 0x43414D50u));  // "CAMP"
    initializeSpawnAngles(initialAngleRng);
    stats_ = Statistics{};
    nextEntityId_ = 1;
    tickCount_ = 0;
    goSeaProbability_ = config_.sea.initialGoSeaProbability;
    for (const ScenarioUnit& unit : scenario.units) {
        double x = 0.0, y = 0.0;
        map_.cellCenter(unit.cell, x, y);
        if (SpawnSystem::spawnPresetArmy(*this, x, y, unit.faction,
                                         static_cast<ArmyType>(unit.type),
                                         unit.facingRad) == entt::null) {
            spdlog::error("初始局势预置兵数量 {} 超出模拟容量", scenario.units.size());
            return false;
        }
    }
    stats_.recompute();

    options_ = Options{};
    options_.factions.clear();
    options_.alliances = scenario.alliances;
    options_.map.kind = MapSelection::Kind::File;
    options_.map.file = scenario.mapPath;
    options_.map.tiling = tilingName(mapDefinition.tiling);
    for (const ScenarioFaction& definition : scenario.factions)
        options_.factions.push_back(FactionSlot{definition.id, true,
                                               definition.id == playerFaction ? 1 : 0});
    unificationEmitted_ = false;
    return true;
}

void Simulation::initFactions() {
    factions_.clear();
    selectedFactionIds_.clear();
    factions_.resize(config_.factions.size());
    for (int id = 0; id < static_cast<int>(config_.factions.size()); ++id) {
        factions_[static_cast<size_t>(id)].initFromDef(config_.factions[static_cast<size_t>(id)],
                                                       config_);
        if (id > 0) factions_[static_cast<size_t>(id)].alive = false;
    }
    // P1：Options.factions 是本局已选列表；配置库中未选势力只保留定义，不进入模拟。
    for (size_t i = 0; i < options_.factions.size(); ++i) {
        const FactionSlot& slot = options_.factions[i];
        const int fid = slot.factionId > 0 ? slot.factionId : static_cast<int>(i) + 1;
        if (!slot.enabled || fid <= 0 || fid >= static_cast<int>(factions_.size())) continue;
        Faction& f = factions_[static_cast<size_t>(fid)];
        if (f.selected) continue;  // 防御：Options::validate 会提前拒绝重复 ID
        f.selected = true;
        f.alive = true;
        f.aiId = slot.aiId;
        selectedFactionIds_.push_back(fid);
    }

    // 联盟（等价关系）：Options.alliances 的列表下标即 allianceId（同号即互为盟友）。
    // 必须在征服首都之前写入——首都初始化征服同样走 canConquerCell 的盟友闸门。
    for (size_t g = 0; g < options_.alliances.size(); ++g) {
        for (int fid : options_.alliances[g]) {
            if (fid <= 0 || fid >= static_cast<int>(factions_.size())) continue;
            Faction& f = factions_[static_cast<size_t>(fid)];
            if (!f.selected) continue;  // 防御：Options::validate 已拒绝未选势力
            f.allianceId = static_cast<int>(g);
        }
    }

    // 回合顺序：初始为选入列表下标排列（原版 random_shuffle；新版用注入 Rng 的 Fisher-Yates）。
    // 首都位置先按地图顺序生成，但在这里随机分配给势力，避免“后放置位置”固定对应某个势力。
    // 无论势力是否禁用都执行洗牌（消耗相同 RNG），保证确定性不受 options 影响。
    const int playerFactionCount = static_cast<int>(selectedFactionIds_.size());
    turnOrder_.resize(static_cast<size_t>(playerFactionCount));
    std::iota(turnOrder_.begin(), turnOrder_.end(), 0);
    for (int i = playerFactionCount - 1; i > 0; --i) {
        const int j = rng_->get(i);  // [0, i]
        std::swap(turnOrder_[static_cast<size_t>(i)], turnOrder_[static_cast<size_t>(j)]);
    }

    // 按打乱顺序征服首都：选入列表第 i 个势力征服第 turnOrder_[i] 个首都。
    // freeArmyEnabled=false：init 阶段不触发势力8 免费产兵（用户定夺 2026-08，去掉开局免费兵）。
    // 禁用势力跳过征服 → 其首都保持中立（belongi=0，city=1），仍计入 totalCities。
    for (int i = 0; i < playerFactionCount; ++i) {
        const int factionId = selectedFactionIds_[static_cast<size_t>(i)];
        const int capIdx = turnOrder_[static_cast<size_t>(i)];
        const int capX = map_.capitalX(capIdx);
        const int capY = map_.capitalY(capIdx);
        // P12：首都格按密铺格下标（方 = y*width+x；六/三 = cellIndexAt，三角锚恒为正；
        // 半正/Laves 需带基础格序号 b）。
        const int capCell = map_.cellIndexAt(capX, capY, map_.capitalB(capIdx));
        conquerIndex(capCell, factionId, /*freeArmyEnabled=*/false);
        // P15：初始首都 = 初始城（征服后该格所属城市 id）。首都语义本阶段起生效。
        const int fid = factionId;
        Faction& f = factions_[static_cast<size_t>(fid)];
        const int capCityId = map_.atIndex(capCell).cityId;
        f.capitalState.capitalCityId = capCityId;
        // 回归：初始首都是**多格城**（锚点落在既有 2/4/6/9 级城）时，单格征服只改
        // 一格 belongi → 城市不整块转移（其余基建格仍中立）→ 势力 cityCount=0 → 立即灭亡。
        // 修复：把首都城其余基建格也逐格征服（末格触发整城转移，ownerId 归本势力、
        // lastCapturedTick=0）。init 阶段 freeArmyEnabled=false → 这些征服**不消耗 RNG**，
        // 且单格首都（常见）零额外调用 → 基线/确定性不变。
        // P12：基建格集合按密铺形状解析（cityCells；六/三角矩形循环会越界/越形状）。
        if (capCityId >= 0 && map_.city(capCityId).ownerId != fid) {
            const City& city = map_.city(capCityId);
            for (int cellIdx : map_.cityCells(city)) {
                if (cellIdx >= 0 && map_.atIndex(cellIdx).belongi != fid)
                    conquerIndex(cellIdx, fid, /*freeArmyEnabled=*/false);
            }
        }
    }
}

// P15：指定候补新都（玩家经 DebugPanel"指定首都"点击己方城市调用；AI 走 CapitalSystem）。
bool Simulation::setDesignatedCapital(int factionId, int cityId) {
    if (factionId <= 0 || factionId >= factionCount()) return false;
    Faction& f = factions_[static_cast<size_t>(factionId)];
    if (!f.alive) return false;
    if (f.capitalState.capitalCityId >= 0) return false;  // 有正式首都不可指定
    if (cityId < 0 || cityId >= map_.cityCount()) return false;
    if (map_.city(cityId).ownerId != factionId) return false;  // 城市须己方
    f.capitalState.designatedCityId = cityId;
    return true;
}

// P8：玩家科研三选一结算（Application 在科研弹窗点选后调用）。
// 应用（techIndex>=0）：升级该科技（等级+1）+ 阈值提升 + 清点。
// 跳过（techIndex==-1，2026-08 细节改进）：**下次升级所需科技点数不变**——只清空已积攒
// 的科技点与待选（科研机会消耗），阈值/等级都不变（不再有"跳过罚阈值"）。
bool Simulation::choosePlayerTech(int techIndex) {
    // 找玩家势力（aiId==1；最多一个）。
    int fid = -1;
    for (int id : selectedFactionIds_)
        if (factions_[static_cast<size_t>(id)].aiId == 1) { fid = id; break; }
    if (fid < 0) return false;
    Faction& f = factions_[static_cast<size_t>(fid)];
    if (!f.tech.researchPending) return false;
    if (techIndex >= 0) {
        // 非法候选（不在 sampled candidates 内）→ 不应用（防御）。
        bool inCandidates = false;
        for (int c : f.tech.candidates)
            if (c == techIndex) { inCandidates = true; break; }
        if (!inCandidates) return false;
        TechSystem::applyTech(*this, fid, techIndex);
        // 结算：清空科技点 + 阈值提升 + 清除待选（升级后下一阈值更高）。
        f.tech.points = 0.0;
        f.tech.threshold += config_.tech.thresholdStep;
    } else {
        // 跳过：清空已积攒科技点 + 待选（避免下次 tick 立即重触发死循环）；
        // 阈值与等级**不变**（细节改进：跳过不罚阈值）。
        f.tech.points = 0.0;
    }
    f.tech.researchPending = false;
    f.tech.candidates.clear();
    return true;
}

// 按格下标征服（全密铺统一路径；首都多格城逐格征服用）。
void Simulation::conquerIndex(int index, int factionId, bool freeArmyEnabled) {
    if (factionId < 0 || factionId >= factionCount()) {
        spdlog::error("Simulation::conquerIndex: factionId {} out of range [0,{}); ignored",
                      factionId, factionCount());
        return;
    }
    ConquerContext ctx{map_,     factions_,          *rng_, pendingSpawns_,
                       freeArmyEnabled, tickCount_,  /*originIndex=*/-1,
                       /*attackerUnitType=*/-1,
                       /*pendingDemolitions=*/&pendingDemolitions_,
                       /*sourceCategory=*/kCreditFromUnit,
                       /*attackerX=*/0.0,
                       /*attackerY=*/0.0,
                       /*attackerPosValid=*/false};
    factions_[static_cast<size_t>(factionId)].conquerIndex(ctx, index);
}

// 建筑事项入队（规格 §4.2）：**入队时**即判定格子合法性；失败拒绝入队（不静默丢弃）。
// 队列满 → 告警 + false（不静默丢弃）。全程不消耗 Rng（入队只改自身状态）。
bool Simulation::enqueueBuildOrder(int factionId, const BuildOrder& order) {
    if (factionId <= 0 || factionId >= factionCount()) {
        spdlog::error("enqueueBuildOrder: factionId {} out of range [1,{})", factionId,
                      factionCount());
        return false;
    }
    Faction& faction = factions_[static_cast<size_t>(factionId)];
    if (!faction.alive) return false;
    if (static_cast<int>(faction.buildQueue.size()) >= config_.buildingsCfg.queueLimit) {
        spdlog::warn("enqueueBuildOrder: faction {} build queue is full ({} items); order rejected",
                     factionId, faction.buildQueue.size());
        return false;
    }
    if (!BuildingRules::canEnqueue(*this, factionId, order.type, order.cellIndex)) {
        spdlog::debug("enqueueBuildOrder rejected: faction {} building {} cell {}", factionId,
                      static_cast<int>(order.type), order.cellIndex);
        return false;
    }
    faction.buildQueue.push_back(order);
    return true;
}

// 拆除队列中的**建造项**（规格 §4.3/§6.6）：直接删除该项，不入队、不涉及费用、不退款。
bool Simulation::demolishQueuedOrder(int factionId, int cellIndex) {
    if (factionId <= 0 || factionId >= factionCount()) return false;
    Faction& faction = factions_[static_cast<size_t>(factionId)];
    for (auto it = faction.buildQueue.begin(); it != faction.buildQueue.end(); ++it) {
        if (it->cellIndex != cellIndex) continue;
        faction.buildQueue.erase(it);
        return true;
    }
    return false;
}

// 拆除**已建成**建筑（规格 §6.6）：不走队列、立即生效（用户定夺："不应入队拆除，直接生效"）。
// 不返还经济、不触发 onDestroy；建筑数双簿记在此就地同步（下一 tick 的对账会再收敛一次）。
bool Simulation::demolishBuilding(int factionId, int cellIndex) {
    if (factionId <= 0 || factionId >= factionCount()) return false;
    Faction& faction = factions_[static_cast<size_t>(factionId)];
    if (!faction.alive) return false;
    if (!BuildingRules::canDemolish(*this, factionId, cellIndex)) return false;
    const int buildingId = map_.buildingAt(cellIndex);
    if (buildingId < 0) return false;
    map_.removeBuilding(buildingId);
    faction.buildingCount = map_.buildingCountOf(factionId);
    spdlog::debug("demolishBuilding: faction {} demolished building {} at cell {}", factionId,
                  buildingId, cellIndex);
    return true;
}

void Simulation::processPendingSpawns() {
    for (const auto& ps : pendingSpawns_) {
        SpawnSystem::spawnArmy(*this, ps.x, ps.y, ps.factionId, static_cast<ArmyType>(ps.type));
    }
    pendingSpawns_.clear();
}

void Simulation::tick() {
    // §2.10 顺序：军队（移动+战斗）→ 势力8 免费兵（原版征服时即产，故紧随军队阶段）
    // → P9 周期射击（UnitAction）→ P9 子弹求解（Projectile）→ 经济（回合顺序洗牌 + 累积）
    // → 产兵 → 特效（爆炸/地雷/激光）→ 死亡处理 → ttime++ → 灭亡/统一检测（P4）→ go_sea。
    // 性能剖析（可选）：用单个 LAMBDA 把每阶段包成计时，非剖析态仅一次 bool 判断（零度量开销）。
    using Clock = std::chrono::steady_clock;
    const auto stage = [this](SimStage s, auto&& fn) {
        if (!profiler_.enabled) {
            fn();
            return;
        }
        const auto t0 = Clock::now();
        fn();
        auto& p = profiler_.phases[static_cast<size_t>(s)];
        p.ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
        ++p.calls;
    };
    stage(SimStage::Movement, [&] { MovementSystem::update(*this); });
    // 建筑系统 §3：移动/战斗产生的易主记录在这里对账（消费拆除记录 → onDestroy 效果）。
    stage(SimStage::BuildingReconcile, [&] { BuildingReconcileSystem::update(*this); });
    stage(SimStage::PendingSpawn, [&] { processPendingSpawns(); });
    stage(SimStage::UnitAction, [&] { UnitActionSystem::update(*this); });   // P9：周期发射 + 炮塔射击
    stage(SimStage::Projectile, [&] { ProjectileSystem::update(*this); });   // P9：子弹移动/命中/占领/超时
    stage(SimStage::Economy, [&] { EconomySystem::update(*this); });
    // 建筑 §3/§4.3：队首结算（扣费 + 建造）→ AI 决策入队；顺序在经济之后、产兵之前。
    stage(SimStage::Building, [&] { BuildingSystem::update(*this); });
    stage(SimStage::Production, [&] { ProductionSystem::update(*this); });
    stage(SimStage::CombatEffect, [&] { CombatEffectSystem::update(*this); });
    stage(SimStage::Death, [&] { DeathSystem::flush(*this); });
    // 建筑 §3：第二阶段对账 —— 处理 CombatEffect 阶段（爆炸/激光）新产生的易主。
    stage(SimStage::BuildingReconcile, [&] { BuildingReconcileSystem::update(*this); });
    stage(SimStage::Capital, [&] { CapitalSystem::update(*this); });  // P15：迁都状态机（纯逻辑、无 RNG；先于灭亡检测，顺序固定）
    stage(SimStage::Tech, [&] { TechSystem::update(*this); });     // P8：科技（点累积 + 阈值科研；AI 消耗 RNG，确定性）
    const auto t_book = profiler_.enabled ? Clock::now() : Clock::time_point{};
    ++tickCount_;
    goSeaProbability_ += config_.sea.goSeaIncrease;
    if (profiler_.enabled) {
        auto& p = profiler_.phases[static_cast<size_t>(SimStage::MiscTick)];
        p.ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t_book).count());
        ++p.calls;
        const auto t_det = Clock::now();
        detectAnnihilationAndUnification();  // 纯逻辑，不消耗 Rng
        auto& d = profiler_.phases[static_cast<size_t>(SimStage::Detect)];
        d.ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t_det).count());
        ++d.calls;
    } else {
        detectAnnihilationAndUnification();
    }
}

std::vector<DeathEvent> Simulation::takeDeaths() {
    std::vector<DeathEvent> out;
    std::swap(out, deaths_);
    return out;
}

std::vector<GameEvent> Simulation::takeEvents() {
    std::vector<GameEvent> out;
    std::swap(out, events_);
    return out;
}

int Simulation::countArmies(int factionId) const {
    // 兵带 Collider（特效不带）→ 视图取兵；忽略 Dead 标记（待销毁的当轮已计）。
    // P9：子弹也有 Collider → 用 Projectile 标志组件排除（防子弹被算作活兵 → 灭亡误判）。
    const auto& reg = registry_;
    int n = 0;
    for (auto e : reg.view<comp::FactionId, comp::Collider>()) {
        if (reg.all_of<comp::Dead>(e)) continue;
        if (reg.all_of<comp::Projectile>(e)) continue;
        if (reg.get<comp::FactionId>(e).value == factionId) ++n;
    }
    return n;
}

int Simulation::countEffects(int factionId) const {
    // CombatEffect entities carry CombatEffectTypeId; destruction is direct (no Dead marker).
    const auto& reg = registry_;
    int n = 0;
    for (auto e : reg.view<comp::FactionId, comp::CombatEffectTypeId>()) {
        if (reg.get<comp::FactionId>(e).value == factionId) ++n;
    }
    return n;
}

void Simulation::detectAnnihilationAndUnification() {
    // 防空：默认 Simulation（未 init）factions 为空 → 直接跳过（tick 冒烟测试依赖此，
    // 与 EconomySystem 同款防线）。
    if (factions_.size() < 2) return;
    // 灭亡判定（思路 6.0.5：城市/兵力/效果全灭才算灭亡）：
    // 在 tick 末尾（特效结算、死亡处理之后）执行 → 残留地雷/激光/爆炸的势力不误报。
    // 置 alive=false 会冻结该势力经济/产兵——灭亡势力无城市不可恢复，属预期（P4 基线 hash 更新）。
    for (int id : selectedFactionIds_) {
        Faction& f = factions_[static_cast<size_t>(id)];
        if (!f.alive) continue;
        // 建筑系统 §9：灭亡判定加一条 buildingCountOf == 0（只剩建筑的势力视为存活）。
        if (f.cityCount == 0 && f.buildingCount == 0 && countArmies(id) == 0
            && countEffects(id) == 0) {
            f.alive = false;
            f.buildQueue.clear();  // 建筑 §4.3：势力灭亡 → 清空事项队列
            GameEvent annihilated;
            annihilated.kind = GameEventKind::FactionAnnihilated;
            annihilated.factionId = id;
            annihilated.tick = tickCount_;
            events_.push_back(std::move(annihilated));
        }
    }
    // 统一判定：alive 可玩势力恰剩一个 → 该势力统一；或剩多个但**同属一个联盟**
    //（allianceId 非负且全体一致）→ 该联盟共同统一。无联盟 / 分属不同联盟 / 有未入盟者 → 未统一。
    // 恰一次（unificationEmitted_ 防重）；无联盟时与旧行为逐位一致。
    if (unificationEmitted_) return;
    SimulationUnificationResult result = unificationResult();
    if (!result.achieved) return;
    unificationEmitted_ = true;
    // P11：统一时刻截止统计（此后 record* 全部忽略，冻结）。
    stats_.cutoffTick = tickCount_;
    // 结构化事件：只发"谁统一了"；文案（"势力 X 统一天下"/"联盟 N（A、B）统一天下"）
    // 与成员名着色由 UI 层按 factionIds 组装（.docs/工程规范.md「展示文本不进模拟核心」）。
    GameEvent unified;
    unified.kind = GameEventKind::Unification;
    unified.factionId = result.factionId;
    unified.data = result.allianceId;
    unified.factionIds = std::move(result.factionIds);
    unified.tick = tickCount_;
    events_.push_back(std::move(unified));
}

SimulationUnificationResult Simulation::unificationResult() const {
    SimulationUnificationResult result;
    if (factions_.size() < 2) return result;

    int sharedAlliance = -1;
    bool allianceConsistent = true;
    for (int id : selectedFactionIds_) {
        const Faction& faction = factions_[static_cast<size_t>(id)];
        if (!faction.alive) continue;
        if (result.factionIds.empty()) {
            sharedAlliance = faction.allianceId;
        } else if (faction.allianceId != sharedAlliance) {
            allianceConsistent = false;
        }
        result.factionIds.push_back(id);
    }
    if (result.factionIds.empty()) return result;
    if (result.factionIds.size() > 1 && !(allianceConsistent && sharedAlliance >= 0))
        return result;

    result.achieved = true;
    result.factionId = result.factionIds.front();
    result.allianceId = sharedAlliance;
    return result;
}

}  // namespace lw
