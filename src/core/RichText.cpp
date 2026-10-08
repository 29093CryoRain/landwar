// RichText.cpp — 内联标记解析实现（文本系统扩展 §5，2026-10）。
#include "core/RichText.h"

#include <optional>

namespace lw {

namespace {

struct StyleFrame {
    RichStyle style = RichStyle::Base;
    std::string name;
};

// literalTags = true：把所有 [..] 当字面文本（问题数据的兜底路径）。
std::vector<RichSeg> parseImpl(std::string_view text, std::string* error, bool literalTags) {
    const auto report = [error](const std::string& message) {
        if (error != nullptr && error->empty()) *error = message;
    };
    std::vector<RichSeg> segs;
    std::string buffer;
    RichStyle current = RichStyle::Base;
    std::vector<StyleFrame> stack;
    const auto flush = [&] {
        if (buffer.empty()) return;
        if (!segs.empty() && segs.back().style == current) segs.back().text += buffer;
        else segs.push_back({buffer, current});
        buffer.clear();
    };
    const auto resume = [&] { current = stack.empty() ? RichStyle::Base : stack.back().style; };
    constexpr size_t kMaxNesting = 4;
    for (size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == '\\' && i + 1 < text.size()
            && (text[i + 1] == '[' || text[i + 1] == ']' || text[i + 1] == '\\')) {
            buffer.push_back(text[i + 1]);  // \[ \] \\ 转义
            i += 2;
            continue;
        }
        if (c != '[') {
            buffer.push_back(c);
            ++i;
            continue;
        }
        const size_t close = text.find(']', i + 1);
        if (close == std::string_view::npos) {  // 没有 ']'：按字面
            buffer.append(text.substr(i));
            break;
        }
        const std::string tag(text.substr(i + 1, close - i - 1));
        if (literalTags) {
            buffer.append(text.substr(i, close - i + 1));
            i = close + 1;
            continue;
        }
        if (!tag.empty() && tag[0] == '/') {  // 闭合
            const std::string name = tag.substr(1);
            const bool matches =
                name.empty() ? !stack.empty()
                             : (!stack.empty() && stack.back().name == name
                                && richStyleFromName(name).has_value());
            if (!matches) {
                report("closing tag '[" + tag + "]' does not match an open style");
                buffer.append(text.substr(i, close - i + 1));
            } else {
                flush();
                stack.pop_back();
                resume();
            }
            i = close + 1;
            continue;
        }
        const std::optional<RichStyle> style = richStyleFromName(tag);
        if (!style.has_value()) {
            report("unknown text style '[" + tag + "]'");
            buffer.append(text.substr(i, close - i + 1));
        } else if (stack.size() >= kMaxNesting) {
            report("text style nesting deeper than 4");
            buffer.append(text.substr(i, close - i + 1));
        } else {
            flush();
            stack.push_back({*style, tag});
            current = *style;
        }
        i = close + 1;
    }
    flush();
    if (!stack.empty()) report("unclosed text style '[" + stack.back().name + "]'");
    return segs;
}

}  // namespace

std::optional<RichStyle> richStyleFromName(std::string_view name) {
    if (name == "up" || name == "new") return RichStyle::Up;
    if (name == "down" || name == "old") return RichStyle::Down;
    if (name == "warn") return RichStyle::Warn;
    if (name == "dim") return RichStyle::Dim;
    if (name == "accent") return RichStyle::Accent;
    if (name == "base") return RichStyle::Base;
    return std::nullopt;
}

const char* richStyleName(RichStyle style) {
    switch (style) {
        case RichStyle::Up: return "up";
        case RichStyle::Down: return "down";
        case RichStyle::Warn: return "warn";
        case RichStyle::Dim: return "dim";
        case RichStyle::Accent: return "accent";
        case RichStyle::Base:
        default: return "base";
    }
}

bool hasRichMarkup(std::string_view text) { return text.find('[') != std::string_view::npos; }

std::vector<RichSeg> parseRichText(std::string_view text, std::string* error) {
    std::string problem;
    std::vector<RichSeg> segs = parseImpl(text, &problem, false);
    if (problem.empty()) {
        if (error != nullptr) error->clear();
        return segs;
    }
    // 有问题：整段按字面显示（避免"标记被吞掉半截"），错误信息照报。
    std::string ignored;
    std::vector<RichSeg> literal = parseImpl(text, &ignored, true);
    if (error != nullptr) *error = problem;
    return literal;
}

}  // namespace lw
