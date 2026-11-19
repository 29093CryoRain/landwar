// test_tech.cpp — 科技系统（开发计划 P8，思路"科技细节"）单测。
// 覆盖：tech 配置往返、科技点累积（城市等级 / 观星台）、阈值触发（AI 随机科研 / 玩家待选）、
// applyTech（升级替换 buff / mods / 偏好加成 / 行军重缩放）、choosePlayerTech（应用/跳过/防御）、
// 效果读取点（节流/经济振兴/大爆炸/高速射击/弹幕）、快照往返 + 旧档向前兼容、AI 科研确定性。
#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <entt/entt.hpp>
#include <nlohmann/json.hpp>

#include "core/Simulation.h"
#include "core/TextFormat.h"
#include "replay/Snapshot.h"
#include "sim/Buff.h"
#include "sim/ConquestRules.h"
#include "sim/systems/SpawnSystem.h"
#include "sim/systems/TechSystem.h"
#include "sim/systems/UnitActionSystem.h"
#include "world/Faction.h"
#include "world/Map.h"
#include "TestUtil.h"

namespace {

using namespace lw;

// 精简测试用科技表（覆盖要测的类型）：0 节流·普通 / 1 行军·先锋 / 2 大爆炸 /
// 3 经济振兴 / 4 观星台 / 5 高速射击 / 6 弹幕。阈值/速率调小便于测试。
Config techCfg() {
    Config cfg = lwtest::loadCfg();  // 基础（势力/兵种/经济/地图）
    cfg.tech.techs.clear();
    cfg.tech.thresholdBase = 100.0;
    cfg.tech.thresholdStep = 100.0;
    cfg.tech.pointsPerCityLevel = 1.0;
    cfg.tech.preferencePerLevel = 0.5;
    cfg.tech.playerCandidateCount = 3;
    const auto L = [](BuffType t, int param, double mag) {
        Config::Tech::Level lv;
        lv.type = t;
        lv.param = param;
        lv.magnitude = mag;
        return lv;
    };
    // levels 是"数组的数组"（一级 = 一组效果）；本测试表每级只放一条。
    const auto ONE = [](Config::Tech::Level lv) {
        return std::vector<Config::Tech::Level>{std::move(lv)};
    };
    auto& tn = cfg.tech.techs.emplace_back();
    tn.id = "throttle_normal"; tn.name = "节流·普通";
    tn.levels = {ONE(L(BuffType::UnitCostMult, static_cast<int>(ArmyType::normal), 0.90)),
                 ONE(L(BuffType::UnitCostMult, static_cast<int>(ArmyType::normal), 0.82))};
    tn.preferenceUnits = {static_cast<int>(ArmyType::normal)};

    auto& mv = cfg.tech.techs.emplace_back();
    mv.id = "march_vanguard"; mv.name = "行军·先锋";
    mv.levels = {ONE(L(BuffType::UnitSpeedAdd, static_cast<int>(ArmyType::vanguard), 0.20)),
                 ONE(L(BuffType::UnitSpeedAdd, static_cast<int>(ArmyType::vanguard), 0.40))};
    mv.preferenceUnits = {static_cast<int>(ArmyType::vanguard)};

    auto& bb = cfg.tech.techs.emplace_back();
    bb.id = "big_bang"; bb.name = "大爆炸";
    bb.levels = {ONE(L(BuffType::ExplosionRadiusAdd, -1, 0.30))};
    bb.preferenceUnits = {static_cast<int>(ArmyType::bomb), static_cast<int>(ArmyType::mine)};

    auto& eb = cfg.tech.techs.emplace_back();
    eb.id = "economy_boost"; eb.name = "经济振兴";
    eb.levels = {ONE(L(BuffType::EconomyGainAdd, -1, 0.10))};

    auto& ob = cfg.tech.techs.emplace_back();
    ob.id = "observatory"; ob.name = "观星台";
    ob.levels = {ONE(L(BuffType::TechGainAdd, -1, 0.10))};

    auto& rf = cfg.tech.techs.emplace_back();
    rf.id = "rapid_fire"; rf.name = "高速射击";
    rf.levels = {ONE(L(BuffType::UnitActionRateAdd, static_cast<int>(ArmyType::pistol), 0.30))};
    rf.preferenceUnits = {static_cast<int>(ArmyType::pistol)};

    auto& bg = cfg.tech.techs.emplace_back();
    bg.id = "barrage"; bg.name = "弹幕";
    bg.levels = {ONE(L(BuffType::ProjectileCountExtra, static_cast<int>(ArmyType::shotgun), 2.0))};
    bg.preferenceUnits = {static_cast<int>(ArmyType::shotgun)};
    // 文本表与科技表必须一致：validate 会做 §4 双向校验，本表裁掉了未定义的科技，
    // 就要把对应的 `tech.<id>.desc/detail` 一并裁掉（否则就是孤儿文案）。buff/unit 保留
    // （效果模板与兵种显示名仍被这些科技用到）。
    cfg.texts.erase(
        std::remove_if(cfg.texts.begin(), cfg.texts.end(),
                       [&cfg](const Config::TextEntry& entry) {
                           if (entry.category != "tech") return false;
                           const size_t dot = entry.key.find('.');
                           const size_t last = entry.key.rfind('.');
                           if (dot == std::string::npos || last == dot) return true;
                           const std::string id = entry.key.substr(dot + 1, last - dot - 1);
                           return std::none_of(cfg.tech.techs.begin(), cfg.tech.techs.end(),
                                               [&id](const Config::Tech::TechDef& def) {
                                                   return def.id == id;
                                               });
                       }),
        cfg.texts.end());
    return cfg;
}

// 注册一座归 fid 所有的城市（tech 累积用）。
int addOwnedCity(Simulation& sim, int fid, int level, int bx, int by) {
    const int cid = sim.map().addCity(level, lwtest::cellIndex(sim.map(), bx, by));
    sim.map().city(cid).ownerId = fid;
    return cid;
}

// ---- 配置往返 / 数值文案 ----

TEST(Tech, ConfigRoundTrip) {
    const Config cfg = techCfg();
    const Config back = Config::loadFromJson(cfg.toJson());
    ASSERT_EQ(back.tech.techs.size(), cfg.tech.techs.size());
    EXPECT_DOUBLE_EQ(back.tech.thresholdBase, 100.0);
    EXPECT_DOUBLE_EQ(back.tech.pointsPerCityLevel, 1.0);
    EXPECT_EQ(back.tech.techIndex("throttle_normal"), 0);
    EXPECT_EQ(back.tech.techs[0].levels.size(), 2u);
    EXPECT_EQ(back.tech.techs[0].levels[0].size(), 1u);  // 一级 = 一组效果
    EXPECT_EQ(back.tech.techs[0].levels[0][0].type, BuffType::UnitCostMult);
    EXPECT_EQ(back.tech.techs[0].levels[0][0].param, static_cast<int>(ArmyType::normal));
    EXPECT_DOUBLE_EQ(back.tech.techs[0].levels[0][0].magnitude, 0.90);
    EXPECT_EQ(back.tech.techs[2].preferenceUnits.size(), 2u);  // 大爆炸：炸弹+地雷
    EXPECT_EQ(back.tech.techs[3].preferenceUnits.size(), 0u);  // 经济振兴：全局
}

// 迁移对照：这些期望值是**改造前** buffValueText 的输出，锁定"格式原语化没有改显示"。
// 新增 BuffType 时按 defaultFormatSpec 的兜底原语补一行。
TEST(Tech, BuffValueText) {
    EXPECT_EQ(buffValueText(BuffType::UnitCostMult, 0.90), "-10%");
    EXPECT_EQ(buffValueText(BuffType::UnitCostMult, 0.82), "-18%");
    EXPECT_EQ(buffValueText(BuffType::UnitCostMult, 1.5), "+50%");   // 乘算 >1 也要带 +
    EXPECT_EQ(buffValueText(BuffType::UnitSpeedAdd, 0.20), "+20%");
    EXPECT_EQ(buffValueText(BuffType::UnitSpeedAdd, -0.30), "-30%");
    EXPECT_EQ(buffValueText(BuffType::ProjectileCountExtra, 2.0), "+2");
    EXPECT_EQ(buffValueText(BuffType::LaserExtraBeams, 1.0), "+1");
    EXPECT_EQ(buffValueText(BuffType::UnitNoEnemyConquer, 1.0), "");  // 特性：无数值
    // 兜底原语映射（数据未给 format 列时用它）。
    EXPECT_EQ(defaultFormatSpec(BuffType::UnitCostMult), "multPercent");
    EXPECT_EQ(defaultFormatSpec(BuffType::UnitSpeedAdd), "addPercent");
    EXPECT_EQ(defaultFormatSpec(BuffType::ProjectileCountExtra), "signedInt");
    EXPECT_EQ(defaultFormatSpec(BuffType::UnitNoEnemyConquer), "none");
}

// §3 数值格式原语（core/TextFormat.h）：每个原语的输出口径，含 seconds 的 tickRate 换算。
TEST(Tech, FormatPrimitives) {
    const Config cfg = lwtest::loadCfg();
    EXPECT_TRUE(formatSpecKnown("addPercent"));
    EXPECT_TRUE(formatSpecKnown("none"));
    EXPECT_FALSE(formatSpecKnown("noSuchSpec"));

    EXPECT_EQ(formatValue("addPercent", 0.2, cfg), "+20%");
    EXPECT_EQ(formatValue("addPercent", -0.05, cfg), "-5%");
    EXPECT_EQ(formatValue("addPercent", 0.0, cfg), "+0%");
    EXPECT_EQ(formatValue("multPercent", 0.82, cfg), "-18%");
    EXPECT_EQ(formatValue("multPercent", 1.5, cfg), "+50%");
    EXPECT_EQ(formatValue("multFactor", 1.5, cfg), "×1.5");
    EXPECT_EQ(formatValue("multFactor", 2.0, cfg), "×2");
    EXPECT_EQ(formatValue("int", 6.0, cfg), "6");
    EXPECT_EQ(formatValue("int", -3.4, cfg), "-3");
    EXPECT_EQ(formatValue("signedInt", 2.0, cfg), "+2");
    EXPECT_EQ(formatValue("signedInt", 2.6, cfg), "+3");  // 取最近整数
    EXPECT_EQ(formatValue("times", 2.0, cfg), "2 次");
    EXPECT_EQ(formatValue("raw", 0.82, cfg), "0.82");
    EXPECT_EQ(formatValue("none", 123.0, cfg), "");
    // seconds：数值是 tick 数，按 tickRate 换算（配置 60 tick/s）。
    EXPECT_EQ(formatValue("seconds", 180.0, cfg), "3 秒");
    const double rate = cfg.sim.tickRate;
    EXPECT_EQ(formatValue("seconds", rate * 2.5, cfg), "2.5 秒");
    EXPECT_EQ(formatValue("seconds", 0.0, cfg), "0 秒");
    // 未知原语兜底为原样数值（配置在加载期已被校验拒绝）。
    EXPECT_EQ(formatValue("noSuchSpec", 1.25, cfg), "1.25");
}

// §3 模板渲染：spec 优先级 行内 `{value:spec}` > 行的 format 列 > BuffKind 兜底。
TEST(Tech, BuffTextUsesRowFormatAndInlineOverride) {
    Config cfg;  // 默认构造：只测渲染；8 个兵种名给全，末尾再验证 toJson 往返
    const std::pair<const char*, const char*> kUnits[] = {
        {"normal", "普通兵"}, {"vanguard", "先锋兵"}, {"pioneer", "开拓兵"}, {"laser", "激光兵"},
        {"bomb", "爆炸兵"},   {"mine", "地雷兵"},     {"pistol", "手枪兵"},  {"shotgun", "霰弹兵"}};
    for (const auto& [type, display] : kUnits)
        cfg.texts.push_back(
            {"unit." + std::string(type) + ".displayName", "unit", "displayName", "", "", display});
    // 行级 format：{value} 用 multFactor。
    cfg.texts.push_back(
        {"buff.UnitSpeedAdd.template", "buff", "template", "", "multFactor", "{unit}速度 {value}"});
    // 行级 format 被行内覆盖：m=0.5 时 multPercent="-50%"、addPercent="+50%"。
    cfg.texts.push_back({"buff.UnitCostMult.template", "buff", "template", "", "multPercent",
                         "{unit}造价 {value:addPercent}"});
    // 无 format：按 BuffKind 兜底（EconomyGainAdd = 加算 → addPercent）。
    cfg.texts.push_back(
        {"buff.EconomyGainAdd.template", "buff", "template", "", "", "经济获取 {value}"});
    // 一行里两处 {value}：各自独立解析。
    cfg.texts.push_back({"buff.LaserLengthAdd.template", "buff", "template", "", "addPercent",
                         "激光长度 {value}（旧 {value:multFactor}）"});

    const int normal = static_cast<int>(ArmyType::normal);
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::UnitSpeedAdd, normal, 1.5}), "普通兵速度 ×1.5");
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::UnitCostMult, normal, 0.5}), "普通兵造价 +50%");
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::EconomyGainAdd, -1, 0.30}), "经济获取 +30%");
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::LaserLengthAdd, -1, 0.5}), "激光长度 +50%（旧 ×0.5）");
    // 文本表缺省 → 纯数值文案（旧行为）。
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::TechGainAdd, -1, 0.25}), "+25%");

    // format 列随 toJson/loadFromJson 往返（存档内文案表完整）。
    const Config back = Config::loadFromJson(cfg.toJson());
    ASSERT_NE(back.textEntry("buff.UnitSpeedAdd.template"), nullptr);
    EXPECT_EQ(back.textEntry("buff.UnitSpeedAdd.template")->format, "multFactor");
    EXPECT_EQ(buffText(back, BuffDef{BuffType::UnitSpeedAdd, normal, 1.5}), "普通兵速度 ×1.5");
}

