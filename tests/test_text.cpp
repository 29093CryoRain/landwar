// test_text.cpp — 文本渲染与文本表 scope/effects（文本系统扩展 §1/§2，2026-10）。
// 覆盖：模板占位符（{{}} 转义 / {name} / {value[:spec]} / {unit}）、惰性上下文（未引用不取值）、
// 缺失变量不静默、模板静态校验、级专用 → 通用的查找顺序、effects 整块覆盖，
// 以及加载期校验（scope 语法/域、括号配对）。
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Config.h"
#include "core/RichText.h"
#include "core/TextRender.h"
#include "sim/Buff.h"
#include "TestUtil.h"

namespace {

using namespace lw;

// 写一条文本表条目（测试便捷函数；TextEntry 字段顺序 key/category/tag/scope/format/text）。
Config::TextEntry entry(const char* key, const char* category, const char* tag, const char* scope,
                        const char* format, const char* text) {
    return Config::TextEntry{key, category, tag, scope, format, text};
}

// ---- §1 模板渲染 ----

TEST(Text, RenderTemplateSubstitutesEscapesAndReportsProblems) {
    const Config cfg = lwtest::loadCfg();  // 提供 sim.tickRate（seconds 原语用）
    TextVars vars;
    vars.lookup = [](std::string_view name) -> std::optional<std::string> {
        if (name == "cityCount") return std::string("7");
        return std::nullopt;
    };

    std::string error;
    EXPECT_EQ(renderTemplate("范围内 {cityCount} 座城市", vars, cfg, &error), "范围内 7 座城市");
    EXPECT_TRUE(error.empty()) << error;

    // {{ }} 转义成字面花括号；单独的 } 按字面处理。
    error.clear();
    EXPECT_EQ(renderTemplate("{{value}} = {cityCount}, 右括号 }", vars, cfg, &error),
              "{value} = 7, 右括号 }");
    EXPECT_TRUE(error.empty()) << error;

    // 缺失变量：保留字面 + 报错（不静默吞掉）。
    error.clear();
    EXPECT_EQ(renderTemplate("半径 {radius}", vars, cfg, &error), "半径 {radius}");
    EXPECT_EQ(error, "missing text variable 'radius'");

    // 未闭合 / 空占位符。
    error.clear();
    EXPECT_EQ(renderTemplate("造价 {value", vars, cfg, &error), "造价 {value");
    EXPECT_EQ(error, "unclosed '{' in template");
    error.clear();
    EXPECT_EQ(renderTemplate("空空 {} 如也", vars, cfg, &error), "空空 {} 如也");
    EXPECT_EQ(error, "empty placeholder '{}' in template");
}

// 惰性：模板里没出现的名字，lookup 一次都不该被调用（"数一遍首都范围内的城市"这类取值很贵）。
TEST(Text, RenderTemplateOnlyAsksForReferencedVariables) {
    const Config cfg = lwtest::loadCfg();
    std::vector<std::string> asked;
    TextVars vars;
    vars.lookup = [&asked](std::string_view name) -> std::optional<std::string> {
        asked.emplace_back(name);
        return std::string("V");
    };

    EXPECT_EQ(renderTemplate("没有任何占位符", vars, cfg), "没有任何占位符");
    EXPECT_TRUE(asked.empty());

    EXPECT_EQ(renderTemplate("{cityCount}", vars, cfg), "V");
    ASSERT_EQ(asked.size(), 1u);
    EXPECT_EQ(asked[0], "cityCount");

    asked.clear();
    EXPECT_EQ(renderTemplate("{cityCount}/{radius}/{cityCount}", vars, cfg), "V/V/V");
    ASSERT_EQ(asked.size(), 3u);  // 每次出现都问一次；未出现的名字从不问
    EXPECT_EQ(asked[1], "radius");
}

TEST(Text, TemplateValidChecksBracesAndInlineSpecs) {
    std::string error;
    EXPECT_TRUE(templateValid("普通兵的产兵造价降低", &error));
    EXPECT_TRUE(templateValid("{unit}造价 {value}", &error));
    EXPECT_TRUE(templateValid("{unit}造价 {value:multFactor}", &error));
    EXPECT_TRUE(templateValid("{{字面花括号}}", &error));

    EXPECT_FALSE(templateValid("{value", &error));
    EXPECT_NE(error.find("unclosed"), std::string::npos) << error;
    EXPECT_FALSE(templateValid("{}", &error));
    EXPECT_FALSE(templateValid("{value:noSuchSpec}", &error));
    EXPECT_NE(error.find("noSuchSpec"), std::string::npos) << error;
}

// {value} 的取值/格式：行级默认 spec、行内覆盖、调用方覆盖 value、没提供 value 时不静默。
TEST(Text, RenderTemplateValueFormatting) {
    const Config cfg = lwtest::loadCfg();
    TextVars vars;
    vars.hasValue = true;
    vars.value = 1.5;
    vars.formatSpec = "multPercent";

    std::string error;
    EXPECT_EQ(renderTemplate("{unit}造价 {value}", vars, cfg, &error), "造价 +50%");
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_EQ(renderTemplate("造价 {value:multFactor}", vars, cfg, &error), "造价 ×1.5");
    EXPECT_EQ(renderTemplate("造价 {value:addPercent}", vars, cfg, &error), "造价 +150%");

    // 调用方可以覆盖 value（与 unit 一致的覆盖入口）。
    TextVars overridden = vars;
    overridden.lookup = [](std::string_view name) -> std::optional<std::string> {
        return name == "value" ? std::optional<std::string>("外部给的数") : std::nullopt;
    };
    EXPECT_EQ(renderTemplate("造价 {value}", overridden, cfg), "造价 外部给的数");

    // 没提供 value：保留字面 + 报错。
    TextVars empty;
    error.clear();
    EXPECT_EQ(renderTemplate("造价 {value}", empty, cfg, &error), "造价 {value}");
    EXPECT_NE(error.find("no value"), std::string::npos) << error;
}

// {unit}：框架默认取 unitText；调用方 lookup 可覆盖；param=-1 走 unit.all.displayName。
TEST(Text, RenderTemplateUnitDefaultAndOverride) {
    const Config cfg = lwtest::loadCfg();
    TextVars vars;
    vars.unitText = "普通兵";
    vars.hasValue = true;
    vars.value = 0.5;
    EXPECT_EQ(renderTemplate("{unit}造价 {value:addPercent}", vars, cfg), "普通兵造价 +50%");

    TextVars overridden = vars;
    overridden.lookup = [](std::string_view name) -> std::optional<std::string> {
        return name == "unit" ? std::optional<std::string>("先锋兵与开拓兵") : std::nullopt;
    };
    EXPECT_EQ(renderTemplate("{unit}造价", overridden, cfg), "先锋兵与开拓兵造价");
}

TEST(Text, UnitAllDisplayNameFeedsUnitPlaceholderForAllUnits) {
    const Config cfg = lwtest::loadCfg();
    EXPECT_EQ(cfg.unitAllDisplayName(), "所有兵种");  // texts: unit.all.displayName
    // param=-1（全兵种）+ 带 {unit} 的模板 → 用 unit.all 的显示名（此前是空串）。
    const std::string all = buffText(cfg, BuffDef{BuffType::UnitCostMult, -1, 0.5});
    EXPECT_EQ(all, "所有兵种造价 -50%");
    // 具体兵种仍是兵种名。
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::UnitCostMult, static_cast<int>(ArmyType::normal), 0.5}),
              "普通兵造价 -50%");
}

