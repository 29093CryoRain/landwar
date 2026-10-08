// Buff.cpp — 增益聚合实现（开发计划 P7 + P8 科技）。
#include "sim/Buff.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

#include <spdlog/spdlog.h>

#include "core/TextFormat.h"

namespace lw {

namespace {

// 聚合类别（P8，思路"科技细节"：数值增加默认加算、数值减小默认乘算）。
BuffKind kindOf(BuffType t) {
    switch (t) {
        case BuffType::UnitCostMult:
        case BuffType::SeaChanceMult:
        case BuffType::BounceChanceMult:
        case BuffType::FreeArmyChanceMult:
            return BuffKind::Multiplicative;  // 减幅/概率乘数：连乘
        case BuffType::LaserExtraBeams:
        case BuffType::ProjectileCountExtra:
            return BuffKind::Count;           // 条数：加和
        case BuffType::UnitNoEnemyConquer:
            return BuffKind::Feature;         // 布尔特性：开关
        default:
            return BuffKind::Additive;        // 增幅：1 + Σm
    }
}

// 对数组型增益按 param 应用（param<0 → 全兵；否则仅该兵种）。
template <typename Fn>
void forParam(int param, Fn&& fn) {
    if (param < 0) {
        for (int t = 0; t < kArmyTypeCount; ++t) fn(t);
    } else {
        fn(param);
    }
}

}  // namespace

BuffKind buffKind(BuffType t) { return kindOf(t); }

// 迁移前的显示口径 → 格式原语（数据未给 format 时的兜底；改这里等于改显示，须同步对照测试）。
std::string defaultFormatSpec(BuffType t) {
    switch (kindOf(t)) {
        case BuffKind::Multiplicative: return "multPercent";
        case BuffKind::Count: return "signedInt";
        case BuffKind::Feature: return "none";
        case BuffKind::Additive:
        default: return "addPercent";
    }
}

FactionMods computeMods(const std::vector<Buff>& buffs) {
    FactionMods m;  // 默认初始化即各恒等（加算 1.0、乘算 1.0、条数 0）
    for (const Buff& b : buffs) {
        const int n = std::max(1, b.stacks);
        for (int s = 0; s < n; ++s) {
            switch (b.type) {
                case BuffType::UnitCostMult:  // 乘算
                    forParam(b.param, [&](int t) {
                        m.costMult[static_cast<size_t>(t)] *= b.magnitude;
                    });
                    break;
        case BuffType::UnitSpeedAdd:  // 加算
                    forParam(b.param, [&](int t) {
                        m.speedMult[static_cast<size_t>(t)] += b.magnitude;
                    });
                    break;
                case BuffType::UnitActionRateAdd:  // 加算（射速）
                    forParam(b.param, [&](int t) {
                        m.actionRateMult[static_cast<size_t>(t)] += b.magnitude;
                    });
                    break;
                case BuffType::ProjectileCountExtra:  // 条数
                    forParam(b.param, [&](int t) {
                        m.projectileCountExtra[static_cast<size_t>(t)] +=
                            static_cast<int>(b.magnitude);
                    });
                    break;
                // ---- 标量 ----
                case BuffType::SeaChanceMult: m.seaChanceMult *= b.magnitude; break;
                case BuffType::BounceChanceMult: m.bounceChanceMult *= b.magnitude; break;
                case BuffType::FreeArmyChanceMult: m.freeArmyChanceMult *= b.magnitude; break;
                case BuffType::FreeArmyChance:
                    m.freeArmyChance += b.magnitude;
                    // 每条记录的 param 指定一种免费兵。相同兵种的记录相加，
                    // 不同兵种分别保留，避免后面的记录覆盖前面的兵种。
                    if (b.param >= 0) {
                        m.freeArmyChanceByType[static_cast<size_t>(b.param)] += b.magnitude;
                        m.freeArmyType = b.param;
                    } else {
                        // 保留无 param 旧调用的默认普通兵语义；配置校验仍要求显式 param。
                        m.freeArmyChanceByType[static_cast<size_t>(ArmyType::normal)] += b.magnitude;
                    }
                    break;
                case BuffType::EconomyGainAdd: m.economyGainMult += b.magnitude; break;
                case BuffType::ExplosionRadiusAdd: m.explosionRadiusAdd += b.magnitude; break;
                case BuffType::BombExplosionRadiusAdd:
                    m.bombExplosionRadiusAdd += b.magnitude;
                    break;
                case BuffType::MineExplosionRadiusAdd:
                    m.mineExplosionRadiusAdd += b.magnitude;
                    break;
                case BuffType::LaserDurationAdd: m.laserDurationMult += b.magnitude; break;
                case BuffType::LaserLengthAdd: m.laserLengthMult += b.magnitude; break;
                case BuffType::LaserWidthAdd: m.laserWidthMult += b.magnitude; break;
                case BuffType::MineTimeoutAdd: m.mineTimeoutMult += b.magnitude; break;
                case BuffType::TechGainAdd: m.techGainMult += b.magnitude; break;
                case BuffType::UnitNoEnemyConquer:  // 特性（布尔）：命中兵种置位
                    forParam(b.param, [&](int t) {
                        m.noEnemyConquer[static_cast<size_t>(t)] = true;
                    });
                    break;
                case BuffType::LaserExtraBeams:
                    m.laserExtraBeams += static_cast<int>(b.magnitude);
                    break;
            }
        }
    }
    return m;
}

std::vector<Buff> techBuffs(const Config& cfg, const std::vector<int>& levels) {
    std::vector<Buff> out;
    const size_t n = std::min(levels.size(), cfg.tech.techs.size());
    for (size_t i = 0; i < n; ++i) {
        if (levels[i] <= 0) continue;
        const auto& def = cfg.tech.techs[i];
        const size_t level = static_cast<size_t>(levels[i]);
        if (level > def.levels.size()) continue;  // 防御：等级越界（config 变更）
        // 一级 = 一组效果（密集防御这类"机制 + 数值"科技一次给多条）。
        for (const auto& lv : def.levels[level - 1])
            out.push_back(Buff{lv.type, lv.param, lv.magnitude, 1, "tech:" + def.id});
    }
    return out;
}

// 数值文案（科研弹窗/科技面板用）：按兜底原语渲染（加算 +m%、乘算 (m-1)%、条数 +N）。
// 保持旧签名：数据未给 format / 程序化配置时仍走这里。
std::string buffValueText(BuffType type, double magnitude) {
    // 兜底原语集合不含 seconds，tickRate 传 0（formatValue 内部按 60 兜底，不影响结果）。
    return formatValue(defaultFormatSpec(type), magnitude, 0.0);
}

namespace {

// 该 BuffType 的显示原语：texts 行的 format 列优先，缺省按 BuffKind 兜底（迁移前口径）。
std::string buffFormatSpec(const Config& cfg, BuffType type) {
    const std::string key = "buff." + buffTypeName(type) + ".template";
    const Config::TextEntry* entry = cfg.textEntry(key);
    return (entry != nullptr && !entry->format.empty()) ? entry->format : defaultFormatSpec(type);
}

}  // namespace

std::string buffValueText(const Config& cfg, const BuffDef& buff) {
    return formatValue(buffFormatSpec(cfg, buff.type), buff.magnitude, cfg);
}

TextVars buffTextVars(const Config& cfg, const BuffDef& buff) {
    TextVars vars;
    vars.hasValue = true;
    vars.value = buff.magnitude;
    vars.formatSpec = buffFormatSpec(cfg, buff.type);
    // {unit} 的默认文本：param=-1（全兵种）取 texts 的 unit.all.displayName，缺键为空串。
    vars.unitText = buff.param >= 0 ? cfg.unitDisplayName(buff.param) : cfg.unitAllDisplayName();
    return vars;
}

std::string buffText(const Config& cfg, const BuffDef& buff, const TextVars& vars) {
    const std::string key = "buff." + buffTypeName(buff.type) + ".template";
    const Config::TextEntry* entry = cfg.textEntry(key);
    if (entry == nullptr) return buffValueText(buff.type, buff.magnitude);  // 文本表缺省 → 纯数值
    std::string error;
    std::string out = renderTemplate(entry->text, vars, cfg, &error);
    if (!error.empty()) spdlog::warn("texts key '{}': {}", entry->key, error);
    return out;
}

std::string buffText(const Config& cfg, const BuffDef& buff) {
    return buffText(cfg, buff, buffTextVars(cfg, buff));
}

std::vector<RichSeg> effectLineSegments(const Config& cfg, const BuffDef& buff,
                                        const BuffDef* oldBuff) {
    // 用哨兵顶替 {value}：模板照常渲染，之后按哨兵切分就能精确标出"数值"片段。
    const std::string kValueSentinel(1, '\x01');
    TextVars vars = buffTextVars(cfg, buff);
    vars.lookup = [&kValueSentinel](std::string_view name) -> std::optional<std::string> {
        return name == "value" ? std::optional<std::string>(kValueSentinel) : std::nullopt;
    };
    const std::string rendered = buffText(cfg, buff, vars);
    const std::string value = buffValueText(cfg, buff);

    std::vector<RichSeg> out;
    const auto append = [&out](std::string text, RichStyle style) {
        if (text.empty()) return;
        if (!out.empty() && out.back().style == style) out.back().text += text;
        else out.push_back({std::move(text), style});
    };
    std::string error;
    for (const RichSeg& seg : parseRichText(rendered, &error)) {
        size_t pos = 0;
        while (true) {
            const size_t at = seg.text.find(kValueSentinel, pos);
            if (at == std::string::npos) {
                append(seg.text.substr(pos), seg.style);
                break;
            }
            append(seg.text.substr(pos, at - pos), seg.style);
            append(value, RichStyle::Up);  // 新值/当前值：绿
            pos = at + kValueSentinel.size();
        }
    }
    if (!error.empty()) spdlog::warn("buff '{}': {}", buffTypeName(buff.type), error);
    // 旧值（升级对比）：只在"有数值可显示"时补，特性句（无数值）不出现空的"（旧 ）"。
    if (oldBuff != nullptr && !value.empty()) {
        append("（旧 ", RichStyle::Base);
        append(buffValueText(cfg, *oldBuff), RichStyle::Down);  // 旧值：黄
        append("）", RichStyle::Base);
    }
    return out;
}

std::vector<Buff> initialFactionBuffs(const Config::Faction& def) {
    std::vector<Buff> out;
    out.reserve(def.buffs.size());
    for (const auto& b : def.buffs)
        out.push_back({b.type, b.param, b.magnitude, 1, "faction"});
    return out;
}

}  // namespace lw