// 真实数据：每个 buff 模板行的 format 列（若给）都必须是已知原语，且渲染结果与旧口径一致。
TEST(Tech, RealTextTableFormatsRenderIdentically) {
    const Config cfg = lwtest::loadCfg();
    for (const auto& entry : cfg.texts) {
        if (entry.category != "buff") continue;
        EXPECT_TRUE(entry.format.empty() || formatSpecKnown(entry.format)) << entry.key;
        const std::string name = entry.key.substr(5, entry.key.size() - 5 - 9);
        BuffType type;
        ASSERT_TRUE(buffTypeFromName(name, type)) << name;
        const std::string rendered = buffText(cfg, BuffDef{type, -1, 0.5});
        EXPECT_EQ(rendered.find("{value"), std::string::npos)
            << entry.key << " 渲染后仍残留占位符：" << rendered;
    }
}

// 锁定真实 data/config.jsonc 的首批科技表（思路"开发时第一批做的科技"）。
// 22 个：节流×8 + 行军×6（**取消手枪/霰弹**，用户定夺 2026-08-08）+ 大爆炸/稳定激光/延长激光/
// 高速射击/弹幕/经济振兴/观星台 + 密集防御（本批新做）。
TEST(Tech, RealConfigHasFirstBatchTechs) {
    const Config cfg = lwtest::loadCfg();
    ASSERT_EQ(cfg.tech.techs.size(), 22u);
    EXPECT_NE(cfg.tech.techIndex("throttle_normal"), -1);
    EXPECT_NE(cfg.tech.techIndex("march_normal"), -1);
    EXPECT_NE(cfg.tech.techIndex("march_mine"), -1);
    EXPECT_EQ(cfg.tech.techIndex("march_pistol"), -1);   // 已取消
    EXPECT_EQ(cfg.tech.techIndex("march_shotgun"), -1);  // 已取消
    EXPECT_NE(cfg.tech.techIndex("big_bang"), -1);
    EXPECT_NE(cfg.tech.techIndex("stable_laser"), -1);
    EXPECT_NE(cfg.tech.techIndex("extend_laser"), -1);
    EXPECT_NE(cfg.tech.techIndex("rapid_fire"), -1);
    EXPECT_NE(cfg.tech.techIndex("barrage"), -1);
    EXPECT_NE(cfg.tech.techIndex("economy_boost"), -1);
    EXPECT_NE(cfg.tech.techIndex("observatory"), -1);
    EXPECT_NE(cfg.tech.techIndex("dense_defense"), -1);
    // 普通兵节流 4 级（四级 -30%），其余兵种 3 级。
    EXPECT_EQ(cfg.tech.techs[cfg.tech.techIndex("throttle_normal")].levels.size(), 4u);
    EXPECT_EQ(cfg.tech.techs[cfg.tech.techIndex("throttle_vanguard")].levels.size(), 3u);
    EXPECT_EQ(cfg.tech.techs[cfg.tech.techIndex("march_normal")].levels.size(), 4u);
    // 密集防御一级两条效果：造价 ×0.5 + 禁征服敌方陆（普通兵）。
    const auto& dd = cfg.tech.techs[cfg.tech.techIndex("dense_defense")];
    ASSERT_EQ(dd.levels.size(), 1u);
    ASSERT_EQ(dd.levels[0].size(), 2u);
    EXPECT_EQ(dd.levels[0][0].type, BuffType::UnitCostMult);
    EXPECT_DOUBLE_EQ(dd.levels[0][0].magnitude, 0.5);
    EXPECT_EQ(dd.levels[0][1].type, BuffType::UnitNoEnemyConquer);
    EXPECT_EQ(dd.levels[0][1].param, static_cast<int>(ArmyType::normal));
    // 大爆炸偏好同时含地雷与炸弹；每个科技都有 texts 提供的短描述（validate 强约束）。
    EXPECT_EQ(cfg.tech.techs[cfg.tech.techIndex("big_bang")].preferenceUnits.size(), 2u);
    for (const auto& t : cfg.tech.techs) {
        EXPECT_FALSE(cfg.techDesc(t.id).empty()) << t.id;
        EXPECT_FALSE(cfg.techDetail(t.id).empty()) << t.id;
    }
}

