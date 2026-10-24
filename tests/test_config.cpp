// test_config.cpp — Config 加载单测（翻新计划 §3.5）。验证默认值、JSONC 覆盖与 data/config.jsonc。
#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <limits>

#include "core/Config.h"
#include "TestUtil.h"

namespace {

// 测试在系统临时目录搭一份最小配置：core config.jsonc 用 "{}"，只覆盖被测分片，避免依赖
// data/ 下随时会调值的具体数值（缺失的分片/段按内置默认值；开发树不保留 data/default/）。
bool writeTextFile(const std::filesystem::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) return false;
    out << text;
    return out.good();
}

std::filesystem::path makeTempConfigDir(const std::string& name) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    return dir;
}

TEST(Config, Defaults) {
    const lw::Config cfg = lw::Config::loadFromJson("{}");
    EXPECT_EQ(cfg.map.width, 105);
    EXPECT_EQ(cfg.map.height, 95);
    EXPECT_EQ(cfg.map.blockSize, 15);
    EXPECT_EQ(cfg.map.panelWidth, 600);
    EXPECT_DOUBLE_EQ(cfg.map.forceCoastRangeMultiplier, 1.0);
    EXPECT_DOUBLE_EQ(cfg.map.forceCoastStrengthMultiplier, 1.0);
    EXPECT_NEAR(cfg.army.baseSpeed, 0.3, 1e-12);
    EXPECT_NEAR(cfg.army.bounceJitterRangeRad, 0.03, 1e-12);
    EXPECT_NEAR(cfg.army.spawnAngleStep, 1.0, 1e-12);
    // 河流（二期反馈）：过河抖动半区间；河流专用梯度裁剪与平滑。
    EXPECT_NEAR(cfg.river.crossAngleJitterRad, 0.35, 1e-12);
    EXPECT_NEAR(cfg.river.gen.gmin, 0.25, 1e-12);
    EXPECT_NEAR(cfg.river.gen.gmax, 0.40, 1e-12);
    EXPECT_NEAR(cfg.river.gen.gradientSmoothScale, 48.0, 1e-12);
    EXPECT_NEAR(cfg.river.gen.mountainSourceWeight, 10.0, 1e-12);
    EXPECT_NEAR(cfg.sea.goSeaIncrease, 1.7 / 20000.0, 1e-12);
    EXPECT_EQ(cfg.units[0].cost, 1.0);
    EXPECT_EQ(cfg.units[1].cost, 3.97);
    EXPECT_EQ(cfg.units[3].speedMult, 0.6);
    // 细节改进（2026-08）：先锋 bounceMult 0.4（60% 不反弹）、开拓恒反弹 + 山地特性。
    EXPECT_EQ(cfg.units[1].bounceMult, 0.4);
    EXPECT_EQ(cfg.units[2].bounceMult, 1.0);
    EXPECT_EQ(cfg.units[2].mountainEnterMult, 1.6);
    EXPECT_EQ(cfg.units[2].mountainNoSlow, true);
    // 内置默认势力仍为 1..8；数据文件可额外追加配置势力。
    ASSERT_EQ(cfg.factions.size(), 9u);
    EXPECT_EQ(cfg.factions[1].unitPreference[0], 2.0);   // 红：普通兵偏好 2（P11 改版）
    EXPECT_EQ(cfg.factions[3].speedMultAll, 1.5);        // 青：全速 ×1.5
    EXPECT_EQ(cfg.factions[5].extraLaserBeams, 2);       // 绿：激光 3 条
    EXPECT_EQ(cfg.factions[6].bombRadiusBonus, 0.7);     // 橙：爆炸半径增加 70%
    EXPECT_EQ(cfg.effect.bomb.baseRadius, 2.4);          // 炸弹死亡爆炸基础半径
    EXPECT_EQ(cfg.effect.bomb.expansionRate, 1.0);       // 内置默认；数据配置为 0.5
    EXPECT_EQ(cfg.factions[7].mineTriggerBombRadiusBonus, 0.3);  // 紫：地雷爆炸半径增加 30%
    EXPECT_EQ(cfg.factions[8].freeArmyChance, 0.6);      // 品红：免费产兵
    // 双色系统（⑫）：副色默认浅灰 191；中立灰占位主色 = 深灰 96（用户定夺"深灰+浅灰"）。
    EXPECT_EQ(cfg.factions[0].color, (std::array<int, 3>{96, 96, 96}));
    for (int id = 0; id < static_cast<int>(cfg.factions.size()); ++id)
        EXPECT_EQ(cfg.factions[static_cast<size_t>(id)].secondary,
                  (std::array<int, 3>{191, 191, 191}));
    // 双色混合比例默认（render.tile 主:副:白、render.city.mix 主:副:黑）。
    EXPECT_NEAR(cfg.render.tileMix.primary, 0.35, 1e-12);
    EXPECT_NEAR(cfg.render.tileMix.secondary, 0.35, 1e-12);
    EXPECT_NEAR(cfg.render.tileMix.white, 0.30, 1e-12);
    EXPECT_NEAR(cfg.render.city.mix.primary, 0.60, 1e-12);
    EXPECT_NEAR(cfg.render.city.mix.secondary, 0.20, 1e-12);
    EXPECT_NEAR(cfg.render.city.mix.black, 0.20, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.primary, 0.60, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.secondary, 0.10, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.black, 0.30, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.areaDivisor, 3.0, 1e-12);
    EXPECT_EQ(cfg.render.mountain.sourceWidth, 128);
    EXPECT_EQ(cfg.render.mountain.sourceHeight, 128);
    EXPECT_NEAR(cfg.render.mountain.strokeWidthPx, 6.0, 1e-12);
    EXPECT_EQ(cfg.render.mountain.segments.size(), 4u);
    // 旧死键 cyanSeaMult 已删除（势力3 下海概率 ×0.666 由 factions[3].seaMult 承担）。
    EXPECT_NEAR(cfg.factions[3].seaMult, 0.666, 1e-9);
    // P9 新兵种（手枪/霰弹）与 projectile 段。
    ASSERT_EQ(cfg.units.size(), 8u);
    EXPECT_EQ(cfg.units[6].cost, 80.0);       // 手枪成本 80
    EXPECT_EQ(cfg.units[6].speedMult, 0.5);   // 速度 0.5×
    EXPECT_EQ(cfg.units[6].sizeMult, 1.3);    // 碰撞半径 1.3×
    // 武器 profile（规格 §5.4）：周期动作与射弹属性在 cfg.weapons，兵种只引用 id。
    EXPECT_EQ(cfg.units[6].weapon, "pistol");
    EXPECT_EQ(cfg.unitWeapon(6).periodic, lw::PeriodicAction::firePistol);
    EXPECT_EQ(cfg.unitWeapon(6).periodTicks, 240);
    EXPECT_EQ(cfg.unitWeapon(6).bulletSpeed, 0.25);
    EXPECT_EQ(cfg.unitWeapon(6).bulletLifespanTicks, 180);
    EXPECT_EQ(cfg.units[7].cost, 120.0);      // 霰弹成本 120
    EXPECT_EQ(cfg.units[7].speedMult, 0.5);
    EXPECT_EQ(cfg.units[7].sizeMult, 1.3);
    EXPECT_EQ(cfg.units[7].weapon, "shotgun");
    EXPECT_EQ(cfg.unitWeapon(7).periodic, lw::PeriodicAction::fireShotgun);
    EXPECT_EQ(cfg.unitWeapon(7).periodTicks, 360);
    EXPECT_NEAR(cfg.unitWeapon(7).bulletSpeed, 1.0 / 6.0, 1e-12);
    // 2026-08 细节改进：速度方差收窄到基准值 0.8~1.2 倍（±20% = 基准的 1/5）。
    EXPECT_NEAR(cfg.unitWeapon(7).bulletSpeedJitter, 0.2 / 6.0, 1e-12);
    EXPECT_EQ(cfg.unitWeapon(7).bulletCount, 3);
    EXPECT_EQ(cfg.unitWeapon(7).bulletLifespanTicks, 120);
    // P9（2026-08-07）散射：霰弹全角 40°（=2π/9，π 分数），单颗抖动 = 半角的 0.3。
    EXPECT_EQ(cfg.unitWeapon(6).bulletSpreadPIFrac, 0.0);  // 手枪单发无散射
    EXPECT_NEAR(cfg.unitWeapon(7).bulletSpreadPIFrac, 2.0 / 9.0, 1e-12);
    EXPECT_NEAR(cfg.unitWeapon(7).bulletSpreadJitterFrac, 0.3, 1e-12);
    EXPECT_EQ(cfg.projectile.drawSize, 32);  // 子弹 sprite 边长（逻辑屏幕像素）
    EXPECT_EQ(cfg.terrain.mountain.projectileLifespanCostMult, 2.0);
    // P14 经济重构：朴素逐 tick 收入键（占位默认）；旧魔法公式键已删除。
    EXPECT_NEAR(cfg.economy.initialEconomy, 1.1, 1e-12);
    EXPECT_NEAR(cfg.economy.perLandIncome, 0.003, 1e-12);  // 内置默认保持原值
    EXPECT_NEAR(cfg.economy.cityBaseMult, 8.0, 1e-12);     // 内置默认保持原值
    EXPECT_NEAR(cfg.economy.capitalBase, 0.0, 1e-12);
}

