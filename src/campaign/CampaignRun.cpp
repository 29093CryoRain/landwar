#include "campaign/CampaignRun.h"

#include <algorithm>
#include <sstream>
#include <utility>

#include "core/Simulation.h"
#include "sim/ConquestRules.h"

namespace lw {

const char* campaignOutcomeReasonName(CampaignOutcome::Reason reason) {
    switch (reason) {
        case CampaignOutcome::Reason::None: return "none";
        case CampaignOutcome::Reason::PlayerEliminated: return "player_eliminated";
        case CampaignOutcome::Reason::RescueTargetEliminated:
            return "rescue_target_eliminated";
        case CampaignOutcome::Reason::ObjectiveCompleted: return "objective_completed";
        case CampaignOutcome::Reason::TimeExpired: return "time_expired";
    }
    return "none";
}

namespace {

bool factionAlive(const Simulation& sim, int factionId) {
    return factionId > 0 && factionId < sim.factionCount() && sim.faction(factionId).alive;
}

bool alliedWithPlayer(const Simulation& sim, int owner, int playerFaction) {
    if (owner == playerFaction) return true;
    return factionAlive(sim, owner) && factionAlive(sim, playerFaction)
           && areAllied(sim.factions(), owner, playerFaction);
}

bool captureCitiesAllied(const Simulation& sim, const CampaignObjective& objective,
                         int playerFaction) {
    if (objective.cityAnchors.empty()) return false;
    return std::all_of(
        objective.cityAnchors.begin(), objective.cityAnchors.end(),
        [&](int anchor) {
            const auto city = std::find_if(
                sim.map().cities().begin(), sim.map().cities().end(),
                [&](const City& value) { return value.baseIndex == anchor; });
            return city != sim.map().cities().end()
                   && alliedWithPlayer(sim, city->ownerId, playerFaction);
        });
}

bool playerUnified(const Simulation& sim, int playerFaction) {
    const SimulationUnificationResult result = sim.unificationResult();
    return result.achieved
           && std::find(result.factionIds.begin(), result.factionIds.end(), playerFaction)
                  != result.factionIds.end();
}

}  // namespace

bool CampaignRun::start(const Config& config, const CampaignLevelContent& content,
                        Simulation& sim,
                        std::string* error) {
    const CampaignLevel& level = content.level;
    started_ = false;
    resultDismissed_ = false;
    attemptedTicks_ = 0;
    outcome_ = CampaignOutcome{};
    levelId_ = level.id;
    objective_ = level.objective;

    // Build transactionally so a tick-0 rejection leaves the caller's simulation untouched.
    Simulation staged;
    if (!buildCampaignSimulation(content, config, staged, error)) return false;
    const CampaignOutcome initial = evaluate(staged);
    if (initial.kind == CampaignOutcome::Kind::Victory) {
        if (error) *error = level.path + ": 目标在 tick 0 已达成";
        return false;
    }
    if (initial.kind == CampaignOutcome::Kind::Defeat) {
        if (error) *error = level.path + ": 目标在 tick 0 已失败: " +
                            initial.reason;
        return false;
    }
    sim = std::move(staged);
    started_ = true;
    return true;
}

bool CampaignRun::advance(Simulation& sim) {
    if (!started_ || completed()) return false;
    sim.tick();
    ++attemptedTicks_;
    outcome_ = evaluate(sim);
    return completed();
}

CampaignOutcome CampaignRun::evaluate(const Simulation& sim) const {
    CampaignOutcome result;
    result.tick = sim.tickCount();
    if (!factionAlive(sim, kCampaignPlayerFaction)) {
        return {CampaignOutcome::Kind::Defeat, result.tick, "玩家势力灭亡",
                CampaignOutcome::Reason::PlayerEliminated};
    }
    if (objective_.type == CampaignObjectiveType::Rescue
        && (!objective_.targetFaction
            || !factionAlive(sim, *objective_.targetFaction))) {
        return {CampaignOutcome::Kind::Defeat, result.tick, "营救目标灭亡",
                CampaignOutcome::Reason::RescueTargetEliminated};
    }

    bool success = false;
    switch (objective_.type) {
        case CampaignObjectiveType::Unify:
            success = playerUnified(sim, kCampaignPlayerFaction);
            break;
        case CampaignObjectiveType::Survive:
            success = sim.tickCount() >= objective_.durationTicks;
            break;
        case CampaignObjectiveType::Eliminate:
            success = objective_.targetFaction
                      && !factionAlive(sim, *objective_.targetFaction);
            break;
        case CampaignObjectiveType::Rescue:
            success = objective_.targetFaction
                      && factionAlive(sim, *objective_.targetFaction)
                      && playerUnified(sim, kCampaignPlayerFaction);
            break;
        case CampaignObjectiveType::CaptureCity: {
            success = captureCitiesAllied(sim, objective_, kCampaignPlayerFaction);
            break;
        }
    }
    if (success)
        return {CampaignOutcome::Kind::Victory, sim.tickCount(), "目标达成",
                CampaignOutcome::Reason::ObjectiveCompleted};
    if (objective_.timeLimitTicks > 0 && sim.tickCount() >= objective_.timeLimitTicks)
        return {CampaignOutcome::Kind::Defeat, sim.tickCount(), "时间耗尽",
                CampaignOutcome::Reason::TimeExpired};
    return result;
}

std::string campaignObjectiveProgress(const Simulation& sim, const CampaignRun& run) {
    if (!run.started()) return "尚未开始";
    if (run.completed())
        return (run.outcome().kind == CampaignOutcome::Kind::Victory ? "胜利 · " : "失败 · ")
               + run.outcome().reason;

    std::ostringstream out;
    const CampaignObjective& objective = run.objective();
    switch (objective.type) {
        case CampaignObjectiveType::Unify:
            out << "尚未统一";
            break;
        case CampaignObjectiveType::Survive:
            out << "存活 " << (sim.tickCount() < run.targetTick()
                                   ? run.targetTick() - sim.tickCount()
                                   : 0)
                << " tick";
            break;
        case CampaignObjectiveType::Eliminate:
            out << "目标势力 "
                << (objective.targetFaction && *objective.targetFaction > 0
                            && *objective.targetFaction < sim.factionCount()
                            && sim.faction(*objective.targetFaction).alive
                        ? "存活"
                        : "已灭亡");
            break;
        case CampaignObjectiveType::Rescue:
            out << "营救对象 "
                << (objective.targetFaction && *objective.targetFaction > 0
                            && *objective.targetFaction < sim.factionCount()
                            && sim.faction(*objective.targetFaction).alive
                        ? "存活"
                        : "灭亡");
            break;
        case CampaignObjectiveType::CaptureCity: {
            int captured = 0;
            for (int anchor : objective.cityAnchors) {
                const auto city = std::find_if(
                    sim.map().cities().begin(), sim.map().cities().end(),
                    [&](const City& value) { return value.baseIndex == anchor; });
                if (city != sim.map().cities().end()
                    && alliedWithPlayer(sim, city->ownerId, kCampaignPlayerFaction)) {
                    ++captured;
                }
            }
            if (objective.cityAnchors.size() == 1) {
                const int anchor = objective.cityAnchors.front();
                const auto city = std::find_if(
                    sim.map().cities().begin(), sim.map().cities().end(),
                    [&](const City& value) { return value.baseIndex == anchor; });
                out << "目标城归属 "
                    << (city == sim.map().cities().end() ? "缺失"
                                                        : std::to_string(city->ownerId));
            } else {
                out << "目标城 " << captured << "/" << objective.cityAnchors.size();
            }
            break;
        }
    }
    if (run.hasDeadline()) {
        const std::uint64_t remaining =
            sim.tickCount() < run.deadlineTick() ? run.deadlineTick() - sim.tickCount() : 0;
        out << " · 剩余 " << remaining << " tick";
    }
    return out.str();
}

}  // namespace lw