// 统一文本表（data/texts.csv）：科技 desc/detail 按 id 取；buff 模板渲染 {value}/{unit}；
// 兵种显示名来自 texts；loadFromJson(toJson) 往返保留文本（存档恢复科技文案）。
TEST(Tech, TextsTableDrivesDescriptionsAndBuffTemplates) {
    const Config cfg = lwtest::loadCfg();
    EXPECT_NE(cfg.text("tech.dense_defense.desc"), nullptr);
    EXPECT_NE(cfg.text("buff.UnitCostMult.template"), nullptr);

    const size_t normal = static_cast<size_t>(ArmyType::normal);
    const std::string normalName = cfg.unitDisplayName(static_cast<int>(normal));
    EXPECT_FALSE(normalName.empty());
    // 模板渲染：{unit} 换成兵种显示名、{value} 换成 buffValueText。
    const std::string cost = buffText(cfg, BuffDef{BuffType::UnitCostMult, static_cast<int>(normal), 0.5});
    EXPECT_NE(cost.find(normalName), std::string::npos);
    EXPECT_NE(cost.find("-50%"), std::string::npos);
    // param=-1（全兵种）时 {unit} 为空，只剩数值。
    const std::string radius = buffText(cfg, BuffDef{BuffType::ExplosionRadiusAdd, -1, 0.30});
    EXPECT_NE(radius.find("+30%"), std::string::npos);
    EXPECT_EQ(radius.find("兵"), std::string::npos);
    // 布尔特性无数值：文案完全由模板提供。
    EXPECT_EQ(buffValueText(BuffType::UnitNoEnemyConquer, 1.0), "");
    const std::string feature =
        buffText(cfg, BuffDef{BuffType::UnitNoEnemyConquer, static_cast<int>(normal), 1.0});
    EXPECT_NE(feature.find(normalName), std::string::npos);

    // 往返：文本表随 toJson 序列化，loadFromJson 后 desc/detail 仍可取得。
    const Config back = Config::loadFromJson(cfg.toJson());
    EXPECT_EQ(back.techDesc("dense_defense"), cfg.techDesc("dense_defense"));
    EXPECT_EQ(back.techDetail("dense_defense"), cfg.techDetail("dense_defense"));
    EXPECT_EQ(back.unitDisplayName(static_cast<int>(normal)), normalName);
}