TEST(Config, JsonOverrides) {
    const char* json = R"({
        "map": { "blockSize": 20, "forceCoastRangeMultiplier": 2.5,
                 "forceCoastStrengthMultiplier": 1.75 },
        "army": { "baseSpeed": 0.5, "bounceJitterRangeRad": 0.07, "spawnAngleStep": 0.25 },
        "units": [ { "type": "laser", "cost": 99.0, "riverCrossMult": 2.5 } ],
        "river": { "crossChance": 0.25, "crossAngleJitterRad": 0.6,
                   "gen": { "gmin": 0.1, "gmax": 0.9, "gradientSmoothScale": 4.0,
                            "mountainSourceWeight": 4.0 } },
        "factions": [ { "id": 1, "color": [1,2,3], "secondary": [4,5,6],
                        "unitPreference": { "normal": 2.5 } } ],
        "render": { "mountain": { "sourceWidth": 256, "strokeWidthPx": 8.0,
                                      "areaReference": 2.0,
                                      "segments": [[0, 128, 128, 0]] },
                    "tile": { "primary": 0.4, "secondary": 0.3, "white": 0.3 },
                    "city": { "mix": { "primary": 0.7, "secondary": 0.1, "black": 0.2 },
                               "spawnArrow": { "primary": 0.5, "secondary": 0.2, "black": 0.3,
                                                "areaDivisor": 4.0 } },
                     "river": { "widthU": 0.35, "color": [12, 34, 56], "minPx": 2.5, "minCellPx": 4.0 } },
        "economy": { "initialEconomy": 5.0, "perLandIncome": 0.5, "cityBaseMult": 3.0 }
    })";
    const lw::Config cfg = lw::Config::loadFromJson(json);
    EXPECT_EQ(cfg.map.blockSize, 20);
    EXPECT_DOUBLE_EQ(cfg.map.forceCoastRangeMultiplier, 2.5);
    EXPECT_DOUBLE_EQ(cfg.map.forceCoastStrengthMultiplier, 1.75);
    EXPECT_NEAR(cfg.army.baseSpeed, 0.5, 1e-12);
    EXPECT_NEAR(cfg.army.bounceJitterRangeRad, 0.07, 1e-12);
    EXPECT_NEAR(cfg.army.spawnAngleStep, 0.25, 1e-12);
    EXPECT_EQ(cfg.render.mountain.sourceWidth, 256);
    EXPECT_NEAR(cfg.render.mountain.strokeWidthPx, 8.0, 1e-12);
    EXPECT_NEAR(cfg.render.mountain.areaReference, 2.0, 1e-12);
    ASSERT_EQ(cfg.render.mountain.segments.size(), 1u);
    EXPECT_NEAR(cfg.units[3].cost, 99.0, 1e-12);
    EXPECT_NEAR(cfg.units[3].riverCrossMult, 2.5, 1e-12);
    EXPECT_NEAR(cfg.units[0].riverCrossMult, 1.0, 1e-12);  // 未覆盖的保持默认
    EXPECT_NEAR(cfg.river.crossChance, 0.25, 1e-12);
    EXPECT_NEAR(cfg.river.crossAngleJitterRad, 0.6, 1e-12);      // 二期反馈
    EXPECT_NEAR(cfg.river.gen.gmin, 0.1, 1e-12);
    EXPECT_NEAR(cfg.river.gen.gmax, 0.9, 1e-12);
    EXPECT_NEAR(cfg.river.gen.gradientSmoothScale, 4.0, 1e-12);
    EXPECT_NEAR(cfg.river.gen.mountainSourceWeight, 4.0, 1e-12);
    EXPECT_EQ(cfg.units[0].cost, 1.0);  // 未覆盖的保持默认
    EXPECT_EQ(cfg.factions[1].color[0], 1);
    EXPECT_EQ(cfg.factions[1].color[1], 2);
    EXPECT_EQ(cfg.factions[1].color[2], 3);
    EXPECT_EQ(cfg.factions[1].secondary, (std::array<int, 3>{4, 5, 6}));  // 副色覆盖
    EXPECT_EQ(cfg.factions[1].unitPreference[0], 2.5);
    EXPECT_EQ(cfg.factions[1].unitPreference[1], 1.0);  // 未覆盖的保持默认
    EXPECT_NEAR(cfg.render.tileMix.primary, 0.4, 1e-12);
    EXPECT_NEAR(cfg.render.city.mix.primary, 0.7, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.primary, 0.5, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.secondary, 0.2, 1e-12);
    EXPECT_NEAR(cfg.render.city.spawnArrow.areaDivisor, 4.0, 1e-12);
    EXPECT_NEAR(cfg.render.river.widthU, 0.35, 1e-12);
    EXPECT_NEAR(cfg.render.river.minPx, 2.5, 1e-12);
    EXPECT_EQ(cfg.render.river.color, (std::array<int, 3>{12, 34, 56}));
    EXPECT_NEAR(cfg.render.river.minCellPx, 4.0, 1e-12);
    // 河流渲染键往返（loadFromJson(toJson) 无损）。
    const lw::Config riverRoundTrip = lw::Config::loadFromJson(cfg.toJson());
    EXPECT_NEAR(riverRoundTrip.render.river.widthU, 0.35, 1e-12);
    EXPECT_NEAR(riverRoundTrip.render.river.minPx, 2.5, 1e-12);
    EXPECT_EQ(riverRoundTrip.render.river.color, (std::array<int, 3>{12, 34, 56}));
    EXPECT_NEAR(riverRoundTrip.render.river.minCellPx, 4.0, 1e-12);
    EXPECT_NEAR(riverRoundTrip.river.crossChance, 0.25, 1e-12);
    EXPECT_NEAR(riverRoundTrip.river.crossAngleJitterRad, 0.6, 1e-12);  // 二期反馈往返
    EXPECT_NEAR(riverRoundTrip.river.gen.gmin, 0.1, 1e-12);
    EXPECT_NEAR(riverRoundTrip.river.gen.gmax, 0.9, 1e-12);
    EXPECT_NEAR(riverRoundTrip.river.gen.gradientSmoothScale, 4.0, 1e-12);
    EXPECT_NEAR(riverRoundTrip.river.gen.mountainSourceWeight, 4.0, 1e-12);
    EXPECT_NEAR(riverRoundTrip.units[3].riverCrossMult, 2.5, 1e-12);
    EXPECT_NEAR(cfg.economy.initialEconomy, 5.0, 1e-12);
    EXPECT_NEAR(cfg.economy.perLandIncome, 0.5, 1e-12);
    EXPECT_NEAR(cfg.economy.cityBaseMult, 3.0, 1e-12);
    EXPECT_NEAR(cfg.economy.capitalBase, 0.0, 1e-12);  // 未覆盖的保持默认
}

TEST(Config, JsoncCommentsAreAccepted) {
    const lw::Config cfg = lw::Config::loadFromJson(R"JSONC(
        // JSONC line comment
        { "army": { "baseSpeed": 0.42 /* inline block comment */ } }
    )JSONC");
    EXPECT_DOUBLE_EQ(cfg.army.baseSpeed, 0.42);
}

TEST(Config, ReleaseConfigPassesStrictValidation) {
    std::string error;
    EXPECT_TRUE(lw::Config::validateFile("data/config.jsonc", &error)) << error;
}