TEST(Text, BuffTextAcceptsCallerVariables) {
    const Config cfg = lwtest::loadCfg();
    TextVars vars = buffTextVars(cfg, BuffDef{BuffType::UnitCostMult, -1, 0.5});
    vars.lookup = [](std::string_view name) -> std::optional<std::string> {
        return name == "value" ? std::optional<std::string>("打折价") : std::nullopt;
    };
    EXPECT_EQ(buffText(cfg, BuffDef{BuffType::UnitCostMult, -1, 0.5}, vars), "所有兵种造价 打折价");
}

// ---- §2 级专用文案与 effects 块覆盖 ----

TEST(Text, TechTextPrefersLevelSpecificThenGeneric) {
    Config cfg;
    cfg.texts.push_back(entry("tech.foo.desc", "tech", "desc", "", "", "通用短描述"));
    cfg.texts.push_back(entry("tech.foo.detail", "tech", "detail", "", "", "通用机制说明"));
    cfg.texts.push_back(entry("tech.foo.detail.2", "tech", "detail", "2", "", "二级机制说明"));
    cfg.texts.push_back(entry("tech.foo.detail.4", "tech", "detail", "4", "", "四级机制说明"));

    EXPECT_EQ(cfg.techDesc("foo", 0), "通用短描述");
    EXPECT_EQ(cfg.techDesc("foo", 3), "通用短描述");  // 没有 3 级专用 → 回退通用
    EXPECT_EQ(cfg.techDetail("foo", 1), "通用机制说明");
    EXPECT_EQ(cfg.techDetail("foo", 2), "二级机制说明");
    EXPECT_EQ(cfg.techDetail("foo", 4), "四级机制说明");
    EXPECT_EQ(cfg.techDetail("foo", 9), "通用机制说明");  // 越界级 → 回退通用
    EXPECT_EQ(cfg.techDetail("bar", 2), "");              // 未知科技 → 空串
}

