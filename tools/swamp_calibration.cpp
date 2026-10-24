// swamp_calibration.cpp — 沼泽生成参数实验入口（地形系统开发规格 §6）。
// 复用生产 MapGenerator（真实噪声/海岸/河流/城市/沼泽评分），输出机器可读 CSV。
// 用法：swamp_calibration [--seeds N] [--size N] [--all-tilings]
//                       [--q Q] [--k K] [--density D] [--sea S]
// 输出额外包含连通块指标：isolated（孤立沼泽占比）、clusters（块数）、largest_share。
// 默认只跑 square/hex/tri（快速检查）；--all-tilings 跑全部 17 种。
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "core/Config.h"
#include "core/Paths.h"
#include "world/MapDefinition.h"
#include "world/MapGenerator.h"
#include "world/tiling/Tiling.h"

namespace {

int countTerrain(const lw::MapDefinition& definition, lw::MapTerrain terrain) {
    return static_cast<int>(std::count(definition.terrain.begin(), definition.terrain.end(),
                                       terrain));
}

}  // namespace

int main(int argc, char** argv) {
    int seeds = 2;
    int size = 48;
    bool allTilings = false;
    double qOverride = -1.0;
    double densityOverride = -1.0;
    double seaOverride = -1.0;
    double kOverride = -1.0;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--seeds" && i + 1 < argc) {
            seeds = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--size" && i + 1 < argc) {
            size = std::clamp(std::atoi(argv[++i]), 32, 200);
        } else if (arg == "--all-tilings") {
            allTilings = true;
        } else if (arg == "--q" && i + 1 < argc) {
            qOverride = std::atof(argv[++i]);
        } else if (arg == "--density" && i + 1 < argc) {
            densityOverride = std::atof(argv[++i]);
        } else if (arg == "--sea" && i + 1 < argc) {
            seaOverride = std::atof(argv[++i]);
        } else if (arg == "--k" && i + 1 < argc) {
            kOverride = std::atof(argv[++i]);
        } else {
            std::cerr << "unknown argument '" << arg << "'\n";
            return 1;
        }
    }
    const lw::Config cfg = lw::Config::loadFromFile(lw::kDefaultConfigPath);
    std::vector<lw::TilingType> tilings;
    if (allTilings) {
        for (int i = 0; i < lw::kTilingTypeCount; ++i)
            tilings.push_back(static_cast<lw::TilingType>(i));
    } else {
        tilings = {lw::TilingType::Square, lw::TilingType::Hex, lw::TilingType::Tri};
    }
    std::vector<double> densities = {0.01, 0.03, 0.08, 0.15, 0.30};
    if (densityOverride >= 0.0) densities = {densityOverride};
    std::vector<double> seaRatios = {0.0, 0.4, 0.8};
    if (seaOverride >= 0.0) seaRatios = {seaOverride};
    lw::Config::Map mapConfig = cfg.map;
    if (qOverride >= 0.0) mapConfig.swampGen.neighborBonus = qOverride;
    if (kOverride >= 0.0) mapConfig.swampGen.densityScale = kOverride;
    std::cout << "tiling,seed,cols,rows,sea_ratio,density,swamp_K,q,land,mountain,swamp,"
                 "swamp_per_mountain,isolated,clusters,largest_share\n";
    for (const lw::TilingType tiling : tilings) {
        for (int seed = 0; seed < seeds; ++seed) {
            for (const double sea : seaRatios) {
                for (const double density : densities) {
                    lw::MapGenParams params{size, size, sea, 0.08, 0.02, 0.005, density,
                                            false, tiling,
                                            cfg.map.forceCoastRangeMultiplier,
                                            cfg.map.forceCoastStrengthMultiplier};
                    lw::MapDefinition definition;
                    if (!lw::MapGenerator::generate(static_cast<std::uint32_t>(seed), params,
                                                    definition, cfg.city, cfg.river.gen,
                                                    mapConfig)) {
                        std::cerr << "generation failed\n";
                        return 1;
                    }
                    const int land = static_cast<int>(definition.terrain.size())
                                     - countTerrain(definition, lw::MapTerrain::Sea);
                    const int mountain = countTerrain(definition, lw::MapTerrain::Mountain);
                    const int swamp = countTerrain(definition, lw::MapTerrain::Swamp);
                    const double ratio =
                        mountain > 0 ? static_cast<double>(swamp) / mountain : 0.0;
                    // 连通块（边邻）：孤立比例 / 块数 / 最大块占沼泽比例。
                    const lw::TilingGeom geom{tiling, definition.cols, definition.rows};
                    std::vector<char> isSwamp(definition.terrain.size(), 0);
                    for (std::size_t i = 0; i < definition.terrain.size(); ++i)
                        isSwamp[i] = definition.terrain[i] == lw::MapTerrain::Swamp ? 1 : 0;
                    std::vector<char> seen(definition.terrain.size(), 0);
                    std::vector<int> stack;
                    int isolated = 0;
                    int clusters = 0;
                    int largest = 0;
                    for (int start = 0; start < static_cast<int>(isSwamp.size()); ++start) {
                        if (!isSwamp[static_cast<std::size_t>(start)]
                            || seen[static_cast<std::size_t>(start)])
                            continue;
                        ++clusters;
                        int size = 0;
                        stack.clear();
                        stack.push_back(start);
                        seen[static_cast<std::size_t>(start)] = 1;
                        while (!stack.empty()) {
                            const int current = stack.back();
                            stack.pop_back();
                            ++size;
                            for (int k = 0; k < geom.neighborCount(current); ++k) {
                                const int nb = geom.neighbor(current, k);
                                if (nb < 0) continue;
                                if (!isSwamp[static_cast<std::size_t>(nb)]
                                    || seen[static_cast<std::size_t>(nb)])
                                    continue;
                                seen[static_cast<std::size_t>(nb)] = 1;
                                stack.push_back(nb);
                            }
                        }
                        if (size == 1) ++isolated;
                        largest = std::max(largest, size);
                    }
                    const double isolatedShare =
                        swamp > 0 ? static_cast<double>(isolated) / swamp : 0.0;
                    const double largestShare =
                        swamp > 0 ? static_cast<double>(largest) / swamp : 0.0;
                    std::cout << lw::tilingName(tiling) << ',' << seed << ',' << definition.cols
                              << ',' << definition.rows << ',' << sea << ',' << density << ','
                              << mapConfig.swampGen.densityScale << ','
                              << mapConfig.swampGen.neighborBonus << ',' << land << ','
                              << mountain << ',' << swamp << ',' << ratio << ','
                              << isolatedShare << ',' << clusters << ',' << largestShare
                              << '\n';
                }
            }
        }
    }
    return 0;
}
