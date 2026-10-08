// TextFormat.cpp — 数值格式原语实现（文本系统扩展 §3，2026-10）。
// 每个原语的输出口径在这里写死（这是允许改代码的地方）；用哪个原语由数据决定。
// 迁移保证：addPercent / multPercent / signedInt / none 与原 buffValueText 的输出逐字一致
// （对照测试见 tests/test_tech.cpp 的 BuffValueTextMatchesFormatPrimitives）。
#include "core/TextFormat.h"

#include <cmath>
#include <cstdio>

#include "core/Config.h"

namespace lw {

namespace {

// 最短表示（raw / multFactor 用）：整数不带小数点，否则 %g 的 6 位有效数字。
std::string shortestNumber(double value) {
    if (!std::isfinite(value)) return "0";
    char buf[40];
    if (value == std::floor(value) && std::fabs(value) < 1e15)
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(value));
    else
        std::snprintf(buf, sizeof(buf), "%g", value);
    return std::string(buf);
}

std::string percentText(double delta) {
    const int pct = static_cast<int>(std::lround(delta * 100.0));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s%d%%", pct >= 0 ? "+" : "", pct);
    return std::string(buf);
}

// 保留一位小数、去掉多余的 ".0"（seconds 用）：3 → "3"、2.5 → "2.5"。
std::string oneDecimal(double value) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.1f", value);
    std::string s(buf);
    if (s.size() > 2 && s.compare(s.size() - 2, 2, ".0") == 0) s.erase(s.size() - 2);
    return s;
}

}  // namespace

bool formatSpecKnown(const std::string& spec) {
    return spec == "addPercent" || spec == "multPercent" || spec == "multFactor"
           || spec == "int" || spec == "signedInt" || spec == "seconds" || spec == "times"
           || spec == "raw" || spec == "none";
}

std::string formatValue(const std::string& spec, double magnitude, double tickRate) {
    char buf[40];
    if (spec == "none") return std::string();
    if (spec == "addPercent") return percentText(magnitude);
    if (spec == "multPercent") return percentText(magnitude - 1.0);
    if (spec == "multFactor") return "×" + shortestNumber(magnitude);
    if (spec == "int") {
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::lround(magnitude)));
        return std::string(buf);
    }
    if (spec == "signedInt") {
        std::snprintf(buf, sizeof(buf), "%+d", static_cast<int>(std::lround(magnitude)));
        return std::string(buf);
    }
    if (spec == "seconds") {
        const double rate = tickRate > 0.0 ? tickRate : 60.0;
        return oneDecimal(magnitude / rate) + " 秒";
    }
    if (spec == "times") {
        std::snprintf(buf, sizeof(buf), "%d 次", static_cast<int>(std::lround(magnitude)));
        return std::string(buf);
    }
    return shortestNumber(magnitude);  // "raw" 与未知 spec 的兜底
}

std::string formatValue(const std::string& spec, double magnitude, const Config& cfg) {
    return formatValue(spec, magnitude, cfg.sim.tickRate);
}

}  // namespace lw