// ---- 密集防御（本批科技）：机制 + 数值两条效果 ----

TEST(Tech, DenseDefenseDisablesEnemyConquestAndHalvesCost) {
    const Config cfg = lwtest::loadCfg();
    const int idx = cfg.tech.techIndex("dense_defense");
    ASSERT_GE(idx, 0);
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    Faction& f = sim.faction(1);
    const size_t normal = static_cast<size_t>(ArmyType::normal);
    EXPECT_FALSE(f.mods.noEnemyConquer[normal]);
    const double baseCost = f.armyCost[normal];
    const double basePref = f.unitPreference[normal];

    TechSystem::applyTech(sim, 1, idx);  // AI/玩家取得该科技

    EXPECT_TRUE(f.mods.noEnemyConquer[normal]);
    EXPECT_DOUBLE_EQ(f.mods.costMult[normal], 0.5);
    // 有效造价 = armyCost × costMult（ProductionAI 读取式）。
    EXPECT_DOUBLE_EQ(f.armyCost[normal] * f.mods.costMult[normal], baseCost * 0.5);
    // 非全兵种科技 → 默认 AI 偏好 +preferencePerLevel（D4）。
    EXPECT_DOUBLE_EQ(f.unitPreference[normal], basePref + cfg.tech.preferencePerLevel);

    // canConquerCell：敌方陆不可占、中立陆仍可占、其它兵种不受限、海恒不可占。
    const int enemy = lwtest::cellIndex(sim.map(), 0, 0);
    const int neutral = lwtest::cellIndex(sim.map(), 1, 0);
    const int sea = lwtest::cellIndex(sim.map(), 2, 0);
    sim.map().atIndex(enemy).terrain = lw::MapTerrain::Land;
    sim.map().atIndex(enemy).belongi = 2;
    sim.map().atIndex(neutral).terrain = lw::MapTerrain::Land;
    sim.map().atIndex(neutral).belongi = 0;
    sim.map().atIndex(sea).terrain = lw::MapTerrain::Sea;
    EXPECT_FALSE(
        canConquerCell(sim.map(), sim.factions(), 1, static_cast<int>(ArmyType::normal), enemy));
    EXPECT_TRUE(
        canConquerCell(sim.map(), sim.factions(), 1, static_cast<int>(ArmyType::normal), neutral));
    EXPECT_TRUE(canConquerCell(sim.map(), sim.factions(), 1,
                               static_cast<int>(ArmyType::vanguard), enemy));
    EXPECT_FALSE(
        canConquerCell(sim.map(), sim.factions(), 1, static_cast<int>(ArmyType::normal), sea));
    // 己方格不受限。
    const int own = lwtest::cellIndex(sim.map(), 3, 0);
    sim.map().atIndex(own).terrain = lw::MapTerrain::Land;
    sim.map().atIndex(own).belongi = 1;
    EXPECT_TRUE(
        canConquerCell(sim.map(), sim.factions(), 1, static_cast<int>(ArmyType::normal), own));
}