// 盟友边界闸门参数（c/η/h）全部走 config：可覆盖、往返无损、越界被拒（开发文档 §12）。
TEST(Config, TerrainGenerationKeysRoundTripAndValidate) {
    const auto cfg = lw::Config::loadFromJson(R"({"map": {
        "noiseGen": {"featureCount": 4, "octaves": 3, "lacunarity": 1.5, "gain": 0.4},
        "mountainGen": {"ridgeWeight": 0.7, "ridgeSmoothPasses": 2}
    }})");
    const auto roundTrip = lw::Config::loadFromJson(cfg.toJson());
    EXPECT_DOUBLE_EQ(roundTrip.map.noiseGen.featureCount, 4.0);
    EXPECT_EQ(roundTrip.map.noiseGen.octaves, 3);
    EXPECT_DOUBLE_EQ(roundTrip.map.noiseGen.lacunarity, 1.5);
    EXPECT_DOUBLE_EQ(roundTrip.map.noiseGen.gain, 0.4);
    EXPECT_DOUBLE_EQ(roundTrip.map.mountainGen.ridgeWeight, 0.7);
    EXPECT_EQ(roundTrip.map.mountainGen.ridgeSmoothPasses, 2);
    std::string error;
    ASSERT_TRUE(roundTrip.validate(&error)) << error;
    auto bad = cfg;
    bad.map.noiseGen.featureCount = 0.0;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.noiseGen.octaves = 9;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.noiseGen.lacunarity = std::numeric_limits<double>::infinity();
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.noiseGen.gain = 1.1;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.mountainGen.ridgeWeight = -0.1;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.mountainGen.ridgeSmoothPasses = -1;
    EXPECT_FALSE(bad.validate(&error));
}

TEST(Config, WetlandFieldKeysRoundTripAndValidate) {
    const auto cfg = lw::Config::loadFromJson(R"({"map":{"swampGen":{
        "patchScale":1.25,"environmentWeight":0.4,
        "mountainWeight":2.5,"mountainRangeU":18.0
    }}})");
    const auto roundTrip = lw::Config::loadFromJson(cfg.toJson());
    EXPECT_DOUBLE_EQ(roundTrip.map.swampGen.patchScale, 1.25);
    EXPECT_DOUBLE_EQ(roundTrip.map.swampGen.environmentWeight, 0.4);
    EXPECT_DOUBLE_EQ(roundTrip.map.swampGen.mountainWeight, 2.5);
    EXPECT_DOUBLE_EQ(roundTrip.map.swampGen.mountainRangeU, 18.0);
    std::string error;
    EXPECT_TRUE(roundTrip.validate(&error)) << error;
    auto bad = cfg;
    bad.map.swampGen.patchScale = 0.0;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.swampGen.environmentWeight = -0.1;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.swampGen.mountainWeight = -0.1;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.swampGen.mountainRangeU = 0.0;
    EXPECT_FALSE(bad.validate(&error));
    bad = cfg;
    bad.map.swampGen.mountainRangeU = std::numeric_limits<double>::infinity();
    EXPECT_FALSE(bad.validate(&error));
}

TEST(Config, AllyGateKeysLoadRoundTripAndValidate) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "allyGate": {"leakPerCell": 0.1, "tolerancePerCell": 0.02, "alarmThreshold": 8.0}
    })");
    EXPECT_DOUBLE_EQ(cfg.allyGate.leakPerCell, 0.1);
    EXPECT_DOUBLE_EQ(cfg.allyGate.tolerancePerCell, 0.02);
    EXPECT_DOUBLE_EQ(cfg.allyGate.alarmThreshold, 8.0);

    // loadFromJson(toJson) 无损：参数进快照/存档的 config 通道。
    const lw::Config roundTrip = lw::Config::loadFromJson(cfg.toJson());
    EXPECT_DOUBLE_EQ(roundTrip.allyGate.leakPerCell, 0.1);
    EXPECT_DOUBLE_EQ(roundTrip.allyGate.tolerancePerCell, 0.02);
    EXPECT_DOUBLE_EQ(roundTrip.allyGate.alarmThreshold, 8.0);

    // 缺键 → 内置默认（config 是覆盖式）；默认值本身合法。
    const lw::Config defaults;
    EXPECT_GT(defaults.allyGate.leakPerCell, 0.0);
    EXPECT_GE(defaults.allyGate.tolerancePerCell, 0.0);
    EXPECT_GT(defaults.allyGate.alarmThreshold, 0.0);

    // 越界被 validate 拒绝：泄漏 / 裕度 >= 0，阈值有限且 > 0。
    std::string err;
    lw::Config bad = lwtest::loadCfg();
    bad.allyGate.leakPerCell = -1.0;
    EXPECT_FALSE(bad.validate(&err));
    bad = lwtest::loadCfg();
    bad.allyGate.tolerancePerCell = -0.5;
    EXPECT_FALSE(bad.validate(&err));
    bad = lwtest::loadCfg();
    bad.allyGate.alarmThreshold = 0.0;
    EXPECT_FALSE(bad.validate(&err));
    bad = lwtest::loadCfg();
    bad.allyGate.alarmThreshold = std::numeric_limits<double>::infinity();
    EXPECT_FALSE(bad.validate(&err));
}

TEST(Config, FactionBuffsUseTechLevelFormat) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "factions": [{
            "id": 1,
            "buffs": [
                {"type": "UnitSpeedAdd", "param": "pioneer", "magnitude": 0.25},
                {"type": "ProjectileCountExtra", "param": 7, "magnitude": 2}
            ]
        }]
    })");
    ASSERT_EQ(cfg.factions[1].buffs.size(), 2u);
    EXPECT_EQ(cfg.factions[1].buffs[0].param, static_cast<int>(lw::ArmyType::pioneer));
    EXPECT_DOUBLE_EQ(cfg.factions[1].buffs[0].magnitude, 0.25);
    EXPECT_EQ(cfg.factions[1].buffs[1].param, static_cast<int>(lw::ArmyType::shotgun));
    EXPECT_DOUBLE_EQ(cfg.factions[1].buffs[1].magnitude, 2.0);
}

TEST(Config, FreeArmyChanceCarriesSpawnUnitParam) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "factions": [{
            "id": 1,
            "buffs": [{"type": "FreeArmyChance", "param": "normal", "magnitude": 0.5}]
        }]
    })");
    ASSERT_EQ(cfg.factions[1].buffs.size(), 1u);
    EXPECT_EQ(cfg.factions[1].buffs[0].param, static_cast<int>(lw::ArmyType::normal));
}

TEST(Config, ExternalFactionFileLoadsMultipleFreeArmyChances) {
    const lw::Config cfg = lw::Config::loadFromFile("data/config.jsonc");
    ASSERT_GE(cfg.factions.size(), 10u);
    ASSERT_EQ(cfg.factions[9].buffs.size(), 9u);
    EXPECT_EQ(cfg.factions[9].buffs[3].type, lw::BuffType::FreeArmyChance);
    EXPECT_EQ(cfg.factions[9].buffs[3].param, static_cast<int>(lw::ArmyType::laser));
    EXPECT_DOUBLE_EQ(cfg.factions[9].buffs[3].magnitude, 0.5);
    EXPECT_EQ(cfg.factions[9].buffs[4].type, lw::BuffType::FreeArmyChance);
    EXPECT_EQ(cfg.factions[9].buffs[4].param, static_cast<int>(lw::ArmyType::bomb));
    EXPECT_DOUBLE_EQ(cfg.factions[9].buffs[4].magnitude, 0.5);
}

TEST(Config, AppendedFactionIsLoadedAndSerialized) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "factions": [{
            "id": 9,
            "name": "测试势力",
            "color": [255, 204, 181],
            "secondary": [168, 255, 89],
            "unitPreference": {"bomb": 3.0},
            "buffs": [{"type": "BombExplosionRadiusAdd", "param": "bomb", "magnitude": 1.5}]
        }]
    })");
    ASSERT_EQ(cfg.factions.size(), 10u);
    EXPECT_EQ(cfg.factions[9].name, "测试势力");
    EXPECT_EQ(cfg.factions[9].color, (std::array<int, 3>{255, 204, 181}));
    EXPECT_EQ(cfg.factions[9].secondary, (std::array<int, 3>{168, 255, 89}));
    EXPECT_DOUBLE_EQ(cfg.factions[9].unitPreference[static_cast<int>(lw::ArmyType::bomb)], 3.0);
    ASSERT_EQ(cfg.factions[9].buffs.size(), 1u);
    EXPECT_EQ(cfg.factions[9].buffs[0].type, lw::BuffType::BombExplosionRadiusAdd);
    EXPECT_EQ(cfg.factions[9].buffs[0].param, static_cast<int>(lw::ArmyType::bomb));

    const lw::Config roundTrip = lw::Config::loadFromJson(cfg.toJson());
    EXPECT_EQ(roundTrip.factions[9].name, "测试势力");
    EXPECT_DOUBLE_EQ(roundTrip.factions[9].buffs[0].magnitude, 1.5);
}

