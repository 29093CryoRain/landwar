// 沼泽实验：调用生产生成器，对比沼泽/山地边邻连通块的格数与实际面积。
// swamp_calibration [--all-tilings] [--seeds N] [--seed-start N] [--size N]
//   [--density D] [--sea S] [--k K] [--patch-scale S] [--environment-weight W]
//   [--matrix] [--metadata PATH] [--export-dir DIR]
// --matrix 按种子轮换尺寸/海/河/强制海岸的分层组合；默认山密度与沼密度相同。
#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include "core/Config.h"
#include "core/Paths.h"
#include "world/MapGenerator.h"
#include "world/tiling/Tiling.h"

namespace {

struct ShapeStats {
    int cells = 0, clusters = 0;
    double isolated = 0.0, smallShare = 0.0, largestShare = 0.0;
    double typicalCells = 0.0, typicalArea = 0.0;
};

// 随机落在该地形上的一个格/面积点，所在连通块大小的加权中位数。
double weightedMedian(std::vector<double> sizes) {
    std::sort(sizes.begin(), sizes.end());
    double total = 0.0, cumulative = 0.0;
    for (double size : sizes) total += size;
    for (double size : sizes) {
        cumulative += size;
        if (cumulative >= total * 0.5) return size;
    }
    return 0.0;
}

ShapeStats shapeStats(const lw::MapDefinition& map, const lw::TilingGeom& geom,
                      lw::MapTerrain terrain) {
    ShapeStats result;
    std::vector<char> seen(map.terrain.size(), 0);
    std::vector<int> stack;
    std::vector<double> sizes, areas;
    int isolated = 0, small = 0, largest = 0;
    for (int start = 0; start < geom.cellCount(); ++start) {
        if (map.terrain[static_cast<std::size_t>(start)] != terrain
            || seen[static_cast<std::size_t>(start)]) continue;
        int cells = 0;
        double area = 0.0;
        stack = {start};
        seen[static_cast<std::size_t>(start)] = 1;
        while (!stack.empty()) {
            const int current = stack.back();
            stack.pop_back();
            ++cells;
            area += geom.cellArea(current);
            for (int k = 0; k < geom.neighborCount(current); ++k) {
                const int nb = geom.neighbor(current, k);
                if (nb < 0 || seen[static_cast<std::size_t>(nb)]
                    || map.terrain[static_cast<std::size_t>(nb)] != terrain) continue;
                seen[static_cast<std::size_t>(nb)] = 1;
                stack.push_back(nb);
            }
        }
        ++result.clusters;
        result.cells += cells;
        isolated += cells == 1 ? 1 : 0;
        small += cells <= 3 ? cells : 0;
        largest = std::max(largest, cells);
        sizes.push_back(cells);
        areas.push_back(area);
    }
    if (result.cells > 0) {
        result.isolated = static_cast<double>(isolated) / result.cells;
        result.smallShare = static_cast<double>(small) / result.cells;
        result.largestShare = static_cast<double>(largest) / result.cells;
    }
    result.typicalCells = weightedMedian(sizes);
    result.typicalArea = weightedMedian(areas);
    return result;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        spdlog::set_default_logger(spdlog::stderr_color_mt("swamp_calibration"));
        int seeds = 2, seedStart = 0, size = 96;
        bool allTilings = false, matrix = false;
        double k = -1.0, patchScale = -1.0, environmentWeight = -1.0;
        double densityOverride = -1.0, seaOverride = -1.0, mountainOverride = -1.0;
        std::string metadata, exportDir;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--all-tilings") allTilings = true;
            else if (arg == "--matrix") matrix = true;
            else {
                if (i + 1 >= argc) throw std::runtime_error("missing value for " + arg);
                const std::string value = argv[++i];
                if (arg == "--seeds") seeds = std::stoi(value);
                else if (arg == "--seed-start") seedStart = std::stoi(value);
                else if (arg == "--size") size = std::stoi(value);
                else if (arg == "--k") k = std::stod(value);
                else if (arg == "--patch-scale") patchScale = std::stod(value);
                else if (arg == "--environment-weight") environmentWeight = std::stod(value);
                else if (arg == "--density") densityOverride = std::stod(value);
                else if (arg == "--sea") seaOverride = std::stod(value);
                else if (arg == "--mountain-density") mountainOverride = std::stod(value);
                else if (arg == "--metadata") metadata = value;
                else if (arg == "--export-dir") exportDir = value;
                else throw std::runtime_error("unknown argument " + arg);
            }
        }
        if (seeds < 1 || seedStart < 0 || size < 32 || size > 200)
            throw std::runtime_error("seeds/seed-start/size out of range");
        lw::Config cfg = lw::Config::loadFromFile(lw::kDefaultConfigPath);
        if (k >= 0.0) cfg.map.swampGen.densityScale = k;
        if (patchScale >= 0.0) cfg.map.swampGen.patchScale = patchScale;
        if (environmentWeight >= 0.0) cfg.map.swampGen.environmentWeight = environmentWeight;
        std::string error;
        if (!cfg.validate(&error)) throw std::runtime_error(error);
        if (!metadata.empty()) {
            std::ofstream out(metadata);
            out << cfg.toJson();
            if (!out) throw std::runtime_error("cannot write metadata " + metadata);
        }
        if (!exportDir.empty() && !lw::ensureDirExists(exportDir))
            throw std::runtime_error("cannot create " + exportDir);
        std::vector<lw::TilingType> tilings;
        if (allTilings) {
            for (int i = 0; i < lw::kTilingTypeCount; ++i)
                tilings.push_back(static_cast<lw::TilingType>(i));
        } else tilings = {lw::TilingType::Square, lw::TilingType::Hex, lw::TilingType::Tri};
        const std::vector<double> densities = densityOverride >= 0.0
            ? std::vector<double>{densityOverride} : std::vector<double>{0.01, 0.03, 0.08, 0.15, 0.30};
        std::cout << "version,tiling,seed,width,height,cols,rows,sea_ratio,river_density,force_coast,"
                     "density,mountain_density,K,patch_scale,environment_weight,land,mountain,swamp,"
                     "swamp_per_mountain,isolated,small_share,clusters,largest_share,typical_cells,"
                     "typical_area,mountain_isolated,mountain_clusters,mountain_typical_cells,"
                     "mountain_typical_area,patch_area_ratio\n";
        for (const auto tiling : tilings) {
            for (int seed = seedStart; seed < seedStart + seeds; ++seed) {
                for (const double density : densities) {
                    const int scenario = matrix ? seed % 4 : -1;
                    const int width = scenario == 0 ? 32 : scenario == 1 ? 105
                                    : scenario == 2 ? 200 : scenario == 3 ? 160 : size;
                    const int height = scenario == 1 ? 95 : scenario == 3 ? 48 : width;
                    const double sea = seaOverride >= 0.0 ? seaOverride
                                     : matrix ? (seed % 3 == 0 ? 0.0 : seed % 3 == 1 ? 0.4 : 0.8) : 0.4;
                    const double river = scenario == 0 || scenario == 3 ? 0.0
                                       : scenario == 2 ? 0.02 : 0.005;
                    const bool coast = scenario == 2 || scenario == 3;
                    const double mountainDensity = mountainOverride >= 0.0 ? mountainOverride : density;
                    lw::MapGenParams params{width, height, sea, mountainDensity, 0.02, river,
                        density, coast, tiling, cfg.map.forceCoastRangeMultiplier,
                        cfg.map.forceCoastStrengthMultiplier};
                    lw::MapDefinition map;
                    if (!lw::MapGenerator::generate(static_cast<std::uint32_t>(seed), params,
                                                   map, cfg.city, cfg.river.gen, cfg.map))
                        throw std::runtime_error("generation failed");
                    const lw::TilingGeom geom{tiling, map.cols, map.rows};
                    const auto swamp = shapeStats(map, geom, lw::MapTerrain::Swamp);
                    const auto mountain = shapeStats(map, geom, lw::MapTerrain::Mountain);
                    const int land = geom.cellCount() - static_cast<int>(std::count(
                        map.terrain.begin(), map.terrain.end(), lw::MapTerrain::Sea));
                    std::cout << "wetland-field-v1," << lw::tilingName(tiling) << ',' << seed << ','
                        << width << ',' << height << ',' << map.cols << ',' << map.rows << ','
                        << sea << ',' << river << ',' << coast << ',' << density << ','
                        << mountainDensity << ',' << cfg.map.swampGen.densityScale << ','
                        << cfg.map.swampGen.patchScale << ',' << cfg.map.swampGen.environmentWeight
                        << ',' << land << ',' << mountain.cells << ',' << swamp.cells << ',';
                    if (mountain.cells > 0) std::cout << static_cast<double>(swamp.cells) / mountain.cells;
                    std::cout << ',' << swamp.isolated << ',' << swamp.smallShare << ','
                        << swamp.clusters << ',' << swamp.largestShare << ',' << swamp.typicalCells
                        << ',' << swamp.typicalArea << ',' << mountain.isolated << ','
                        << mountain.clusters << ',' << mountain.typicalCells << ',' << mountain.typicalArea << ',';
                    if (mountain.typicalArea > 0.0) std::cout << swamp.typicalArea / mountain.typicalArea;
                    std::cout << '\n';
                    if (!exportDir.empty()) {
                        const std::string path = exportDir + '/' + lw::tilingName(tiling) + '_'
                            + std::to_string(seed) + '_' + std::to_string(width) + 'x'
                            + std::to_string(height) + "_d" + std::to_string(density) + ".landmap";
                        if (!map.saveToFile(path, &error)) throw std::runtime_error(path + ": " + error);
                    }
                }
            }
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "swamp_calibration: " << error.what() << '\n';
        return 1;
    }
}
