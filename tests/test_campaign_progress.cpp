#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>

#include "campaign/CampaignProgress.h"

namespace {

namespace fs = std::filesystem;
using lw::campaign::CampaignProgress;

class CampaignProgressTest : public testing::Test {
protected:
    void SetUp() override {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        directory = fs::temp_directory_path() / ("landwar-progress-" + std::to_string(stamp));
        ASSERT_TRUE(fs::create_directory(directory));
        path = directory / "campaign.json";
    }

    void TearDown() override {
        std::error_code error;
        fs::remove_all(directory, error);
        EXPECT_FALSE(error) << error.message();
    }

    std::string fileContents() const {
        std::ifstream file(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }

    fs::path directory;
    fs::path path;
};

TEST_F(CampaignProgressTest, MissingThenRoundTripAndReplace) {
    CampaignProgress progress(path);
    ASSERT_TRUE(progress.load()) << progress.loadError();
    EXPECT_TRUE(progress.completedLevelIds().empty());
    EXPECT_EQ(progress.viewX(), 0.0);

    progress.markCompleted("removed-level");
    ASSERT_TRUE(progress.save()) << progress.saveError();
    progress.markCompleted("first");
    progress.markCompleted("first");
    progress.setViewX(360.5);
    ASSERT_TRUE(progress.save()) << progress.saveError();
    EXPECT_FALSE(progress.dirty());

    CampaignProgress reopened(path);
    ASSERT_TRUE(reopened.load()) << reopened.loadError();
    EXPECT_EQ(reopened.completedLevelIds(), (std::set<std::string>{"first", "removed-level"}));
    EXPECT_EQ(reopened.viewX(), 360.5);
    const std::string contents = fileContents();
    EXPECT_LT(contents.find("\"first\""), contents.find("\"removed-level\""));
    EXPECT_EQ(contents.find("\"first\""), contents.rfind("\"first\""));
}

TEST_F(CampaignProgressTest, CorruptionAndUnknownVersionsSurviveUntilReset) {
    struct InvalidProgress {
        std::string contents;
        std::string expectedError;
    };
    for (const InvalidProgress& input : {
             InvalidProgress{"{ invalid", "JSON 解析失败"},
             InvalidProgress{R"({"version":2,"completedLevelIds":[]})", "version: 应为 1"},
             InvalidProgress{R"({"version":1,"completedLevelIds":[17]})",
                             "completedLevelIds[0]: 应为非空关卡 ID"},
             InvalidProgress{R"({"version":1,"completedLevelIds":[],"viewX":-2})",
                             "viewX: 应为有限非负数"},
         }) {
        std::ofstream(path, std::ios::binary) << input.contents;
        CampaignProgress progress(path);
        ASSERT_FALSE(progress.load());
        EXPECT_NE(progress.loadError().find("campaign.json"), std::string::npos);
        EXPECT_NE(progress.loadError().find(input.expectedError), std::string::npos)
            << progress.loadError();
        EXPECT_FALSE(progress.save());
        EXPECT_FALSE(progress.saveError().empty());
        EXPECT_EQ(fileContents(), input.contents);
        progress.markCompleted("session");
        EXPECT_FALSE(progress.save());
        EXPECT_TRUE(progress.completedLevelIds().contains("session"));
        EXPECT_TRUE(progress.dirty());
        EXPECT_EQ(fileContents(), input.contents);

        ASSERT_TRUE(progress.reset()) << progress.saveError();
        EXPECT_TRUE(progress.loadError().empty());
        CampaignProgress reopened(path);
        ASSERT_TRUE(reopened.load()) << reopened.loadError();
        EXPECT_TRUE(reopened.completedLevelIds().empty());
    }
}

TEST_F(CampaignProgressTest, FailedReplacementRetainsPendingStateAndCleansTemporaryFile) {
    CampaignProgress progress(path);
    ASSERT_TRUE(progress.load()) << progress.loadError();
    ASSERT_TRUE(fs::create_directory(path));
    progress.markCompleted("first");
    progress.setViewX(80.25);
    EXPECT_FALSE(progress.save());
    EXPECT_TRUE(progress.dirty());
    EXPECT_FALSE(progress.saveError().empty());
    EXPECT_TRUE(fs::is_directory(path));
    EXPECT_EQ(std::distance(fs::directory_iterator(directory), fs::directory_iterator{}), 1);

    ASSERT_TRUE(fs::remove(path));
    ASSERT_TRUE(progress.save()) << progress.saveError();
    EXPECT_FALSE(progress.dirty());
    CampaignProgress reopened(path);
    ASSERT_TRUE(reopened.load()) << reopened.loadError();
    EXPECT_TRUE(reopened.completedLevelIds().contains("first"));
    EXPECT_EQ(reopened.viewX(), 80.25);
}

}  // namespace
