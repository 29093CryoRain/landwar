// Statistics.h — 统计系统（开发计划 P11，思路 8）。
// 按 (势力, 兵种) 记录击杀/占领/产兵，并提供势力/兵种维度汇总；截止到统一
// （cutoffTick>0 后 record* 全部忽略，冻结统计）。
// record* 为**纯计数**（无 RNG、不读 sim 状态）→ 启用统计不影响模拟确定性（验收要求）。
// 汇总（factionKills/…、unitKills/…）为派生数据：record* 期间增量维护，快照读档后
// 用 recompute() 从 perFactionUnit 重建（幂等）。人均（kills/produced、lands/produced）
// 由展示层派生（0 除保护在 UI）。
#pragma once

#include <array>
#include <cstdint>

#include "core/GameDefs.h"

namespace lw {

// 单 (势力, 来源) 统计（击杀/占领/产兵）。来源 = 兵种或建筑类型（见 credit 两段式）。
struct FactionUnitStat {
    int kills = 0;
    int lands = 0;
    int produced = 0;
};

// credit 来源（建筑系统 §9）：击杀/占领要能区分"兵做的"与"建筑做的"。
// sourceIndex 按 category 解释：kCreditFromUnit → ArmyType 值；kCreditFromBuilding → BuildingType 值。
struct Credit {
    int factionId = -1;
    int category = kCreditFromUnit;
    int sourceIndex = -1;
};

// 全量统计（Simulation 持有，系统经 sim.stats() 访问）。
// 建筑维度（建筑系统 §9）：perFactionBuilding + buildingKills / buildingLands；
// **不统计**摧毁建筑数（规格 §1 已定）。
struct Statistics {
    std::array<std::array<FactionUnitStat, kArmyTypeCount>, kMaxFactionCount> perFactionUnit{};
    std::array<std::array<FactionUnitStat, kBuildingTypeCount>, kMaxFactionCount> perFactionBuilding{};
    std::array<int, kMaxFactionCount> factionKills{};
    std::array<int, kMaxFactionCount> factionLands{};
    std::array<int, kMaxFactionCount> factionProduced{};
    std::array<int, kArmyTypeCount> unitKills{};
    std::array<int, kArmyTypeCount> unitLands{};
    std::array<int, kArmyTypeCount> unitProduced{};
    std::array<int, kBuildingTypeCount> buildingKills{};
    std::array<int, kBuildingTypeCount> buildingLands{};
    std::uint64_t cutoffTick = 0;  // 统一发生 tick；>0 后 record* 全部忽略（冻结统计）

    // 记录击杀（credit = 击杀者 (faction, 来源)）。中立(0)/越界索引忽略；截止后忽略。
    void recordKill(const Credit& credit) {
        if (!valid(credit)) return;
        if (credit.category == kCreditFromBuilding) {
            ++perFactionBuilding[static_cast<size_t>(credit.factionId)]
                                 [static_cast<size_t>(credit.sourceIndex)].kills;
            ++buildingKills[static_cast<size_t>(credit.sourceIndex)];
        } else {
            ++perFactionUnit[static_cast<size_t>(credit.factionId)]
                            [static_cast<size_t>(credit.sourceIndex)].kills;
            ++unitKills[static_cast<size_t>(credit.sourceIndex)];
        }
        ++factionKills[static_cast<size_t>(credit.factionId)];
    }
    // 兼容重载：兵种来源（既有调用点）。
    void recordKill(int factionId, int unitType) {
        recordKill(Credit{factionId, kCreditFromUnit, unitType});
    }
    void recordLand(const Credit& credit) {
        if (!valid(credit)) return;
        if (credit.category == kCreditFromBuilding) {
            ++perFactionBuilding[static_cast<size_t>(credit.factionId)]
                                 [static_cast<size_t>(credit.sourceIndex)].lands;
            ++buildingLands[static_cast<size_t>(credit.sourceIndex)];
        } else {
            ++perFactionUnit[static_cast<size_t>(credit.factionId)]
                            [static_cast<size_t>(credit.sourceIndex)].lands;
            ++unitLands[static_cast<size_t>(credit.sourceIndex)];
        }
        ++factionLands[static_cast<size_t>(credit.factionId)];
    }
    void recordLand(int factionId, int unitType) {
        recordLand(Credit{factionId, kCreditFromUnit, unitType});
    }
    void recordProduced(int factionId, int unitType) {
        if (!valid(Credit{factionId, kCreditFromUnit, unitType})) return;
        ++perFactionUnit[static_cast<size_t>(factionId)][static_cast<size_t>(unitType)].produced;
        ++factionProduced[static_cast<size_t>(factionId)];
        ++unitProduced[static_cast<size_t>(unitType)];
    }

    // 从 perFactionUnit 重建汇总（快照读档后调用；幂等）。记录期间由 record* 增量维护。
    void recompute() {
        factionKills.fill(0);
        factionLands.fill(0);
        factionProduced.fill(0);
        unitKills.fill(0);
        unitLands.fill(0);
        unitProduced.fill(0);
        buildingKills.fill(0);
        buildingLands.fill(0);
        for (int fid = 1; fid < kMaxFactionCount; ++fid) {
            for (int ut = 0; ut < kArmyTypeCount; ++ut) {
                const auto& s = perFactionUnit[static_cast<size_t>(fid)][static_cast<size_t>(ut)];
                factionKills[static_cast<size_t>(fid)] += s.kills;
                factionLands[static_cast<size_t>(fid)] += s.lands;
                factionProduced[static_cast<size_t>(fid)] += s.produced;
                unitKills[static_cast<size_t>(ut)] += s.kills;
                unitLands[static_cast<size_t>(ut)] += s.lands;
                unitProduced[static_cast<size_t>(ut)] += s.produced;
            }
            for (int bt = 0; bt < kBuildingTypeCount; ++bt) {
                const auto& s =
                    perFactionBuilding[static_cast<size_t>(fid)][static_cast<size_t>(bt)];
                factionKills[static_cast<size_t>(fid)] += s.kills;
                factionLands[static_cast<size_t>(fid)] += s.lands;
                buildingKills[static_cast<size_t>(bt)] += s.kills;
                buildingLands[static_cast<size_t>(bt)] += s.lands;
            }
        }
    }

private:
    bool valid(const Credit& credit) const {
        if (cutoffTick > 0) return false;          // 截止后冻结
        if (credit.factionId <= 0 || credit.factionId >= kMaxFactionCount) return false;  // 不含中立 0
        if (credit.category == kCreditFromBuilding)
            return credit.sourceIndex >= 0 && credit.sourceIndex < kBuildingTypeCount;
        if (credit.category != kCreditFromUnit) return false;
        return credit.sourceIndex >= 0 && credit.sourceIndex < kArmyTypeCount;
    }
};

}  // namespace lw