TEST(Config, TwoToneDerivedColors) {
    // 双色派生色公式（⑫）：地块格 = 主:副:白、城市图标 = 主:副:黑（加权平均四舍五入）。
    const lw::Config cfg = lw::Config::loadFromJson("{}");
    // 红势力（主 255,0,0 / 副 191）：tile = 0.35·255+0.35·191+0.30·255=232.6→233，
    // g/b = 0.35·0+0.35·191+0.30·255=143.35→143。
    EXPECT_EQ(cfg.factionTileColor(1), (std::array<int, 3>{233, 143, 143}));
    // 城市图标 = 0.6·255+0.2·191=191.2→191、g = 0.2·191=38.2→38。
    EXPECT_EQ(cfg.factionCityColor(1), (std::array<int, 3>{191, 38, 38}));
    // 中立（深灰 96 + 浅灰）：tile → 0.35·96+0.35·191+0.30·255=176.95→177；city → 95.8→96。
    EXPECT_EQ(cfg.factionTileColor(0), (std::array<int, 3>{177, 177, 177}));
    EXPECT_EQ(cfg.factionCityColor(0), (std::array<int, 3>{96, 96, 96}));
    // 越界 → 中性灰占位（不崩）。
    EXPECT_EQ(cfg.factionTileColor(99), (std::array<int, 3>{177, 177, 177}));
}

TEST(Config, TileVariationGradient) {
    // 双色密铺分档（2026-08）：factionTileColor(id, t) 沿 variation 在副色侧/主色侧渐变。
    // 默认 TileMix = {0.35, 0.35, 0.30}, variation = 0.1 → t=0 权重 (0.25,0.45,0.30)、
    // t=0.5 (0.35,0.35,0.30)、t=1 (0.45,0.25,0.30)。红势力（主 255,0,0 / 副 191）。
    const lw::Config cfg = lw::Config::loadFromJson("{}");
    // t=0.5 = 中点 = factionTileColor(id)。
    EXPECT_EQ(cfg.factionTileColor(1, 0.5), cfg.factionTileColor(1));
    // t=0（副色侧）：r = 0.25·255+0.45·191+0.30·255 = 226.2→226；g/b = 0.45·191+0.30·255 = 162.45→162。
    EXPECT_EQ(cfg.factionTileColor(1, 0.0), (std::array<int, 3>{226, 162, 162}));
    // t=1（主色侧）：r = 0.45·255+0.25·191+0.30·255 = 239.0→239；g/b = 0.25·191+0.30·255 = 124.25→124。
    EXPECT_EQ(cfg.factionTileColor(1, 1.0), (std::array<int, 3>{239, 124, 124}));
    // 单调：t 越大主权重越大 → r 应随 t 递增（通道：红通道主色分量高）。
    EXPECT_LT(cfg.factionTileColor(1, 0.0)[0], cfg.factionTileColor(1, 0.5)[0]);
    EXPECT_LT(cfg.factionTileColor(1, 0.5)[0], cfg.factionTileColor(1, 1.0)[0]);
    // 中立（96 主 / 191 副，id0）：t=0 → (186,186,186)；t=1 → (167,167,167)（对角单调递减）。
    EXPECT_EQ(cfg.factionTileColor(0, 0.0), (std::array<int, 3>{186, 186, 186}));
    EXPECT_EQ(cfg.factionTileColor(0, 1.0), (std::array<int, 3>{167, 167, 167}));
    // 越界用中性灰占位，不崩。
    EXPECT_EQ(cfg.factionTileColor(99, 0.0), (std::array<int, 3>{186, 186, 186}));
}

