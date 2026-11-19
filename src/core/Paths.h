// Paths.h — 路径约定（2026-08 工程改进：资产与运行期产物分离）。
//
// 资产（只读、随源码分发，位于 data/）：
//   army*.png、config.jsonc 及其配置分片、towers.png 等。
// 开发者地图（可编辑、随项目管理，位于 data/maps/）：
//   data/maps/*.landmap
// 运行期产物（可写、可丢弃、不进版本库，位于 userdata/）：
//   userdata/options.json        菜单选项（开始游戏时保存、启动读取）
//   userdata/screenshots/        F12 / QA 钩子截图
//
// 约定：从项目根运行（data/ 相对 CWD 解析）是既定约束（见 README）。
// 本模块只提供路径字符串与目录创建；文件读写仍由各调用方负责。
#pragma once

#include <string>
#include <vector>

namespace lw {

// ---- 目录 ----
constexpr const char* kAssetDataDir = "data";              // 只读资产目录
constexpr const char* kMapDataDir = "data/maps";           // 原生 .landmap 地图目录
constexpr const char* kScenarioDataDir = "data/scenarios"; // 初始局势目录
constexpr const char* kLevelDataDir = "data/levels";       // 关卡目录
constexpr const char* kUserDataDir = "userdata";           // 运行期产物根目录
constexpr const char* kGeneratedMapDir = "userdata/maps";  // 随机地图生成物
constexpr const char* kScreenshotDir = "userdata/screenshots";  // 截图

// ---- 默认文件路径（散落各处的字面量收敛到此，避免改一处漏一处）----
// A 是 data/ 下可编辑主配置；B 是 data/default/ 下的只读备用配置——**仓库不保留**，
// 由 tools/package_release.ps1 在发布打包时从 A 生成到发行包；开发时缺 B 即用代码内置默认值。
inline const std::string kDefaultConfigPath = "data/config.jsonc";
inline const std::string kDefaultEditorMapPath = "data/maps/edited.landmap";
inline const std::string kFallbackConfigPath = "data/default/config.jsonc";
inline const std::string kConfigDefaultDir = "data/default";
inline const std::string kConfigSchemaDir = "data/schema";
// Config 长段（由 Config::loadFromFile 按核心配置所在目录加载）。
// 2026-09 起 units/factions/techs 三个"记录表"分片采用 CSV+JSONC 混合：
//   units.csv / factions.csv / techs.csv 保存必填单值列，同名 .jsonc 是稀疏覆盖层；
//   两者必须同目录成对出现（A=data/ 与 B=data/default/ 各一份）。
// 2026-10 起统一文本表 texts.csv/texts.jsonc 走同一侧车机制（texts.jsonc 仅作存在标记，
// 文案全部在 texts.csv）。
inline const std::string kRenderConfigPath = "data/render.jsonc";
inline const std::string kTechConfigPath = "data/techs.jsonc";
inline const std::string kFactionsConfigPath = "data/factions.jsonc";
inline const std::string kUnitsConfigPath = "data/units.jsonc";
// 建筑贴图目录（建筑系统规格 §7：每类型一张 <type>.png + invalid.png；正式贴图替换同名文件即可）。
inline const std::string kBuildingAssetDir = "data/building";
// 方向箭头贴图（尖端朝屏幕上方）：城市产兵方向箭头与建筑方向箭头共用同一张（规格 §7 的"复用口径"）。
inline const std::string kArrowAssetPath = "data/arrow2.png";
// 全部密铺城市等级/形状表（2026-08-26 起外置；P1.2 含 square/hex/tri；tools/gen_city_shapes_json.py 生成）。
inline const std::string kCityShapesPath = "data/city_shapes.jsonc";
// 城市贴图预计算缩放/竖直平移表（2026-08-26 自 config.jsonc render.city 外置；由
// tools/city_icon_fit_tool + tools/apply_city_icon_fit_scales.py 生成）。
inline const std::string kCityIconFitsPath = "data/city_icon_fits.jsonc";
inline const std::string kDefaultOptionsPath = "userdata/options.json";
inline const std::string kDefaultCampaignProgressPath = "userdata/campaign.json";

// 确保目录存在（按 '/' 或 '\\' 逐级创建；已存在视为成功）。失败返回 false。
bool ensureDirExists(const std::string& path);

// 确保 userdata/ 三个子目录存在（应用启动时调用一次；失败仅记日志，不阻断）。
bool ensureUserDataDirs();

// 枚举目录下指定扩展名的普通文件，返回 "目录/文件名"，按路径升序。
// 扩展名含点（".landmap"、".jsonc"）。目录不存在或无匹配时返回空数组。
std::vector<std::string> enumerateFiles(const std::string& directory,
                                        const std::string& extension);

}  // namespace lw
