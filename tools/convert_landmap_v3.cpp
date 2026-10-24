// convert_landmap_v3.cpp — 一次性迁移工具：旧 .landmap（v1/v2，含 C 城市地形码）
// → v3（S/L/M/W + cities + cityMarks）。旧格式读取只存在于本工具，不进游戏加载路径。
// 用法：convert_landmap_v3 <in.landmap> <out.landmap> [config.jsonc]
#include <algorithm>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/Config.h"
#include "core/Paths.h"
#include "core/Random.h"
#include "world/Map.h"
#include "world/MapDefinition.h"

namespace {

using Json = nlohmann::json;

int baseCountFor(lw::TilingType tiling, int cols, int rows) {
    return std::max(1, lw::TilingGeom{tiling, cols, rows}.baseCount());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "usage: convert_landmap_v3 <in.landmap> <out.landmap> [config.jsonc]\n";
        return 1;
    }
    std::ifstream ifs(argv[1]);
    if (!ifs.is_open()) {
        std::cerr << "cannot open '" << argv[1] << "'\n";
        return 1;
    }
    std::ostringstream text;
    text << ifs.rdbuf();
    Json root;
    try {
        root = Json::parse(text.str());
    } catch (const std::exception& e) {
        std::cerr << "parse failed: " << e.what() << "\n";
        return 1;
    }
    const int version = root.value("version", 0);
    if (version != 1 && version != 2) {
        std::cerr << "only v1/v2 inputs are converted (got " << version << ")\n";
        return 1;
    }
    lw::MapDefinition out;
    out.tiling = lw::tilingFromName(root.at("tiling").get<std::string>());
    const int fileCols = root.at("cols").get<int>();
    const std::vector<std::string> rows = root.at("terrain").get<std::vector<std::string>>();
    const int rowWidth = rows.empty() ? 0 : static_cast<int>(rows.front().size());
    const int currentBase = baseCountFor(out.tiling, fileCols, 1);
    // 旧文件可能用"每周期块 B_old 格 + 用户长宽"编码：行宽 = canonical cols × B_old。
    const int oldBase = (fileCols > 0 && rowWidth % fileCols == 0) ? rowWidth / fileCols : currentBase;
    out.cols = currentBase > 0 ? rowWidth / currentBase : fileCols;
    out.rows = static_cast<int>(rows.size());
    if (out.cols <= 0 || out.rows <= 0 || currentBase <= 0) {
        std::cerr << "invalid legacy dimensions\n";
        return 1;
    }
    const std::size_t expected =
        static_cast<std::size_t>(out.cols) * static_cast<std::size_t>(out.rows) * currentBase;
    // 旧格下标 → 新格下标。多数密铺 B_old == B_new，恒等；tri 的旧文件是 B_old=2，
    // 当前是 B=4（两个旧块拼成一个新周期块），且旧 base0=倒三角、base1=正三角（与当前相反）。
    const auto remapIndex = [&](int oldIndex) -> int {
        if (oldBase == currentBase) return oldIndex;
        if (out.tiling == lw::TilingType::Tri && oldBase == 2 && currentBase == 4) {
            const int row = oldIndex / rowWidth;
            const int rem = oldIndex % rowWidth;
            const int oldCol = rem / oldBase;
            const int oldB = rem % oldBase;
            const int newCol = oldCol / 2;
            const int newB = (oldCol % 2) * 2 + (1 - oldB);
            return row * rowWidth + newCol * currentBase + newB;
        }
        std::cerr << "unsupported legacy base layout (B_old=" << oldBase
                  << ", B_new=" << currentBase << ")\n";
        return -1;
    };
    std::vector<int> oldToNew(static_cast<std::size_t>(rowWidth) * out.rows, -1);
    for (int oldIndex = 0; oldIndex < static_cast<int>(oldToNew.size()); ++oldIndex) {
        oldToNew[static_cast<std::size_t>(oldIndex)] = remapIndex(oldIndex);
        if (oldToNew[static_cast<std::size_t>(oldIndex)] < 0) return 1;
    }
    out.terrain.assign(expected, lw::MapTerrain::Sea);
    for (int oldIndex = 0; oldIndex < static_cast<int>(oldToNew.size()); ++oldIndex) {
        const int rem = oldIndex % rowWidth;
        const int oldCol = rem / oldBase;
        const int oldB = rem % oldBase;
        const char code = rows[static_cast<std::size_t>(oldIndex / rowWidth)]
                              .at(static_cast<std::size_t>(oldCol * oldBase + oldB));
        lw::MapTerrain terrain = lw::MapTerrain::Sea;
        switch (code) {
            case 'S': terrain = lw::MapTerrain::Sea; break;
            case 'L': terrain = lw::MapTerrain::Land; break;
            case 'M': terrain = lw::MapTerrain::Mountain; break;
            case 'C': terrain = lw::MapTerrain::Land; break;
            case 'W': terrain = lw::MapTerrain::Swamp; break;
            default:
                std::cerr << "unknown terrain code '" << code << "'\n";
                return 1;
        }
        out.terrain[static_cast<std::size_t>(oldToNew[static_cast<std::size_t>(oldIndex)])] =
            terrain;
    }
    // 用真实城市形状表尝试逐个放置旧城市记录：当前几何不接受的（覆盖海/重叠/形状越界）
    // 直接丢弃并回报数量；这比写出一张永远读不开的图更可靠。旧 variant 顺序可能与当前
    // 数据不同，addCity(nullptr) 选第一个能放下的变体。
    lw::Config cfg = argc > 3 ? lw::Config::loadFromFile(argv[3])
                              : lw::Config::loadFromFile("data/config.jsonc");
    lw::Map map;
    map.configureCanonical(out.tiling, out.cols, out.rows);
    map.setCityConfig(cfg.city);
    for (int idx = 0; idx < map.cellCount(); ++idx)
        map.atIndex(idx).terrain = out.terrain[static_cast<std::size_t>(idx)];
    int dropped = 0;
    for (const auto& c : root.at("cities")) {
        const double level = c.at("level").get<double>();
        const int index = remapIndex(c.at("baseIndex").get<int>());
        if (index < 0 || !map.canPlaceCity(level, index)) {
            ++dropped;
            continue;
        }
        map.addCity(level, index, nullptr);
    }
    out.cities.clear();
    out.cities.reserve(map.cityCount());
    for (const lw::City& city : map.cities())
        out.cities.push_back({city.level, city.baseIndex, city.shapeVariant});
    if (root.contains("rivers")) {
        for (const auto& r : root.at("rivers"))
            out.rivers.push_back({r.at(0).get<int>(), r.at(1).get<int>()});
    }
    std::set<int> covered;
    for (const lw::City& city : map.cities()) {
        for (const int index : map.cityCells(city))
            if (index >= 0) covered.insert(index);
    }
    // 旧 v1/v2 的 C 既可能是已解析城市，也可能是编辑器未解析标记；只有后者写入 cityMarks。
    for (int oldIndex = 0; oldIndex < static_cast<int>(oldToNew.size()); ++oldIndex) {
        const int rem = oldIndex % rowWidth;
        const int oldCol = rem / oldBase;
        const int oldB = rem % oldBase;
        const char code = rows[static_cast<std::size_t>(oldIndex / rowWidth)]
                              .at(static_cast<std::size_t>(oldCol * oldBase + oldB));
        const int newIndex = oldToNew[static_cast<std::size_t>(oldIndex)];
        if (code == 'C' && covered.find(newIndex) == covered.end())
            out.cityMarks.push_back(newIndex);
    }
    std::sort(out.cityMarks.begin(), out.cityMarks.end());
    out.cityMarks.erase(std::unique(out.cityMarks.begin(), out.cityMarks.end()),
                        out.cityMarks.end());
    if (dropped > 0) std::cerr << "dropped " << dropped << " legacy city record(s)\n";
    std::string error;
    if (!out.saveToFile(argv[2], &error)) {
        std::cerr << "save failed: " << error << "\n";
        return 1;
    }
    std::cout << argv[1] << " -> " << argv[2] << " (cities " << out.cities.size()
              << ", marks " << out.cityMarks.size() << ")\n";
    return 0;
}
