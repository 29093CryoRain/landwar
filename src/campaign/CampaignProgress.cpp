#include "campaign/CampaignProgress.h"

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <system_error>
#include <utility>

#include <nlohmann/json.hpp>

namespace lw::campaign {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr int kProgressVersion = 1;

std::string withPath(const fs::path& path, const std::string& error) {
    const auto utf8 = path.u8string();
    return std::string(utf8.begin(), utf8.end()) + ": " + error;
}

std::error_code fileError() {
    return {errno ? errno : EIO, std::generic_category()};
}

std::error_code replaceFile(const fs::path& path, const std::string& contents) {
    static std::atomic_uint64_t nextId{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path temporary;
    std::FILE* file = nullptr;
    for (int attempt = 0; attempt < 16 && !file; ++attempt) {
        temporary = path;
        temporary += "." + std::to_string(stamp) + "." + std::to_string(nextId++) + ".tmp";
#ifdef _WIN32
        file = _wfopen(temporary.c_str(), L"wbx");
#else
        file = std::fopen(temporary.c_str(), "wbx");
#endif
        if (!file && errno != EEXIST) {
            return fileError();
        }
    }
    if (!file) {
        return fileError();
    }

    std::error_code error;
    if (std::fwrite(contents.data(), 1, contents.size(), file) != contents.size()) {
        error = fileError();
    }
    if (std::fclose(file) != 0 && !error) {
        error = fileError();
    }
    if (!error) {
        fs::rename(temporary, path, error);
    }
    if (error) {
        std::error_code cleanupError;
        fs::remove(temporary, cleanupError);
    }
    return error;
}

}  // namespace

CampaignProgress::CampaignProgress(fs::path path) : path_(std::move(path)) {}

bool CampaignProgress::load() {
    completedLevelIds_.clear();
    viewX_ = 0.0;
    dirty_ = false;
    loadError_.clear();
    saveError_.clear();

    const auto fail = [this](const std::string& error) {
        loadError_ = withPath(path_, error);
        return false;
    };
    std::error_code error;
    const auto info = fs::symlink_status(path_, error);
    if (info.type() == fs::file_type::not_found) {
        return true;
    }
    if (error) {
        return fail("无法检查进度档状态: " + error.message());
    }
    if (!fs::is_regular_file(path_, error)) {
        return fail(error ? "无法检查进度档类型: " + error.message()
                          : "该路径不是进度档文件");
    }
    std::ifstream stream(path_, std::ios::binary);
    if (!stream) {
        return fail("无法打开进度档文件");
    }

    try {
        const auto contents = json::parse(stream);
        if (!contents.is_object()) {
            return fail("根节点必须是对象");
        }
        const auto version = contents.find("version");
        if (version == contents.end() || !version->is_number_integer() || *version != kProgressVersion) {
            return fail("version: 应为 " + std::to_string(kProgressVersion) + "，实际为 " +
                        (version == contents.end() ? "缺失" : version->dump()));
        }
        const auto completed = contents.find("completedLevelIds");
        if (completed == contents.end() || !completed->is_array()) {
            return fail("completedLevelIds: 应为数组");
        }
        std::set<std::string> ids;
        for (std::size_t i = 0; i < completed->size(); ++i) {
            const auto& id = (*completed)[i];
            if (!id.is_string() || id.get_ref<const std::string&>().empty()) {
                return fail("completedLevelIds[" + std::to_string(i)
                            + "]: 应为非空关卡 ID");
            }
            ids.insert(id.get_ref<const std::string&>());
        }
        const auto view = contents.find("viewX");
        if (view != contents.end()) {
            if (!view->is_number()) {
                return fail("viewX: 应为有限非负数");
            }
            const double value = view->get<double>();
            if (!std::isfinite(value) || value < 0.0) {
                return fail("viewX: 应为有限非负数");
            }
            viewX_ = value;
        }
        completedLevelIds_ = std::move(ids);
        return true;
    } catch (const json::exception& ex) {
        return fail("JSON 解析失败: " + std::string(ex.what()));
    }
}

bool CampaignProgress::save() {
    if (!loadError_.empty()) {
        saveError_ = loadError_;
        return false;
    }
    if (!dirty_) {
        return true;
    }

    std::error_code error;
    if (path_.has_parent_path()) {
        fs::create_directories(path_.parent_path(), error);
    }
    if (error) {
        saveError_ = withPath(path_, "无法创建进度档目录: " + error.message());
        return false;
    }
    try {
        const json contents = {{"version", kProgressVersion},
                               {"completedLevelIds", completedLevelIds_},
                               {"viewX", viewX_}};
        error = replaceFile(path_, contents.dump(2) + '\n');
    } catch (const json::exception& ex) {
        saveError_ = withPath(path_, "序列化进度档失败: " + std::string(ex.what()));
        return false;
    }
    if (error) {
        saveError_ = withPath(path_, "无法写入进度档: " + error.message());
        return false;
    }
    dirty_ = false;
    saveError_.clear();
    return true;
}

bool CampaignProgress::reset() {
    completedLevelIds_.clear();
    loadError_.clear();
    dirty_ = true;
    return save();
}

void CampaignProgress::setViewX(double viewX) {
    if (std::isfinite(viewX) && viewX >= 0.0 && viewX_ != viewX) {
        viewX_ = viewX;
        dirty_ = true;
    }
}

void CampaignProgress::markCompleted(const std::string& levelId) {
    assert(!levelId.empty());
    if (completedLevelIds_.insert(levelId).second) {
        dirty_ = true;
    }
}

}  // namespace lw::campaign