TEST(Config, LoadsDataFile) {
    // 从项目根运行（ctest 的 WORKING_DIRECTORY 已设为源码根）。
    // 口径（2026-10-04）：真实 data 文件里**会随手调的数值不钉死**——钉死会让正常调参变成一个
    // 失败的测试，且期望值被"顺手改一下"之后就再也抓不到真正的数据损坏。这里只校验两类事实：
    //   ① 结构/合并：数量与身份字段、JSONC 专有项确实并进了对应势力；
    //   ② 合法域：各段关键数值被真的解析出来且落在合法范围（不是整段回退成默认值）。
    // 真实文件本身能否解析/通过严格校验由 Config.ReleaseConfigPassesStrictValidation 覆盖；
    // 解析器的精确数值映射由本文件的合成 fixture 用例覆盖（如 AppendedFactionIsLoadedAndSerialized）。
    const lw::Config cfg = lw::Config::loadFromFile("data/config.jsonc");

    // ① 结构 / 合并证据。
    EXPECT_EQ(cfg.factions.size(), 10u);    // factions.csv（10 行）
    EXPECT_EQ(cfg.tech.techs.size(), 22u);  // techs.csv + techs.jsonc 合并
    ASSERT_GE(cfg.units.size(), 8u);        // units.csv（下面要读下标 6/7）
    EXPECT_EQ(cfg.factions[9].name, "测试");  // 仅存在于 factions.jsonc 的追加势力
    EXPECT_EQ(cfg.factions[9].description, "用于debug");
    ASSERT_EQ(cfg.factions[9].nameColors, (std::vector<std::string>{"primary", "secondary"}));
    EXPECT_EQ(cfg.factions[9].color, (std::array<int, 3>{255, 204, 181}));
    EXPECT_EQ(cfg.factions[9].secondary, (std::array<int, 3>{168, 255, 89}));
    EXPECT_DOUBLE_EQ(cfg.factions[9].unitPreference[static_cast<int>(lw::ArmyType::bomb)], 2.0);
    // 双色系统（⑫）：数据文件 id0 = 深灰主色 + 浅灰副色；id1 副色 = 浅灰。
    EXPECT_EQ(cfg.factions[0].color, (std::array<int, 3>{96, 96, 96}));
    EXPECT_EQ(cfg.factions[0].secondary, (std::array<int, 3>{191, 191, 191}));
    EXPECT_EQ(cfg.factions[1].secondary, (std::array<int, 3>{191, 191, 191}));
    // JSONC 给 CSV 势力加的 buff 确实合并进来了（>0 说明整条 buff 没被吞掉）。
    EXPECT_GT(cfg.factions[6].bombRadiusBonus, 0.0);
    EXPECT_GT(cfg.factions[7].mineTriggerBombRadiusBonus, 0.0);
    EXPECT_GT(cfg.factions[9].bombRadiusBonus, 0.0);

    // ② 各段合法域（存在且合理；具体数值属调参，不钉死）。
    EXPECT_GT(cfg.map.width, 0);
    EXPECT_GT(cfg.map.forceCoastRangeMultiplier, 0.0);
    EXPECT_GT(cfg.map.forceCoastStrengthMultiplier, 0.0);
    EXPECT_GE(cfg.army.bounceJitterRangeRad, 0.0);
    EXPECT_GT(cfg.army.spawnAngleStep, 0.0);
    EXPECT_GT(cfg.army.baseSpeed, 0.0);
    EXPECT_GT(cfg.effect.bomb.lifetimeTicks, 0);
    EXPECT_GT(cfg.effect.bomb.conquerEveryTicks, 0);
    EXPECT_GT(cfg.effect.bomb.expansionRate, 0.0);
    EXPECT_GT(cfg.effect.mine.armTicks, 0);
    EXPECT_GT(cfg.effect.mine.checkEveryTicks, 0);
    EXPECT_GT(cfg.effect.mine.timeoutTicks, 0);
    EXPECT_GT(cfg.effect.mine.triggerRadius, 0.0);
    EXPECT_GT(cfg.effect.laser.durationTicks, 0);
    EXPECT_GE(cfg.effect.laser.extendPerTick, 0);
    EXPECT_GT(cfg.terrain.mountain.projectileLifespanCostMult, 0.0);
    EXPECT_GT(cfg.economy.perLandIncome, 0.0);
    EXPECT_GT(cfg.economy.cityBaseMult, 0.0);
    EXPECT_GE(cfg.capital.relocationDelayTicks, 0.0);
    EXPECT_GT(cfg.unitWeapon(6).periodTicks, 0);
    EXPECT_GT(cfg.unitWeapon(6).bulletSpeed, 0.0);
    EXPECT_GT(cfg.unitWeapon(6).bulletLifespanTicks, 0);
    EXPECT_GT(cfg.unitWeapon(7).periodTicks, 0);
    EXPECT_GT(cfg.unitWeapon(7).bulletSpeed, 0.0);
    EXPECT_GE(cfg.unitWeapon(7).bulletSpeedJitter, 0.0);
    EXPECT_GT(cfg.unitWeapon(7).bulletLifespanTicks, 0);
    EXPECT_GT(cfg.unitWeapon(7).bulletSpreadPIFrac, 0.0);
    EXPECT_GT(cfg.render.city.spawnArrow.areaDivisor, 0.0);
    // 建筑表（规格 §5.1）：单值列被读到、且 range 合法（数值本身是调参键，不钉死具体值）。
    for (int t = 0; t < lw::kBuildingTypeCount; ++t) {
        EXPECT_GE(cfg.buildings[static_cast<size_t>(t)].cost, 0.0);
        EXPECT_GT(cfg.buildings[static_cast<size_t>(t)].scale, 0.0);
        EXPECT_GE(cfg.buildings[static_cast<size_t>(t)].arrowRadius, 0.0);
    }
    EXPECT_GT(cfg.sea.goSeaIncrease, 0.0);
    EXPECT_GT(cfg.sea.goSeaChanceDenominator, 0.0);
    EXPECT_GT(cfg.factions[1].unitPreference[0], 0.0);
    EXPECT_GT(cfg.factions[3].seaMult, 0.0);
    // 渲染混合权重：各分量 ∈ [0,1]；主色份额必须为正（否则整块地是副色/底色）。
    const auto inUnitRange = [](double v) { return v >= 0.0 && v <= 1.0; };
    EXPECT_TRUE(inUnitRange(cfg.render.tileMix.primary));
    EXPECT_TRUE(inUnitRange(cfg.render.tileMix.secondary));
    EXPECT_TRUE(inUnitRange(cfg.render.tileMix.white));
    EXPECT_TRUE(inUnitRange(cfg.render.city.mix.primary));
    EXPECT_TRUE(inUnitRange(cfg.render.city.mix.secondary));
    EXPECT_TRUE(inUnitRange(cfg.render.city.mix.black));
    EXPECT_GT(cfg.render.city.mix.primary, 0.0);
    EXPECT_GT(cfg.render.city.spawnArrow.primary, 0.0);
    EXPECT_TRUE(inUnitRange(cfg.render.city.spawnArrow.secondary));
    EXPECT_TRUE(inUnitRange(cfg.render.city.spawnArrow.black));
    EXPECT_GT(cfg.render.player.hoverCityRadius, 0.0);
    EXPECT_GE(cfg.render.player.markerRingMargin, 0.0);
    // 河流参数同样是**调参键**（用户会随时改 data/*.jsonc 观察手感）：只断言"键被读到且
    // 落在合法域"，不钉死数值 —— 钉死数值会让正常调参变成一个失败的测试。
    EXPECT_GT(cfg.render.river.widthU, 0.0);                          // data/render.jsonc
    EXPECT_GE(cfg.render.river.minPx, 0.0);
    EXPECT_GE(cfg.render.river.minCellPx, 0.0);
    EXPECT_GE(cfg.render.river.color[0], 0);
    EXPECT_LE(cfg.render.river.color[0], 255);
    EXPECT_GE(cfg.river.crossChance, 0.0);                            // data/config.jsonc
    EXPECT_LE(cfg.river.crossChance, 1.0);
    EXPECT_NE(cfg.river.gen.gradientWeight, 0.0);
    EXPECT_GE(cfg.river.gen.maxStepsPerRiver, 0);
    // 二期反馈：过河抖动 / 梯度裁剪与平滑（同样只校验合法域，不钉死数值）。
    EXPECT_GE(cfg.river.crossAngleJitterRad, 0.0);
    EXPECT_GE(cfg.river.gen.gmin, 0.0);
    EXPECT_LE(cfg.river.gen.gmin, cfg.river.gen.gmax);
    EXPECT_GT(cfg.river.gen.gradientSmoothScale, 0.0);
    EXPECT_GE(cfg.river.gen.mountainSourceWeight, 0.0);
    EXPECT_GE(cfg.units[0].riverCrossMult, 0.0);                      // units.jsonc 可选键
}

TEST(Config, MissingFileFallsBackToBuiltInDefaults) {
    // 开发树**不保留** data/default/（发行回退副本由打包脚本生成，见 .docs/导出发行版.md），
    // 所以缺文件时直接落到 src/core/Config.h 的内置默认值。
    const lw::Config cfg = lw::Config::loadFromFile("data/no_such_config.jsonc");
    EXPECT_EQ(cfg.map.width, 105);
    EXPECT_EQ(cfg.factions.size(), 9u);          // 内置默认势力 0..8
    EXPECT_DOUBLE_EQ(cfg.army.baseSpeed, 0.3);   // 内置默认（data/config.jsonc 是 0.15）
}

// A/B 回退机制本身（发行包用 B=data/default/）：用显式回退路径在临时目录里验证，不依赖仓库文件。
TEST(Config, InvalidFileFallsBackToExplicitFallbackConfig) {
    const std::filesystem::path dirA = makeTempConfigDir("landwar_test_fallback_a");
    const std::filesystem::path dirB = makeTempConfigDir("landwar_test_fallback_b");
    ASSERT_TRUE(writeTextFile(dirA / "config.jsonc", "{\"map\": {"));
    ASSERT_TRUE(writeTextFile(dirB / "config.jsonc", "{\"army\": {\"baseSpeed\": 0.42}}"));
    ASSERT_TRUE(writeTextFile(dirB / "techs.jsonc", "{ \"tech\": { } }"));
    const lw::Config cfg =
        lw::Config::loadFromFile((dirA / "config.jsonc").string(), (dirB / "config.jsonc").string());
    std::filesystem::remove_all(dirA);
    std::filesystem::remove_all(dirB);
    EXPECT_DOUBLE_EQ(cfg.army.baseSpeed, 0.42);  // 来自回退配置而不是内置 0.3
    EXPECT_EQ(cfg.map.width, 105);
}

TEST(Config, InvalidNumericValuesFallBackToDefaults) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "effect": { "bomb": { "conquerEveryTicks": 0 } },
        "sim": { "tickRate": 0 }
    })");
    EXPECT_EQ(cfg.effect.bomb.conquerEveryTicks, 2);
    EXPECT_DOUBLE_EQ(cfg.sim.tickRate, 60.0);
}

TEST(Config, InvalidTypesFallBackToDefaults) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "units": [{ "type": "normal", "cost": "not-a-number" }],
        "factions": [{ "id": 1, "color": [1, "bad", 3] }]
    })");
    EXPECT_DOUBLE_EQ(cfg.units[0].cost, 1.0);
    EXPECT_EQ(cfg.factions[1].color, (std::array<int, 3>{255, 0, 0}));
}

TEST(Config, TypeErrorKeepsOtherKeysInsteadOfGlobalFallback) {
    // M1：单键类型错误只回退该键，不能整份配置回退内置默认。
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "map": { "blockSize": 15.0, "panelWidth": 555, "capitalMinDistance": 42 }
    })");
    EXPECT_EQ(cfg.map.blockSize, 15);        // 15.0 非整数 → 该键回退默认
    EXPECT_EQ(cfg.map.panelWidth, 555);      // 其余键仍生效（未被全局回退吞掉）
    EXPECT_EQ(cfg.map.capitalMinDistance, 42);
}