// ---- 科技点累积 ----

TEST(Tech, PointsAccumulateFromCities) {
    Config cfg = techCfg();
    cfg.tech.thresholdBase = 1000000.0;  // 不触发科研
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    const int c1 = addOwnedCity(sim, 1, 2, 10, 10);
    const int c2 = addOwnedCity(sim, 1, 4, 20, 20);
    f.cityIds = {c1, c2};
    f.cityCount = 2;
    f.tech.points = 0.0;
    TechSystem::update(sim);
    EXPECT_DOUBLE_EQ(f.tech.points, 6.0);  // 2 级 + 4 级 = 6 点 × 1.0
    EXPECT_DOUBLE_EQ(f.techRate, 6.0);
}

TEST(Tech, ObservatoryBoostsPoints) {
    Config cfg = techCfg();
    cfg.tech.thresholdBase = 1000000.0;
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    const int c1 = addOwnedCity(sim, 1, 2, 10, 10);
    f.cityIds = {c1};
    f.cityCount = 1;
    f.tech.points = 0.0;
    TechSystem::applyTech(sim, 1, 4);  // 观星台 → techGainMult 1.1
    TechSystem::update(sim);
    EXPECT_DOUBLE_EQ(f.tech.points, 2.2);  // 2 级城 × 1.0 × 1.1
    EXPECT_DOUBLE_EQ(f.techRate, 2.2);
}