TEST(Text, TechEffectsBlockOverridesAndRendersTemplate) {
    Config cfg;
    cfg.texts.push_back(entry("tech.foo.effects", "tech", "effects", "", "", "通用块：{cityCount} 座城市"));
    cfg.texts.push_back(entry("tech.foo.effects.3", "tech", "effects", "3", "", "三级块：{bonus}"));

    // 无 effects 块 → nullopt（调用方按 buff 自动生成效果行）。
    EXPECT_FALSE(cfg.techEffects("bar", 1, TextVars{}).has_value());

    // 级专用优先于通用；模板按上下文渲染。
    TextVars vars;
    vars.lookup = [](std::string_view name) -> std::optional<std::string> {
        if (name == "bonus") return std::string("经济 +40%");
        if (name == "cityCount") return std::string("7");
        return std::nullopt;
    };
    ASSERT_TRUE(cfg.techEffects("foo", 3, vars).has_value());
    EXPECT_EQ(*cfg.techEffects("foo", 3, vars), "三级块：经济 +40%");
    ASSERT_TRUE(cfg.techEffects("foo", 1, vars).has_value());
    EXPECT_EQ(*cfg.techEffects("foo", 1, vars), "通用块：7 座城市");
    // 没有变量提供者时：保留字面（不静默），但返回可用字符串。
    EXPECT_EQ(*cfg.techEffects("foo", 1, TextVars{}), "通用块：{cityCount} 座城市");
}

// ---- 加载期校验：scope 语法/域、模板括号 ----

