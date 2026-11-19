// Headless.cpp — 无头 CLI 运行 + 终局摘要（Phase 6）。
#include "replay/Headless.h"

#include <spdlog/spdlog.h>

#include <chrono>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <utility>

#include "campaign/Campaign.h"
#include "campaign/CampaignRun.h"
#include "core/Simulation.h"
#include "core/Paths.h"
#include "replay/Cli.h"
#include "replay/Snapshot.h"
#include "sim/components.h"
#include "world/MapGenerator.h"

namespace lw {

namespace {
using Clock = std::chrono::steady_clock;
}  // namespace

std::string formatSummary(const Simulation& sim, std::uint32_t seed) {
    std::ostringstream oss;
    oss << "[summary] seed=" << seed << " mapSeed=" << sim.mapSeed() << " ticks=" << sim.tickCount()
        << " state_hash=0x" << std::hex << fnv1a64(Snapshot::serialize(sim)) << std::dec << "\n";

    int landTotal = 0;
    int armyTotal = 0;
    for (int id : sim.selectedFactionIds()) {
        const auto& f = sim.faction(id);
        int army = 0;
        for (auto e : sim.registry().view<comp::Position, comp::Collider, comp::FactionId>()) {
            if (sim.registry().get<comp::FactionId>(e).value == id &&
                !sim.registry().all_of<comp::Dead>(e) &&
                !sim.registry().all_of<comp::Projectile>(e))  // P9.3：子弹不算活兵（与 countArmies 一致）
                ++army;
        }
        landTotal += f.landCount;
        armyTotal += army;
        oss << "  " << id << " land=" << f.landCount << " city=" << f.cityCount
            << " army=" << army << " economy=" << std::fixed << std::setprecision(3)
            << f.economy << " alive=" << (f.alive ? 1 : 0) << "\n";
    }
    oss << "  total land=" << landTotal << " army=" << armyTotal << "\n";
    return oss.str();
}

int runHeadless(const CliOptions& opts) {
    const auto t0 = Clock::now();
    // 普通无头运行默认随机；CLI replay 在解析阶段显式固定为 seed 42。
    const std::uint32_t seed = opts.seedSet ? opts.seed : Rng::randomSeed();

    Simulation sim;
    if (!opts.campaignLevel.empty()) {
        const Config config = opts.configPath.empty()
                                  ? Config::loadFromFile(kDefaultConfigPath)
                                  : Config::loadFromFile(opts.configPath);
        CampaignLibrary library;
        std::string error;
        if (!library.load(config, kLevelDataDir, kScenarioDataDir, kMapDataDir, &error)) {
            spdlog::error("加载关卡失败: {}", error);
            return 1;
        }
        if (!library.graphError().empty()) {
            spdlog::error("关卡前置关系无效: {}", library.graphError());
            return 1;
        }
        const CampaignLevelContent* content = library.find(opts.campaignLevel);
        if (content == nullptr) {
            spdlog::error("未找到关卡 '{}'", opts.campaignLevel);
            return 1;
        }
        CampaignRun run;
        if (!run.start(config, *content, sim, &error)) {
            spdlog::error("关卡启动失败: {}", error);
            return 1;
        }
        for (int i = 0; i < opts.ticks && !run.completed(); ++i) run.advance(sim);
        if (run.completed()) {
            const CampaignOutcome& outcome = run.outcome();
            std::cout << "[campaign] level=" << content->level.id
                      << " result="
                      << (outcome.kind == CampaignOutcome::Kind::Victory ? "victory"
                                                                          : "defeat")
                      << " tick=" << outcome.tick
                      << " reason_code=" << campaignOutcomeReasonName(outcome.reasonCode)
                      << " reason=" << outcome.reason << "\n";
        } else {
            std::cout << "[campaign] level=" << content->level.id
                      << " result=unfinished tick=" << sim.tickCount()
                      << " progress=" << campaignObjectiveProgress(sim, run) << "\n";
        }
        if (opts.summary) std::cout << formatSummary(sim, content->level.seed);
        if (!opts.savePath.empty()) {
            if (!Snapshot::saveToFile(sim, opts.savePath, &error)) {
                spdlog::error("save failed: {}", error);
                return 1;
            }
        }
        std::cout.flush();
        return 0;
    } else if (!opts.loadPath.empty()) {
        std::string err;
        if (!Snapshot::loadFromFile(sim, opts.loadPath, &err)) {
            spdlog::error("load failed: {}", err);
            return 1;
        }
        spdlog::info("loaded snapshot '{}' (tick {})", opts.loadPath, sim.tickCount());
    } else {
        Config cfg = opts.configPath.empty() ? Config::loadFromFile(kDefaultConfigPath)
                                             : Config::loadFromFile(opts.configPath);
        std::optional<MapDefinition> generated;
        if (!opts.mapPath.empty()) {
            cfg.map.file = opts.mapPath;
        } else {
            const TilingType tiling = opts.tilingSet ? tilingFromName(opts.tiling)
                                                     : cfg.map.tilingType();
            MapGenParams params{cfg.map.width, cfg.map.height, 0.40, 0.08, 0.02,
                                opts.riverDensity, opts.swampDensity, false, tiling,
                                cfg.map.forceCoastRangeMultiplier,
                                cfg.map.forceCoastStrengthMultiplier};
            MapDefinition definition;
            const std::uint32_t mapSeed = opts.mapSeedSet ? opts.mapSeed : seed;
            if (!MapGenerator::generate(mapSeed, params, definition, cfg.city, cfg.river.gen,
                                        cfg.map)) {
                spdlog::error("random map generation failed");
                return 1;
            }
            cfg.map.width = definition.cols;
            cfg.map.height = definition.rows;
            cfg.map.tiling = tilingName(definition.tiling);
            generated = std::move(definition);
        }
        // P6 RNG 分离：主种子 seed；地图种子默认 = 主种子，可用 --map-seed 覆盖。
        sim = Simulation(cfg, seed, opts.mapSeedSet ? opts.mapSeed : seed);
        if (generated) sim.setMapDefinition(std::move(*generated));
        if (!sim.init()) {
            spdlog::error("simulation init failed (map missing?)");
            return 1;
        }
    }

    for (int i = 0; i < opts.ticks; ++i) sim.tick();

    if (!opts.savePath.empty()) {
        std::string err;
        if (!Snapshot::saveToFile(sim, opts.savePath, &err)) {
            spdlog::error("save failed: {}", err);
            return 1;
        }
        spdlog::info("snapshot saved to '{}' (tick {})", opts.savePath, sim.tickCount());
    }

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0)
                             .count();
    if (opts.summary) {
        std::cout << formatSummary(sim, seed);
        std::cout.flush();
    }
    spdlog::info("elapsed {} ms for {} ticks", elapsed, opts.ticks);
    return 0;
}

}  // namespace lw
