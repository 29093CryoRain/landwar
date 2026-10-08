// RichText.h — 内联标记解析（文本系统扩展 §5，2026-10）。
// 纯字符串、**不依赖 ImGui**：解析只产出"语义样式 + 文本段"，颜色由展示层按调色板解析
// （见 src/ui/UiText.h 的 richStyleColor / parseRichText）。
//
// 数据里写的语法（作者视角）：
//   [up]…[/up]        具名语义样式段：up/down/new/old/warn/dim/accent
//   [/]               闭合最近一段（简写）
//   \[ \] \\          转义成字面的方括号 / 反斜杠
//   嵌套              允许，上限 4 层，内层覆盖外层
//   [颜色值]          **不合法**：数据里只允许语义名，不得写 RGB（换主题只改 UI 一处）
// 未标记部分为"基础样式"（RichStyle::Base），由展示层决定用什么颜色（如弹窗里的灰、正文的白）。
// 未知样式 / 未闭合 / 嵌套过深：整段按字面显示，并把首个问题写进 error（不静默吞掉）。
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lw {

// 语义样式（颜色见 ui::richStyleColor；数据里写的是名字，不是颜色）。
enum class RichStyle { Base, Up, Down, Warn, Dim, Accent };

struct RichSeg {
    std::string text;
    RichStyle style = RichStyle::Base;
};

// 数据里的样式名 → 样式；未知返回 std::nullopt（调用方报错）。
std::optional<RichStyle> richStyleFromName(std::string_view name);
// 反向：样式 → 规范名（报错信息/测试用）。
const char* richStyleName(RichStyle style);

// 文本里是否含标记（`[`）。用于"没有标记就走原来的纯文本路径"，保证旧文案渲染逐字不变。
bool hasRichMarkup(std::string_view text);

// 解析。error（非空时写首个问题，形如 "unknown text style '[foo]'"）。
std::vector<RichSeg> parseRichText(std::string_view text, std::string* error = nullptr);

}  // namespace lw