TEST(Config, UnknownBuffParamIsSkippedNotAppliedToAllUnits) {
    // M2：拼错的兵种名不能静默变成 -1（全兵种），改为跳过该条 buff。
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "factions": [{
            "id": 1,
            "buffs": [
                {"type": "UnitSpeedAdd", "param": "pioner", "magnitude": 0.5},
                {"type": "UnitSpeedAdd", "param": "pioneer", "magnitude": 0.25}
            ]
        }]
    })");
    ASSERT_EQ(cfg.factions[1].buffs.size(), 1u);  // 拼错的一条被跳过
    EXPECT_EQ(cfg.factions[1].buffs[0].param, static_cast<int>(lw::ArmyType::pioneer));
    EXPECT_DOUBLE_EQ(cfg.factions[1].speedMultAll, 1.0);  // 未被误加到全兵种
}

TEST(Config, UnknownBuffTypeIsSkipped) {
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "factions": [{
            "id": 1,
            "buffs": [
                {"type": "NoSuchBuff", "param": "all", "magnitude": 0.5},
                {"type": "SeaChanceMult", "param": "all", "magnitude": 0.5}
            ]
        }]
    })");
    ASSERT_EQ(cfg.factions[1].buffs.size(), 1u);
    EXPECT_EQ(cfg.factions[1].buffs[0].type, lw::BuffType::SeaChanceMult);
}

TEST(Config, MultipleSameKindBuffsAccumulateInLegacyFields) {
    // M6：旧兼容汇总字段与 sim/Buff.cpp 的 computeMods 语义一致（加算累加、乘算连乘）。
    const lw::Config cfg = lw::Config::loadFromJson(R"({
        "factions": [{
            "id": 1,
            "buffs": [
                {"type": "UnitSpeedAdd", "param": "all", "magnitude": 0.5},
                {"type": "UnitSpeedAdd", "param": "all", "magnitude": 0.25},
                {"type": "SeaChanceMult", "param": "all", "magnitude": 0.5},
                {"type": "SeaChanceMult", "param": "all", "magnitude": 0.5}
            ]
        }]
    })");
    EXPECT_DOUBLE_EQ(cfg.factions[1].speedMultAll, 1.75);
    EXPECT_DOUBLE_EQ(cfg.factions[1].seaMult, 0.25);
}

TEST(Config, ValidateReportsInvalidRuntimeState) {
    lw::Config cfg = lw::Config::loadFromJson("{}");
    cfg.sim.tickRate = 0.0;
    std::string err;
    EXPECT_FALSE(cfg.validate(&err));
    EXPECT_NE(err.find("simulation"), std::string::npos);
}

// 二期反馈：新增的河流键必须落到合法域（负数/越界/除零都要拒绝）。
TEST(Config, ValidateRejectsBadRiverGradientAndJitter) {
    std::string err;
    {
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.crossAngleJitterRad = -0.1;
        EXPECT_FALSE(cfg.validate(&err));
    }
    {
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.gen.gmin = -1.0;
        EXPECT_FALSE(cfg.validate(&err));
    }
    {
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.gen.gmin = 0.9;  // gmin > gmax
        cfg.river.gen.gmax = 0.2;
        EXPECT_FALSE(cfg.validate(&err));
    }
    {
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.gen.gradientSmoothScale = 0.0;  // 会让中心差分除零
        EXPECT_FALSE(cfg.validate(&err));
    }
    {
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.gen.mountainSourceWeight = -0.1;  // 权重必须 >= 0
        EXPECT_FALSE(cfg.validate(&err));
    }
    {
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.gen.mountainSourceWeight = 0.0;  // 0 = 全平原，合法
        EXPECT_TRUE(cfg.validate(&err)) << err;
    }
    {
        // gmin == gmax == 0（纯均匀分布）是合法域。
        lw::Config cfg = lw::Config::loadFromJson("{}");
        cfg.river.gen.gmin = 0.0;
        cfg.river.gen.gmax = 0.0;
        EXPECT_TRUE(cfg.validate(&err)) << err;
    }
}