// ---- 阈值触发：AI 科研 / 玩家待选 ----

TEST(Tech, AIResearchesOnThreshold) {
    Config cfg = techCfg();
    cfg.tech.techs.resize(1);  // 只留节流 → AI 必选它（确定性）
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.tech.points = 100.0;  // == 阈值 → 加一城累积 +1 越过
    const int c1 = addOwnedCity(sim, 1, 1, 10, 10);
    f.cityIds = {c1};
    f.cityCount = 1;
    TechSystem::update(sim);
    EXPECT_DOUBLE_EQ(f.tech.points, 0.0);     // 清空科技点
    EXPECT_DOUBLE_EQ(f.tech.threshold, 200.0);  // 阈值提升
    EXPECT_EQ(f.tech.levels[0], 1);
    EXPECT_EQ(f.techLevel(), 1);
    EXPECT_DOUBLE_EQ(f.mods.costMult[static_cast<size_t>(ArmyType::normal)], 0.90);
    const auto events = sim.takeEvents();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].kind, GameEventKind::TechAcquired);
    EXPECT_EQ(events[0].factionId, 1);
    EXPECT_EQ(events[0].data, 0);
}

TEST(Tech, AIResearchSkippedWhenAllMaxed) {
    Config cfg = techCfg();
    cfg.tech.techs.resize(1);
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.tech.levels[0] = 2;  // 节流已满级（maxLevel 2）
    f.tech.points = 100.0;
    const int c1 = addOwnedCity(sim, 1, 1, 10, 10);
    f.cityIds = {c1};
    f.cityCount = 1;
    TechSystem::update(sim);
    EXPECT_DOUBLE_EQ(f.tech.points, 0.0);       // 清点
    EXPECT_DOUBLE_EQ(f.tech.threshold, 200.0);  // 阈值提升（机会浪费）
    EXPECT_EQ(f.tech.levels[0], 2);             // 不升级
    EXPECT_TRUE(sim.takeEvents().empty());      // 无事件
}

TEST(Tech, PlayerPendingSamplesCandidates) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.aiId = 1;  // 玩家势力
    f.tech.points = 100.0;  // == 阈值 → 触发
    const int c1 = addOwnedCity(sim, 1, 1, 10, 10);
    f.cityIds = {c1};
    f.cityCount = 1;
    TechSystem::update(sim);
    EXPECT_TRUE(f.tech.researchPending);
    // 5 个可升级科技里抽 3 个（其余 -1 填充）。
    int valid = 0;
    for (int c : f.tech.candidates) if (c >= 0) ++valid;
    EXPECT_EQ(valid, 3);
    // 点/阈值未结算（选完在 choosePlayerTech 清 0 + 阈值提升）。触发前先累积 +1（本城 1 级）→ 101。
    EXPECT_DOUBLE_EQ(f.tech.points, 101.0);
    EXPECT_DOUBLE_EQ(f.tech.threshold, 100.0);
    EXPECT_EQ(f.techLevel(), 0);
}

TEST(Tech, PlayerCandidatesDeterministicSameSeed) {
    const auto run = [](std::uint32_t seed) {
        Config cfg = techCfg();
        Simulation sim(cfg, seed);
        EXPECT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
        auto& f = sim.faction(1);
        f.aiId = 1;
        f.tech.points = 100.0;
        const int c1 = addOwnedCity(sim, 1, 1, 10, 10);
        f.cityIds = {c1};
        f.cityCount = 1;
        TechSystem::update(sim);
        return f.tech.candidates;
    };
    const auto a = run(7);
    const auto b = run(7);
    EXPECT_EQ(a, b);
}

// ---- choosePlayerTech 结算 ----

TEST(Tech, ChoosePlayerTechApplies) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.aiId = 1;
    f.tech.researchPending = true;
    f.tech.candidates = {0, 1, 2};
    f.tech.points = 100.0;
    f.tech.threshold = 100.0;
    ASSERT_TRUE(sim.choosePlayerTech(1));  // 选行军·先锋
    EXPECT_FALSE(f.tech.researchPending);
    EXPECT_DOUBLE_EQ(f.tech.points, 0.0);
    EXPECT_DOUBLE_EQ(f.tech.threshold, 200.0);
    EXPECT_EQ(f.tech.levels[1], 1);
    EXPECT_DOUBLE_EQ(f.mods.speedMult[static_cast<size_t>(ArmyType::vanguard)], 1.20);
    const auto events = sim.takeEvents();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].kind, GameEventKind::TechAcquired);
    EXPECT_EQ(events[0].data, 1);
}

