// TextFormat.h — 数值格式原语（文本系统扩展 §3，2026-10）。
// 分工：**数据选原语，代码实现原语**。texts.csv 的 `format` 列是 buff 行的类型级默认原语，
// 模板里可写 `{value:spec}` 行内覆盖；两者都没有时按 BuffKind 兜底（迁移前行为）。
// 原语是封闭小集合：加"计量单位/格式"= 改本文件（罕见）；换用哪个原语、句子怎么写 = 改数据（常见）。
// 纯字符串、不依赖 UI（与 core/Config.h 同一层，供 Config 校验与 Buff 渲染共用）。
#pragma once

#include <string>

namespace lw {

struct Config;  // 只有 seconds 原语需要 cfg.sim.tickRate

// spec 是否在封闭原语集合内（Config::validate 用；未知 spec 直接让配置失败）。
bool formatSpecKnown(const std::string& spec);

// 按原语渲染一个数值。tickRate = 每秒 tick 数（仅 seconds 用；<=0 时回退 60）。
// 未知 spec：回退最短原样（配置在加载期已被校验拒绝，这里只兜底程序化构造）。
std::string formatValue(const std::string& spec, double magnitude, double tickRate);
// 便捷重载：从配置取 sim.tickRate。
std::string formatValue(const std::string& spec, double magnitude, const Config& cfg);

}  // namespace lw