// §4 双向校验（2026-10）：category/tag 必须在注册表里，名字必须来自该 category 的唯一名字
// 来源（tech id / BuffType / ArmyType）。孤儿文案必须失败，而不是像以前那样静默通过。
TEST(Config, TextsRegistryRejectsOrphansAndUnknownCategoryTag) {
    // 便捷登记：format 留空（本轮只测类别/角色/名字来源）。
    const auto add = [](lw::Config& cfg, const char* key, const char* category, const char* tag,
                        const char* text) {
        cfg.texts.push_back(lw::Config::TextEntry{key, category, tag, "", "", text});
    };
    std::string err;
    {
        // 删掉/改名科技后残留的旧文案 → 孤儿。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "tech.delisted.desc", "tech", "desc", "孤儿");
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("tech.delisted.desc"), std::string::npos) << err;
    }
    {
        // category 打错（不在注册表里）。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "tehc.throttle_normal.desc", "tehc", "desc", "类别 typo");
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("tehc"), std::string::npos) << err;
    }
    {
        // tag 与 category 不匹配（buff 只有 template）。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "buff.UnitCostMult.displayName", "buff", "displayName", "角色 typo");
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("displayName"), std::string::npos) << err;
    }
    {
        // buff 名字必须来自 BuffType 枚举（不是任意字符串）。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "buff.UnitCostMulti.template", "buff", "template", "BuffType 名写错");
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("UnitCostMulti"), std::string::npos) << err;
    }
    {
        // unit 名字必须来自 ArmyType（+ 保留名 all）。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "unit.dragon.displayName", "unit", "displayName", "没有这个兵种");
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("unit.dragon.displayName"), std::string::npos) << err;
    }
    {
        // 合法：保留名 unit.all 已在数据里；预留类别 behavior 先只校验 tag（名字域待行为系统落地）。
        lw::Config cfg = lwtest::loadCfg();
        EXPECT_NE(cfg.textEntry("unit.all.displayName"), nullptr);
        add(cfg, "behavior.spawnUnit.template", "behavior", "template", "生成 {unit}");
        EXPECT_TRUE(cfg.validate(&err)) << err;
    }
    {
        // 四段 key（scope 尚未实现）不能绕过三段规则。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "tech.throttle_normal.detail.1", "tech", "detail", "一级说明");
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("tech.throttle_normal.detail.1"), std::string::npos) << err;
    }
    {
        // 未预留的 category（拼写相近的 ui 变体）同样被拒。
        lw::Config cfg = lwtest::loadCfg();
        add(cfg, "uis.hint.text", "uis", "text", "界面语");
        EXPECT_FALSE(cfg.validate(&err));
    }
    // §3 数值格式：用"改写已有行"的方式测（同一 key 不能重复登记）。
    const auto set = [](lw::Config& cfg, const char* key, const char* format, const char* text) {
        for (auto& entry : cfg.texts)
            if (entry.key == key) {
                entry.format = format;
                entry.text = text;
                return true;
            }
        return false;
    };
    {
        // format 原语必须在封闭集合内。
        lw::Config cfg = lwtest::loadCfg();
        ASSERT_TRUE(set(cfg, "buff.UnitCostMult.template", "noSuchSpec", "{unit}造价 {value}"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("noSuchSpec"), std::string::npos) << err;
    }
    {
        // `format=none` 不能再带 `{value}`（特性句无数值）。
        lw::Config cfg = lwtest::loadCfg();
        ASSERT_TRUE(set(cfg, "buff.UnitNoEnemyConquer.template", "none",
                        "{unit}无法征服敌方领地 {value}"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("none"), std::string::npos) << err;
    }
    {
        // 行内 `{value:spec}` 的 spec 同样被校验。
        lw::Config cfg = lwtest::loadCfg();
        ASSERT_TRUE(set(cfg, "buff.UnitCostMult.template", "", "{unit}造价 {value:noSuchSpec}"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("noSuchSpec"), std::string::npos) << err;
    }
    {
        // 行内 spec 合法：可覆盖行级默认。
        lw::Config cfg = lwtest::loadCfg();
        ASSERT_TRUE(set(cfg, "buff.UnitCostMult.template", "multPercent",
                        "{unit}造价 {value:multFactor}"));
        EXPECT_TRUE(cfg.validate(&err)) << err;
    }
    {
        // format 列只对 buff 有意义：tech 行写了只告警、不影响校验通过。
        lw::Config cfg = lwtest::loadCfg();
        ASSERT_TRUE(set(cfg, "tech.dense_defense.desc", "addPercent", "放弃征服敌方陆格以换取低价"));
        EXPECT_TRUE(cfg.validate(&err)) << err;
    }
}

TEST(Config, NewTilingCitySetsRoundTrip) {
    // 2026-08-16：city.tilings.<tilingName> 段（半正/Laves 形状表）JSON 往返无损。
    // 2026-08-26：ShapeCell 去 orient（运行时从不读取）；掩码序列化改 anchorBases 数组。
    lw::Config cfg = lw::Config::loadFromJson("{}");
    auto& set = cfg.city.sets[static_cast<size_t>(static_cast<int>(lw::TilingType::Arch3636))];
    set.levels = {2.25, 5.25, 8.25};
    set.shapes.resize(3);
    set.shapes[0].cells = {{0.0, 0.0}};
    set.shapes[1].cells = {{0.0, 0.0}, {1.5, 0.0}};
    set.shapes[2].cells = {{0.0, 0.0}, {1.5, 0.0}, {0.0, 1.5}};
    set.shapes[2].anchorBaseMask = (1u << 3) | (1u << 7);  // → anchorBases [3,7]

    const std::string json = cfg.toJson();
    ASSERT_NE(json.find("arch_3636"), std::string::npos);  // 新段已写入
    ASSERT_NE(json.find("anchorBases"), std::string::npos);  // 掩码以 anchorBases 数组序列化
    const lw::Config back = lw::Config::loadFromJson(json);
    const auto& backSet =
        back.city.sets[static_cast<size_t>(static_cast<int>(lw::TilingType::Arch3636))];
    ASSERT_EQ(backSet.levels.size(), 3u);
    EXPECT_NEAR(backSet.levels[0], 2.25, 1e-12);
    EXPECT_NEAR(backSet.levels[2], 8.25, 1e-12);
    ASSERT_EQ(backSet.shapes.size(), 3u);
    ASSERT_EQ(backSet.shapes[2].cells.size(), 3u);
    EXPECT_NEAR(backSet.shapes[2].cells[1].dx, 1.5, 1e-12);
    EXPECT_NEAR(backSet.shapes[2].cells[2].dy, 1.5, 1e-12);
    EXPECT_EQ(backSet.shapes[2].anchorBaseMask, (1u << 3) | (1u << 7));
}

TEST(Config, ShapeForHandlesNonContiguousVariants) {
    // T1：同级变体在 shapes 中非连续排列时，variantCount 与 shapeFor 必须一致。
    lw::Config::City::TilingSet set;
    set.levels = {1.0, 2.0};
    set.shapes.resize(3);
    set.shapes[0].cells = {{0.0, 0.0}};                    // level 1.0 variant 0
    set.shapes[1].cells = {{0.0, 0.0}, {1.0, 0.0}};        // level 2.0
    set.shapes[2].cells = {{0.0, 0.0}, {0.0, 1.0}};        // level 1.0 variant 1（被 level 2.0 隔开）
    set.shapeLevelIndex = {0, 1, 0};

    EXPECT_EQ(set.variantCount(1.0), 2);
    ASSERT_NE(set.shapeFor(1.0, 0), nullptr);
    EXPECT_EQ(set.shapeFor(1.0, 0)->cells.size(), 1u);
    ASSERT_NE(set.shapeFor(1.0, 1), nullptr);
    EXPECT_EQ(set.shapeFor(1.0, 1)->cells.size(), 2u);
    EXPECT_EQ(set.shapeFor(1.0, 2), nullptr);
    ASSERT_NE(set.shapeFor(2.0, 0), nullptr);
    EXPECT_EQ(set.shapeFor(2.0, 0)->cells.size(), 2u);
    EXPECT_EQ(set.shapeFor(2.0, 1), nullptr);
}

TEST(Config, CityShapesFileProvidesSquareHexTri) {
    // P1.2：square/hex/tri 形状表从 data/city_shapes.jsonc 加载，cells 为世界单位 U 偏移。
    const lw::Config cfg = lw::Config::loadFromJson("{}");
    ASSERT_EQ(cfg.city.setFor(lw::TilingType::Square).levels.size(), 5u);
    ASSERT_EQ(cfg.city.setFor(lw::TilingType::Square).shapes.size(), 5u);
    ASSERT_GE(cfg.city.setFor(lw::TilingType::Square).shapes[1].cells.size(), 2u);
    EXPECT_NEAR(cfg.city.setFor(lw::TilingType::Square).shapes[1].cells[1].dx, 0.0, 1e-12);
    EXPECT_NEAR(cfg.city.setFor(lw::TilingType::Square).shapes[1].cells[1].dy, 1.0, 1e-12);  // 1×2：第二格在下方

    ASSERT_EQ(cfg.city.setFor(lw::TilingType::Hex).levels.size(), 6u);
    ASSERT_GE(cfg.city.setFor(lw::TilingType::Hex).shapes.size(), 6u);
    ASSERT_GE(cfg.city.setFor(lw::TilingType::Hex).shapes[1].cells.size(), 3u);
    EXPECT_NEAR(cfg.city.setFor(lw::TilingType::Hex).shapes[1].cells[1].dx, -0.5372849659117709, 1e-12);
    EXPECT_NEAR(cfg.city.setFor(lw::TilingType::Hex).shapes[1].cells[1].dy, -0.9306048591020997, 1e-12);

    ASSERT_EQ(cfg.city.setFor(lw::TilingType::Tri).levels.size(), 5u);
    ASSERT_GE(cfg.city.setFor(lw::TilingType::Tri).shapes.size(), 5u);
    ASSERT_GE(cfg.city.setFor(lw::TilingType::Tri).shapes[1].cells.size(), 2u);
    EXPECT_NEAR(cfg.city.setFor(lw::TilingType::Tri).shapes[1].cells[1].dx, 0.0, 1e-12);
    EXPECT_NEAR(cfg.city.setFor(lw::TilingType::Tri).shapes[1].cells[1].dy, -0.8773826753016616, 1e-12);
}


// ---- CSV+JSONC 侧车（2026-09）----

TEST(Config, CsvSidecarMergesColumnsAndJsoncOverlay) {
    const std::filesystem::path dir = makeTempConfigDir("landwar_test_csv_units");
    ASSERT_TRUE(writeTextFile(dir / "config.jsonc", "{}"));
    ASSERT_TRUE(writeTextFile(dir / "units.csv",
                              "# units.csv\n"
                              "type,cost,speedMult,sizeMult,bounceMult,visualRadius\n"
                              "normal,111,1.0,1.0,1.0,12.0\n"
                              "laser,222,0.6,1.8,1.0,20.0\n"));
    // laser：jsonc 覆盖 CSV 的 cost，并补充独有字段；normal 只由 CSV 供数。
    ASSERT_TRUE(writeTextFile(dir / "units.jsonc",
                              "{ \"units\": [ { \"type\": \"laser\", \"cost\": 333, "
                              "\"riverCrossMult\": 9, \"mountainEnterMult\": 2 } ] }"));
    const lw::Config cfg = lw::Config::loadFromFile((dir / "config.jsonc").string());
    std::filesystem::remove_all(dir);

    const int normal = static_cast<int>(lw::ArmyType::normal);
    const int laser = static_cast<int>(lw::ArmyType::laser);
    const int vanguard = static_cast<int>(lw::ArmyType::vanguard);
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(normal)].cost, 111.0);   // 纯 CSV 列
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(normal)].speedMult, 1.0);
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(laser)].cost, 333.0);    // jsonc 覆盖优先
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(laser)].speedMult, 0.6); // 其余仍来自 CSV
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(laser)].mountainEnterMult, 2.0);
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(laser)].riverCrossMult, 9.0);  // jsonc 补充独有字段
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(vanguard)].cost, 3.97);  // CSV 未列出 → 内置默认
}

TEST(Config, EmptyJsoncSidecarStillKeepsCsv) {
    // "即使 jsonc 被搬空也保留"：空对象 jsonc 不阻断 CSV 供数。
    const std::filesystem::path dir = makeTempConfigDir("landwar_test_csv_empty_jsonc");
    ASSERT_TRUE(writeTextFile(dir / "config.jsonc", "{}"));
    ASSERT_TRUE(writeTextFile(dir / "units.csv",
                              "type,cost,speedMult,sizeMult,bounceMult,visualRadius\n"
                              "normal,42,1.0,1.0,1.0,12.0\n"));
    ASSERT_TRUE(writeTextFile(dir / "units.jsonc", "{ }  // 被搬空，仅作占位\n"));
    const lw::Config cfg = lw::Config::loadFromFile((dir / "config.jsonc").string());
    std::filesystem::remove_all(dir);
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(static_cast<int>(lw::ArmyType::normal))].cost,
                     42.0);
}