TEST(Tech, ChoosePlayerTechSkip) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.aiId = 1;
    f.tech.researchPending = true;
    f.tech.points = 100.0;
    f.tech.threshold = 100.0;
    ASSERT_TRUE(sim.choosePlayerTech(-1));  // 跳过
    EXPECT_FALSE(f.tech.researchPending);
    EXPECT_DOUBLE_EQ(f.tech.points, 0.0);
    // 2026-08 细节改进：跳过**不提升阈值**（下次升级所需科技点数不变）；等级也不变。
    EXPECT_DOUBLE_EQ(f.tech.threshold, 100.0);
    EXPECT_EQ(f.techLevel(), 0);
    EXPECT_TRUE(sim.takeEvents().empty());
}

TEST(Tech, ChoosePlayerTechRejectsInvalidCandidate) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.aiId = 1;
    f.tech.researchPending = true;
    f.tech.candidates = {0, 1, 2};
    EXPECT_FALSE(sim.choosePlayerTech(3));  // 不在候选 → 不结算
    EXPECT_TRUE(f.tech.researchPending);
}

// ---- applyTech：升级替换 / 偏好 / 行军重缩放 ----

TEST(Tech, UpgradeReplacesTechBuff) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    TechSystem::applyTech(sim, 1, 0);  // 节流 Lv1
    int count = 0;
    for (const auto& b : f.buffs) if (b.source == "tech:throttle_normal") ++count;
    EXPECT_EQ(count, 1);
    EXPECT_DOUBLE_EQ(f.mods.costMult[static_cast<size_t>(ArmyType::normal)], 0.90);
    TechSystem::applyTech(sim, 1, 0);  // 升级 Lv2 → 替换（仍 1 条，幅度 -18%）
    count = 0;
    for (const auto& b : f.buffs) if (b.source == "tech:throttle_normal") ++count;
    EXPECT_EQ(count, 1);
    EXPECT_DOUBLE_EQ(f.mods.costMult[static_cast<size_t>(ArmyType::normal)], 0.82);
    EXPECT_EQ(f.tech.levels[0], 2);
    EXPECT_EQ(f.techLevel(), 2);
}

TEST(Tech, PreferenceBonusOnApply) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    const double before = f.unitPreference[static_cast<size_t>(ArmyType::normal)];
    TechSystem::applyTech(sim, 1, 0);  // 节流（pref normal）
    EXPECT_DOUBLE_EQ(f.unitPreference[static_cast<size_t>(ArmyType::normal)], before + 0.5);
    EXPECT_DOUBLE_EQ(f.unitPreference[static_cast<size_t>(ArmyType::vanguard)], 1.0);  // 不变
}

TEST(Tech, MarchRescalesExistingArmies) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    const auto e = SpawnSystem::spawnArmy(sim, 5.0, 5.0, 1, ArmyType::vanguard);
    ASSERT_TRUE(e != entt::null);  // 注：不用 ASSERT_NE（gtest 宏对 entt::null 模板实例化失败）
    const double before = sim.registry().get<comp::Speed>(e).value;
    TechSystem::applyTech(sim, 1, 1);  // 行军·先锋 Lv1 ×1.2
    EXPECT_DOUBLE_EQ(sim.registry().get<comp::Speed>(e).value, before * 1.2);
    EXPECT_DOUBLE_EQ(sim.faction(1).mods.speedMult[static_cast<size_t>(ArmyType::vanguard)], 1.20);
}

TEST(Tech, MarchDoesNotRescaleProjectiles) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    // 用 sourceType=vanguard 构造子弹（人为），确认 Projectile 标志组件被跳过（不缩放）。
    const auto e = SpawnSystem::spawnProjectile(sim, 5.0, 5.0, 1, ArmyType::vanguard, 0.0, 0.5);
    const double before = sim.registry().get<comp::Speed>(e).value;
    TechSystem::applyTech(sim, 1, 1);  // 行军·先锋
    EXPECT_DOUBLE_EQ(sim.registry().get<comp::Speed>(e).value, before);
}

// ---- 效果读取点 ----

TEST(Tech, EconomyBoostAndBigBangMods) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    TechSystem::applyTech(sim, 1, 3);  // 经济振兴 → economyGainMult 1.1
    EXPECT_DOUBLE_EQ(sim.faction(1).mods.economyGainMult, 1.10);
    TechSystem::applyTech(sim, 1, 2);  // 大爆炸 → 通用爆炸效果半径增幅 1.3
    EXPECT_DOUBLE_EQ(sim.faction(1).mods.explosionRadiusAdd, 1.30);
}

