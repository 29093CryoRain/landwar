// Options.h — 菜单选项（开发计划 P1，思路 1）。
// 纯逻辑、可序列化：本局已选势力/产兵 AI 选择、地图选择、边界贯通开关（P10 预留）。
// 开始游戏时保存到 userdata/options.json（2026-08 工程改进：运行期产物入 userdata/），
// 启动读取作为初始化选项（确定性键含 options，见计划 §0）。
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/GameDefs.h"
#include "core/Paths.h"

namespace lw {

// 单个面板的布局（开发计划 P3 面板系统）：唯一 id + 可见性 + 位置/大小。
// 可移动面板随 options.json 持久化，重启读回（主面板固定，不入持久化）。
struct PanelLayout {
    std::string id;
    bool visible = false;
    float x = 0, y = 0, w = 0, h = 0;
};

// 单个势力的出场配置。默认列表顺序为 2..9，显式 JSON 仍可使用任意合法势力 ID。
struct FactionSlot {
    int factionId = 0;        // 势力定义库中的稳定 ID
    bool enabled = true;      // 旧 options.json 兼容字段；新菜单只保存已选条目
    int aiId = 0;             // 产兵 AI id：0=默认 AI（公平调度堆）；1=玩家（最多一个）
};

// 地图选择。
struct MapSelection {
    enum class Kind { File, Random };  // Random = P6 随机图
    Kind kind = Kind::Random;
    std::string file;  // Kind::File: native editor map path
    std::uint32_t randomSeed = 0;       // 地图随机种子（P6，独立于主种子）：驱动随机图生成 +
                                         // random map seed; menu-editable
    // Kind::Random：随机图参数（P6，MapGenerator）。
    int width = 105;                    // 随机图长（默认与基线一致）
    int height = 95;                    // 随机图宽
    double seaRatio = 0.40;             // 海占比目标（0 = 全陆地）
    double mountainDensity = 0.08;      // 内陆山占比目标
    double cityDensity = 0.02;          // 城占比目标（占陆地格）
    // 河密度（河流系统 §9.1/§14 决策 D2，菜单默认值 0.02）：
    // **河流尝试数 = round(此值 × 陆地格数)**（占陆地格，与城密度同语义）；
    // 显式 0 = 无河（无河回归路径）。MapGenParams 成员默认仍为 0.0（"不显式给值 = 无河"）。
    double riverDensity = 0.005;
    // 沼泽密度（地形系统 §5.2/§6）：全部陆地中的目标格比例，[0,1]；山格跳过，0 = 关闭。
    //（校准前的首选值；实验校准后再定发布默认）。
    double swampDensity = 0.08;
     bool forceCoast = false;            // 强制边缘为海：真实界外点邻接格必为海，并向内平滑削减海拔
    std::string tiling = "square";      // random map tiling
};

struct Options {
    // 本局已选势力，顺序即主菜单显示顺序；未选势力不进入此列表。
    std::vector<FactionSlot> factions;

    // 联盟（等价关系）：每个元素 = 一个联盟的成员势力 id 列表（列表下标即 allianceId）。
    // 同一联盟内的势力互为盟友；未列入任何联盟的势力与所有人敌对。空组允许（菜单未填完）。
    std::vector<std::vector<int>> alliances;

    Options();
    MapSelection map;
    std::vector<PanelLayout> panels;  // 面板布局（P3；可移动面板 id/可见性/位置/大小）

    // 校验：最多一个势力 aiId=1（玩家操控）。返回 false 时 *err 写原因。
    bool validate(std::string* err = nullptr) const;

    // loadFromFile 负责把无 optionsVersion 的旧 userdata 从 1..8 一次性迁移到 2..9，
    // 移除无法与新 9 区分的旧 9，并保留 10+。
    // loadFromJson 保持通用解析语义；toJson/loadFromJson 键严格对称（供单测往返）。
    static Options loadFromJson(const std::string& jsonText);
    static Options loadFromFile(const std::string& path);
    std::string toJson() const;
    void saveToFile(const std::string& path) const;
};

}  // namespace lw