TEST(Config, UnitFragmentWithoutCsvUsesJsoncOnly) {
    // 旧式自定义配置（无 CSV）：该段由 jsonc 独占，保持向后兼容。
    const std::filesystem::path dir = makeTempConfigDir("landwar_test_csv_missing");
    ASSERT_TRUE(writeTextFile(dir / "config.jsonc", "{}"));
    ASSERT_TRUE(writeTextFile(dir / "units.jsonc",
                              "{ \"units\": [ { \"type\": \"normal\", \"cost\": 7, "
                              "\"speedMult\": 1.0, \"sizeMult\": 1.0, \"bounceMult\": 1.0, "
                              "\"visualRadius\": 12.0 } ] }"));
    const lw::Config cfg = lw::Config::loadFromFile((dir / "config.jsonc").string());
    std::filesystem::remove_all(dir);
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(static_cast<int>(lw::ArmyType::normal))].cost,
                     7.0);
    EXPECT_DOUBLE_EQ(cfg.units[static_cast<size_t>(static_cast<int>(lw::ArmyType::vanguard))].cost,
                     3.97);  // 未覆盖 → 内置默认
}

TEST(Config, ValidateFileRequiresCsvSidecar) {
    const std::filesystem::path dir = makeTempConfigDir("landwar_test_csv_validate");
    ASSERT_TRUE(writeTextFile(dir / "config.jsonc", "{}"));
    ASSERT_TRUE(writeTextFile(dir / "units.jsonc", "{ }"));
    std::string error;
    EXPECT_FALSE(lw::Config::validateFile((dir / "config.jsonc").string(), &error));
    EXPECT_NE(error.find("units.csv"), std::string::npos) << error;
    std::filesystem::remove_all(dir);
}

// §7 CSV 引号：长文案含 ASCII 逗号 / 双引号 / 换行时必须用双引号包裹（`""` 转义双引号），
// 否则会被拆列/截断；未加引号的逗号行按"列数不符"丢弃（不是静默截断）。
// 规则权威见 .docs/配置说明.md「CSV 格式」。
TEST(Config, TextsCsvQuotingPreservesCommaQuoteAndNewline) {
    const std::filesystem::path dir = makeTempConfigDir("landwar_test_texts_csv_quoting");
    ASSERT_TRUE(writeTextFile(dir / "config.jsonc", "{}"));
    // 裁空科技表，这份最小配置就只需 8 个兵种显示名即可通过校验。
    ASSERT_TRUE(writeTextFile(dir / "techs.jsonc", "{ \"tech\": { } }"));
    ASSERT_TRUE(writeTextFile(dir / "texts.jsonc", "{ }"));
    const std::string csv =
        std::string("\xEF\xBB\xBF") +  // BOM 顺带覆盖
        "# texts.csv\n"
        "key,category,tag,format,text\n"
        "unit.normal.displayName,unit,displayName,,\"普通兵,甲\"\n"       // 含逗号
        "unit.vanguard.displayName,unit,displayName,,\"先锋\"\"A\"\"兵\"\n"  // 含双引号（"" 转义）
        "unit.pioneer.displayName,unit,displayName,,\"开拓兵\n第二行\"\n"     // 含换行
        "unit.laser.displayName,unit,displayName,,激光兵\n"
        "unit.bomb.displayName,unit,displayName,,爆炸兵\n"
        "unit.mine.displayName,unit,displayName,,地雷兵\n"
        "unit.pistol.displayName,unit,displayName,,手枪兵\n"
        "unit.shotgun.displayName,unit,displayName,,霰弹兵\n"
        "ui.tip.text,ui,text,,未加引号的逗号,会被丢弃\n";  // 6 列 → 整行丢弃并告警
    ASSERT_TRUE(writeTextFile(dir / "texts.csv", csv));
    const lw::Config cfg = lw::Config::loadFromFile((dir / "config.jsonc").string());
    std::filesystem::remove_all(dir);

    EXPECT_EQ(cfg.unitDisplayName(static_cast<int>(lw::ArmyType::normal)), "普通兵,甲");
    EXPECT_EQ(cfg.unitDisplayName(static_cast<int>(lw::ArmyType::vanguard)), "先锋\"A\"兵");
    EXPECT_EQ(cfg.unitDisplayName(static_cast<int>(lw::ArmyType::pioneer)), "开拓兵\n第二行");
    EXPECT_EQ(cfg.unitDisplayName(static_cast<int>(lw::ArmyType::shotgun)), "霰弹兵");
    // 未引号的多列行被丢弃：不会被截成 "未加引号的逗号" 悄悄生效。
    EXPECT_EQ(cfg.text("ui.tip.text"), nullptr);
}

TEST(Config, FactionCsvParsesBomCommentsAndQuotedFields) {
    const std::filesystem::path dir = makeTempConfigDir("landwar_test_csv_factions");
    ASSERT_TRUE(writeTextFile(dir / "config.jsonc", "{}"));
    // UTF-8 BOM + 整行 '#' 注释 + 带逗号/双引号的引号字段 + '|' 分隔的多值列。
    const std::string csv = std::string("\xEF\xBB\xBF") + "# comment line, ignored\n"
                            "id,name,description,nameColors,colorR,colorG,colorB,"
                            "secondaryR,secondaryG,secondaryB\n"
                            "0,中立,\"a,b\",primary,96,96,96,191,191,191\n"
                            "1,红,\"带\"\"引号\",primary|secondary,1,2,3,4,5,6\n";
    ASSERT_TRUE(writeTextFile(dir / "factions.csv", csv));
    ASSERT_TRUE(writeTextFile(dir / "factions.jsonc", "{ }"));
    const lw::Config cfg = lw::Config::loadFromFile((dir / "config.jsonc").string());
    std::filesystem::remove_all(dir);

    EXPECT_EQ(cfg.factions[0].description, "a,b");
    EXPECT_EQ(cfg.factions[1].description, "带\"引号");
    EXPECT_EQ(cfg.factions[1].nameColors, (std::vector<std::string>{"primary", "secondary"}));
    EXPECT_EQ(cfg.factions[1].color, (std::array<int, 3>{1, 2, 3}));
    EXPECT_EQ(cfg.factions[1].secondary, (std::array<int, 3>{4, 5, 6}));
    EXPECT_EQ(cfg.factions[0].color, (std::array<int, 3>{96, 96, 96}));
}


TEST(Config, SeaWavePacketKeysRoundTripAndValidate) {
    const auto cfg = lw::Config::loadFromJson(R"({"render":{"sea":{
        "lengthMinU":2.5,"lengthMaxU":7.0,"gapU":2.0,"rowJitterU":0.3,
        "endFadeU":0.6,"opacityMin":0.2,"opacityMax":0.7
    }}})");
    const auto roundTrip = lw::Config::loadFromJson(cfg.toJson());
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.lengthMinU, 2.5);
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.lengthMaxU, 7.0);
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.gapU, 2.0);
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.rowJitterU, 0.3);
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.endFadeU, 0.6);
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.opacityMin, 0.2);
    EXPECT_DOUBLE_EQ(roundTrip.render.sea.opacityMax, 0.7);

    const auto defaults = lwtest::loadCfg();
    std::string error;
    ASSERT_TRUE(defaults.validate(&error)) << error;
    const auto invalid = [&](double lw::Config::Render::Sea::* member, double value) {
        auto bad = defaults;
        bad.render.sea.*member = value;
        EXPECT_FALSE(bad.validate(&error));
        EXPECT_NE(error.find("render.sea"), std::string::npos) << error;
    };
    using Sea = lw::Config::Render::Sea;
    invalid(&Sea::lengthMinU, 0.0);
    invalid(&Sea::lengthMaxU, defaults.render.sea.lengthMinU - 0.1);
    invalid(&Sea::gapU, -0.1);
    invalid(&Sea::rowJitterU, -0.1);
    invalid(&Sea::endFadeU, 0.0);
    invalid(&Sea::opacityMin, -0.1);
    invalid(&Sea::opacityMax, 1.1);
    invalid(&Sea::opacityMin, defaults.render.sea.opacityMax + 0.01);
    invalid(&Sea::lengthMinU, std::numeric_limits<double>::infinity());
    invalid(&Sea::opacityMax, std::numeric_limits<double>::quiet_NaN());
}

}  // namespace
