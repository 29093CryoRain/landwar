// TextRender.h — 文本渲染：占位符上下文 + 模板渲染（文本系统扩展 §1，2026-10）。
// 纯字符串、不依赖 ImGui（与 core/Config.h 同层，Config 校验、Buff 渲染、UI 都可复用）。
//
// 语法（作者写在数据里的模板）：
//   {{  }}      → 字面花括号
//   {value}     → 本条效果的数值，按"行级默认原语"显示（TextVars::formatSpec）
//   {value:spec}→ 同上，但这一处改用 spec（见 core/TextFormat.h 的封闭原语集合）
//   {name}      → 上下文里的变量；**全部由调用方提供**（cityCount、radius、unitNames…）
// 规则：
//   - `value` 是唯一的语义内建；`unit` 是框架默认（调用方可覆盖）；其余名字框架一概不猜。
//   - 缺失变量/未闭合括号/未知 spec：**不静默**——保留字面 `{name}` 并通过 error 报出，
//     由调用方决定告警（加载期 Config::validate 用 templateValid 直接拦下）。
//   - 惰性：模板里没出现的名字，lookup 一次都不会被调用（"数一遍首都范围内的城市"这类昂贵取值）。
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace lw {

struct Config;

// 文本上下文。lookup 由调用方按场景提供；框架只保证 value 与 unit 的默认值。
struct TextVars {
    // 先问调用方（惰性）；返回 std::nullopt 表示"调用方没有这个变量"。
    std::function<std::optional<std::string>(std::string_view)> lookup;
    bool hasValue = false;   // 是否提供框架默认 {value}（纯文本模板可为 false）
    double value = 0.0;      // {value} / {value:spec} 的取值
    std::string formatSpec;  // {value} 的行级默认原语；空 = 最短原样（raw）
    std::string unitText;    // {unit} 的默认文本（param=-1 时调用方给 unit.all.displayName）
    // 调用方变量 → 文本；没有则回退框架默认（unit）。value 不走这里：它要按 spec 格式化。
    std::optional<std::string> get(std::string_view name) const;
};

// 渲染模板。error（非空时写首个问题，形如 "missing text variable 'cityCount'"）。
std::string renderTemplate(std::string_view tpl, const TextVars& vars, const Config& cfg,
                           std::string* error = nullptr);

// 模板静态校验（加载期）：括号配对（含 {{ }} 转义）+ 每个 {value:spec} 的 spec 合法。
// 变量名不做白名单（场景自定义，见 TextVars）。返回 false 时 error 给出原因。
bool templateValid(std::string_view tpl, std::string* error = nullptr);

}  // namespace lw
