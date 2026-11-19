#pragma once

#include <cstdint>
#include <string>

#include "campaign/Campaign.h"

namespace lw {

class Simulation;

// One live level attempt. Simulation remains owned by Application so normal battlefield UI can
// use it directly; this class tracks authored objective state and the first terminal outcome.
class CampaignRun {
public:
    bool start(const Config& config, const CampaignLevelContent& content, Simulation& sim,
               std::string* error = nullptr);
    // Advances exactly one simulation tick and stops recording at the first terminal outcome.
    bool advance(Simulation& sim);

    const std::string& levelId() const { return levelId_; }
    const CampaignObjective& objective() const { return objective_; }
    std::uint64_t attemptedTicks() const { return attemptedTicks_; }
    std::uint64_t deadlineTick() const { return objective_.timeLimitTicks; }
    std::uint64_t targetTick() const { return objective_.durationTicks; }
    bool hasDeadline() const { return objective_.timeLimitTicks > 0; }
    bool hasTargetTick() const { return objective_.durationTicks > 0; }

    bool started() const { return started_; }
    bool completed() const { return outcome_.kind != CampaignOutcome::Kind::None; }
    bool resultDismissed() const { return resultDismissed_; }
    void dismissResult() { resultDismissed_ = true; }
    const CampaignOutcome& outcome() const { return outcome_; }

private:
    CampaignOutcome evaluate(const Simulation& sim) const;

    bool started_ = false;
    bool resultDismissed_ = false;
    std::string levelId_;
    CampaignObjective objective_;
    std::uint64_t attemptedTicks_ = 0;
    CampaignOutcome outcome_;
};

std::string campaignObjectiveProgress(const Simulation& sim, const CampaignRun& run);

}  // namespace lw
