// test_baseline_report.cpp — 固定场景的地图/模拟摘要取数入口。
// 运行：landwar_tests --gtest_filter='BaselineReport.*'
// 与断言测试共用 BaselineUtil.h，不校验旧 hash；生成/初始化失败或无沼泽/河流会报错。
#include <gtest/gtest.h>

#include <cstdio>

#include "BaselineUtil.h"

TEST(BaselineReport, PrintSemanticHashes) {
    const lw::TilingType tilings[] = {lw::TilingType::Square, lw::TilingType::Hex,
                                    lw::TilingType::Tri};
    for (const auto tiling : tilings) {
        const auto result = lwtest::runRandomBaseline(tiling);
        std::printf("baseline %-6s map=0x%016llx semantic=0x%016llx swamp=%zu river=%zu\n",
                    lw::tilingName(tiling), static_cast<unsigned long long>(result.mapHash),
                    static_cast<unsigned long long>(result.stateHash),
                    result.swampCells, result.riverEdges);
    }
}