TEST(Tech, RapidFireAndBarrageMods) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    TechSystem::applyTech(sim, 1, 5);  // 高速射击
    EXPECT_DOUBLE_EQ(
        sim.faction(1).mods.actionRateMult[static_cast<size_t>(ArmyType::pistol)], 1.30);
    TechSystem::applyTech(sim, 1, 6);  // 弹幕
    EXPECT_EQ(
        sim.faction(1).mods.projectileCountExtra[static_cast<size_t>(ArmyType::shotgun)], 2);
}

TEST(Tech, RapidFireFiresFaster) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    SpawnSystem::spawnArmy(sim, 5.0, 5.0, 1, ArmyType::pistol);
    // 周期取自武器 profile（不钉死 data）：射速 ×1.3 → 有效周期 = round(基础周期/1.3)。
    const int basePeriod =
        cfg.unitWeapon(static_cast<int>(ArmyType::pistol)).periodTicks;
    ASSERT_GT(basePeriod, 0);
    TechSystem::applyTech(sim, 1, 5);  // 高速射击
    // 跑"新周期 + 余量"次：加速后必已触发；未加速则要 basePeriod 次才触发。
    const int boosted = basePeriod * 10 / 13;  // ≈ round(base/1.3)，向下取整留判定余量
    for (int i = 0; i < boosted + 15; ++i) UnitActionSystem::update(sim);
    int projectiles = 0;
    for ([[maybe_unused]] auto e : sim.registry().view<comp::Projectile>()) ++projectiles;
    EXPECT_GE(projectiles, 1);
}

TEST(Tech, BarrageFiresMoreBullets) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    SpawnSystem::spawnArmy(sim, 5.0, 5.0, 1, ArmyType::shotgun);
    // 周期取自武器 profile（不钉死 data）：恰跑一个周期 → 只发生一次齐射（多跑会再齐射、
    // 首轮子弹还可能超时消亡，都不利于计数）。
    const int period = cfg.unitWeapon(static_cast<int>(ArmyType::shotgun)).periodTicks;
    ASSERT_GT(period, 0);
    TechSystem::applyTech(sim, 1, 6);  // 弹幕 +2 → 基础 3 发 + 2 = 5 发
    for (int i = 0; i < period; ++i) UnitActionSystem::update(sim);
    int projectiles = 0;
    for ([[maybe_unused]] auto e : sim.registry().view<comp::Projectile>()) ++projectiles;
    EXPECT_EQ(projectiles, 5);
}

// ---- 快照 ----

TEST(Tech, SnapshotRoundTripPreservesTechAndBuffs) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto& f = sim.faction(1);
    f.aiId = 1;
    f.tech.points = 50.0;
    f.tech.threshold = 100.0;
    TechSystem::applyTech(sim, 1, 0);  // 节流 Lv1
    f.tech.candidates = {0, 1, 2};
    const std::string json = Snapshot::serialize(sim);
    Simulation loaded;
    ASSERT_TRUE(Snapshot::deserialize(loaded, json));
    auto& lf = loaded.faction(1);
    EXPECT_DOUBLE_EQ(lf.tech.points, 50.0);
    EXPECT_DOUBLE_EQ(lf.tech.threshold, 100.0);
    EXPECT_EQ(lf.tech.levels[0], 1);
    EXPECT_EQ(lf.tech.candidates.size(), 3u);
    EXPECT_EQ(lf.tech.candidates[0], f.tech.candidates[0]);
    // 读档后 buffs 从 def + tech.levels 重建 → mods 恢复（节流生效）。
    EXPECT_DOUBLE_EQ(lf.mods.costMult[static_cast<size_t>(ArmyType::normal)], 0.90);
    EXPECT_EQ(lf.techLevel(), 1);
}

TEST(Tech, SnapshotWithoutTechIsRejected) {
    Config cfg = techCfg();
    Simulation sim(cfg, 42);
    ASSERT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
    auto json = nlohmann::json::parse(Snapshot::serialize(sim));
    json["config"].erase("tech");  // 模拟旧版存档（无 tech 配置）
    for (auto& fj : json["factions"]) fj.erase("tech");
    Simulation loaded;
    std::string err;
    EXPECT_FALSE(Snapshot::deserialize(loaded, json.dump(), &err));
    EXPECT_FALSE(err.empty());
}

// ---- 确定性：AI 科研同种子逐级一致 ----

TEST(Tech, AIResearchDeterministicSameSeed) {
    const auto run = [](std::uint32_t seed) {
        Config cfg = techCfg();
        cfg.tech.thresholdBase = 50.0;  // 快点触发（约 50 tick 一次）
        Simulation sim(cfg, seed);
        EXPECT_TRUE(sim.init(lwtest::optionsWithCampaignPlayer()));
        for (int i = 0; i < 200; ++i) sim.tick();
        return sim.faction(1).tech.levels;
    };
    EXPECT_EQ(run(9), run(9));
}

}  // namespace