TEST(Text, ValidateScopeGrammarAndDomain) {
    std::string err;
    {
        // 合法：4 段 key + scope 列一致，且在该科技级数内（普通兵节流 4 级）。
        Config cfg = lwtest::loadCfg();
        cfg.texts.push_back(entry("tech.throttle_normal.detail.1", "tech", "detail", "1", "",
                                  "一级机制说明"));
        EXPECT_TRUE(cfg.validate(&err)) << err;
    }
    {
        // key 4 段但 scope 列没写 → 不一致。
        Config cfg = lwtest::loadCfg();
        cfg.texts.push_back(entry("tech.throttle_normal.detail.1", "tech", "detail", "", "",
                                  "一级机制说明"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("scope"), std::string::npos) << err;
    }
    {
        // scope 列有值但 key 只有 3 段 → 不一致（用数据里没有的 key，避免先撞唯一性）。
        Config cfg = lwtest::loadCfg();
        cfg.texts.push_back(entry("tech.march_normal.effects", "tech", "effects", "1", "",
                                  "效果块"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("scope"), std::string::npos) << err;
    }
    {
        // 超出该科技级数（密集防御只有 1 级）。
        Config cfg = lwtest::loadCfg();
        cfg.texts.push_back(entry("tech.dense_defense.detail.2", "tech", "detail", "2", "",
                                  "二级机制说明"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("outside tech level range"), std::string::npos) << err;
    }
    {
        // 非数字 scope。
        Config cfg = lwtest::loadCfg();
        cfg.texts.push_back(entry("tech.throttle_normal.detail.x", "tech", "detail", "x", "",
                                  "机制说明"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("non-numeric scope"), std::string::npos) << err;
    }
    {
        // 只有科技有 scope 域。
        Config cfg = lwtest::loadCfg();
        cfg.texts.push_back(entry("buff.UnitCostMult.template.1", "buff", "template", "1",
                                  "multPercent", "{unit}造价 {value}"));
        EXPECT_FALSE(cfg.validate(&err));
        EXPECT_NE(err.find("scope domain"), std::string::npos) << err;
    }
}

TEST(Text, ValidateRejectsUnbalancedTemplate) {
    std::string err;
    Config cfg = lwtest::loadCfg();
    ASSERT_TRUE(cfg.textEntry("buff.UnitCostMult.template") != nullptr);
    for (auto& e : cfg.texts)
        if (e.key == "buff.UnitCostMult.template") e.text = "{unit}造价 {value";
    EXPECT_FALSE(cfg.validate(&err));
    EXPECT_NE(err.find("buff.UnitCostMult.template"), std::string::npos) << err;
    EXPECT_NE(err.find("unclosed"), std::string::npos) << err;
}

TEST(Text, TextsRoundTripKeepsScope) {
    Config cfg = lwtest::loadCfg();
    cfg.texts.push_back(entry("tech.throttle_normal.detail.1", "tech", "detail", "1", "",
                              "一级机制说明"));
    const Config back = Config::loadFromJson(cfg.toJson());
    const Config::TextEntry* e = back.textEntry("tech.throttle_normal.detail.1");
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->scope, "1");
    EXPECT_EQ(back.techDetail("throttle_normal", 1), "一级机制说明");
}


// ---- 效果行分段（数值新值绿/旧值黄；科研弹窗与科技面板共用同一口径）----

TEST(Text, EffectLineSegmentsMarkNewAndOldValues) {
    const Config cfg = lwtest::loadCfg();
    const BuffDef newBuff{BuffType::LaserDurationAdd, -1, 1.0};
    const BuffDef oldBuff{BuffType::LaserDurationAdd, -1, 0.5};
    const std::vector<RichSeg> segs = effectLineSegments(cfg, newBuff, &oldBuff);
    std::string joined;
    for (const RichSeg& seg : segs) joined += seg.text;
    EXPECT_EQ(joined, "激光持续时间 +100%（旧 +50%）");

    // 只有数值带语义色：新值 Up（绿）、旧值 Down（黄），其余文字 Base。
    bool sawNew = false;
    bool sawOld = false;
    for (const RichSeg& seg : segs) {
        if (seg.text == "+100%") {
            EXPECT_EQ(seg.style, RichStyle::Up);
            sawNew = true;
        } else if (seg.text == "+50%") {
            EXPECT_EQ(seg.style, RichStyle::Down);
            sawOld = true;
        } else {
            EXPECT_EQ(seg.style, RichStyle::Base) << seg.text;
        }
    }
    EXPECT_TRUE(sawNew);
    EXPECT_TRUE(sawOld);

    // 无旧值（首次学习）：只有新值。
    const std::vector<RichSeg> fresh = effectLineSegments(cfg, newBuff);
    std::string freshText;
    for (const RichSeg& seg : fresh) freshText += seg.text;
    EXPECT_EQ(freshText, "激光持续时间 +100%");

    // 特性类（无数值）：不能出现空的"（旧 ）"。
    const BuffDef feature{BuffType::UnitNoEnemyConquer, static_cast<int>(ArmyType::normal), 1.0};
    const std::vector<RichSeg> featureSegs = effectLineSegments(cfg, feature, &feature);
    std::string featureText;
    for (const RichSeg& seg : featureSegs) featureText += seg.text;
    EXPECT_EQ(featureText, "普通兵无法征服敌方领地");
}

// 旧值也必须按该行的 format 列渲染（曾经用 BuffKind 兜底，导致新旧值显示口径不一致）。
TEST(Text, EffectLineUsesRowFormatForOldValueToo) {
    Config cfg = lwtest::loadCfg();
    for (auto& e : cfg.texts)
        if (e.key == "buff.LaserDurationAdd.template") e.format = "multFactor";
    const BuffDef newBuff{BuffType::LaserDurationAdd, -1, 2.0};
    const BuffDef oldBuff{BuffType::LaserDurationAdd, -1, 1.5};
    const std::vector<RichSeg> segs = effectLineSegments(cfg, newBuff, &oldBuff);
    std::string joined;
    for (const RichSeg& seg : segs) joined += seg.text;
    EXPECT_EQ(joined, "激光持续时间 ×2（旧 ×1.5）");

    // 对比：新值文本同样走行级 format。
    EXPECT_EQ(buffValueText(cfg, newBuff), "×2");
    EXPECT_EQ(buffValueText(cfg, oldBuff), "×1.5");
}

// 模板里的内联标记照常生效：数值段仍然被标成 Up，其余段保留模板给的语义。
TEST(Text, EffectLineKeepsTemplateMarkup) {
    Config cfg = lwtest::loadCfg();
    for (auto& e : cfg.texts)
        if (e.key == "buff.UnitCostMult.template")
            e.text = "[dim]{unit}[/dim]造价 {value}";
    const BuffDef buff{BuffType::UnitCostMult, static_cast<int>(ArmyType::normal), 0.5};
    const std::vector<RichSeg> segs = effectLineSegments(cfg, buff);
    std::string joined;
    for (const RichSeg& seg : segs) joined += seg.text;
    EXPECT_EQ(joined, "普通兵造价 -50%");
    bool sawDim = false;
    bool sawValue = false;
    for (const RichSeg& seg : segs) {
        if (seg.text == "普通兵") {
            EXPECT_EQ(seg.style, RichStyle::Dim);
            sawDim = true;
        }
        if (seg.text == "-50%") {
            EXPECT_EQ(seg.style, RichStyle::Up);
            sawValue = true;
        }
    }
    EXPECT_TRUE(sawDim);
    EXPECT_TRUE(sawValue);
}

// ---- §5 内联标记：具名样式段（解析在 core/RichText.h，可脱离 ImGui 单测）----

TEST(Text, RichMarkupParsesNamedStyles) {
    std::string err;

    // 无标记 → 单段、原样、无错。
    std::vector<RichSeg> segs = parseRichText("普通文本", &err);
    ASSERT_EQ(segs.size(), 1u);
    EXPECT_EQ(segs[0].text, "普通文本");
    EXPECT_EQ(segs[0].style, RichStyle::Base);
    EXPECT_TRUE(err.empty()) << err;
    EXPECT_FALSE(hasRichMarkup("普通文本"));
    EXPECT_TRUE(hasRichMarkup("[up]x[/up]"));

    // 单样式：未标记部分保持 Base，标记部分取语义样式。
    segs = parseRichText("造价 [up]-18%[/up] 了", &err);
    ASSERT_EQ(segs.size(), 3u);
    EXPECT_EQ(segs[0].text, "造价 ");
    EXPECT_EQ(segs[0].style, RichStyle::Base);
    EXPECT_EQ(segs[1].text, "-18%");
    EXPECT_EQ(segs[1].style, RichStyle::Up);
    EXPECT_TRUE(err.empty()) << err;
    EXPECT_EQ(segs[2].text, " 了");

    // `[/]` 闭合最近一段 + 嵌套（内层覆盖外层）。
    segs = parseRichText("[up]好[warn]注意[/]好[/up]", &err);
    ASSERT_EQ(segs.size(), 3u);
    EXPECT_EQ(segs[0].text, "好");
    EXPECT_EQ(segs[0].style, RichStyle::Up);
    EXPECT_EQ(segs[1].text, "注意");
    EXPECT_EQ(segs[1].style, RichStyle::Warn);
    EXPECT_EQ(segs[2].text, "好");
    EXPECT_EQ(segs[2].style, RichStyle::Up);
    EXPECT_TRUE(err.empty()) << err;

    // 别名：new/old 与 up/down 同色（迁移前后弹窗的"新值绿/旧值黄"就是它们）。
    segs = parseRichText("[new]新[/new][old]旧[/old]", &err);
    ASSERT_EQ(segs.size(), 2u);
    EXPECT_EQ(segs[0].style, RichStyle::Up);
    EXPECT_EQ(segs[1].style, RichStyle::Down);

    // 转义：\[ \] \\ 输出字面字符（不解析样式）。
    segs = parseRichText("\\[不是标记\\] \\\\ 结束", &err);
    ASSERT_EQ(segs.size(), 1u);
    EXPECT_EQ(segs[0].text, "[不是标记] \\ 结束");
    EXPECT_EQ(segs[0].style, RichStyle::Base);
    EXPECT_TRUE(err.empty()) << err;
}

TEST(Text, RichMarkupProblemsFallBackToLiteral) {
    std::string err;

    // 未知样式：按字面显示 + 报错（不静默吞掉）。
    std::vector<RichSeg> segs = parseRichText("[noSuch]内容[/noSuch]", &err);
    ASSERT_FALSE(segs.empty());
    EXPECT_EQ(segs[0].text, "[noSuch]内容[/noSuch]");
    EXPECT_NE(err.find("unknown text style"), std::string::npos) << err;

    // 未闭合：整段按字面。
    err.clear();
    segs = parseRichText("[up]没闭合", &err);
    ASSERT_FALSE(segs.empty());
    EXPECT_EQ(segs[0].text, "[up]没闭合");
    EXPECT_NE(err.find("unclosed"), std::string::npos) << err;

    // 闭合不匹配：[/warn] 时栈顶是 up。
    err.clear();
    segs = parseRichText("[up]文字[/warn]", &err);
    ASSERT_FALSE(segs.empty());
    EXPECT_NE(err.find("does not match"), std::string::npos) << err;

    // 嵌套超过 4 层：按字面处理并报错。
    err.clear();
    const std::string deep = "[up][down][warn][dim][accent]x[/accent][/dim][/warn][/down][/up]";
    segs = parseRichText(deep, &err);
    ASSERT_FALSE(segs.empty());
    EXPECT_EQ(segs[0].text, deep);
    EXPECT_NE(err.find("nesting deeper"), std::string::npos) << err;

    // 数据里只允许语义名，不允许写颜色值。
    EXPECT_FALSE(richStyleFromName("#ff0000").has_value());
    EXPECT_FALSE(richStyleFromName("rgb(1,2,3)").has_value());
    EXPECT_EQ(richStyleFromName("up").value(), RichStyle::Up);
    EXPECT_STREQ(richStyleName(RichStyle::Down), "down");
}

}  // namespace
