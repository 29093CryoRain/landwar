#pragma once

#include <filesystem>
#include <set>
#include <string>

#include "core/Paths.h"

namespace lw::campaign {

class CampaignProgress {
public:
    explicit CampaignProgress(std::filesystem::path path = kDefaultCampaignProgressPath);

    bool load();
    bool save();
    bool reset();

    const std::set<std::string>& completedLevelIds() const { return completedLevelIds_; }
    double viewX() const { return viewX_; }
    bool dirty() const { return dirty_; }
    const std::string& loadError() const { return loadError_; }
    const std::string& saveError() const { return saveError_; }

    void setViewX(double viewX);
    void markCompleted(const std::string& levelId);

private:
    std::filesystem::path path_;
    std::set<std::string> completedLevelIds_;
    double viewX_ = 0.0;
    bool dirty_ = false;
    std::string loadError_;
    std::string saveError_;
};

}  // namespace lw::campaign
