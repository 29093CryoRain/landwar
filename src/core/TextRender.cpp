// TextRender.cpp — 模板渲染实现（文本系统扩展 §1，2026-10）。
// 顺序固定：**先替换占位符**（本文件），颜色/分段由 UI 层的标记解析叠加（§5，另一阶段）。
#include "core/TextRender.h"

#include "core/Config.h"
#include "core/TextFormat.h"

namespace lw {

namespace {

// 占位符内容分类：value / value:spec / 普通变量名。
bool isValuePlaceholder(std::string_view inner) {
    return inner == "value" || inner.rfind("value:", 0) == 0;
}

}  // namespace

std::optional<std::string> TextVars::get(std::string_view name) const {
    if (lookup) {
        if (std::optional<std::string> value = lookup(name)) return value;
    }
    if (name == "unit") return unitText;  // 框架默认；调用方可在 lookup 里覆盖
    return std::nullopt;
}

std::string renderTemplate(std::string_view tpl, const TextVars& vars, const Config& cfg,
                           std::string* error) {
    const auto report = [error](const std::string& message) {
        if (error != nullptr && error->empty()) *error = message;
    };
    std::string out;
    out.reserve(tpl.size());
    for (size_t i = 0; i < tpl.size();) {
        const char c = tpl[i];
        if (c == '{' && i + 1 < tpl.size() && tpl[i + 1] == '{') {  // {{ → 字面 {
            out.push_back('{');
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < tpl.size() && tpl[i + 1] == '}') {  // }} → 字面 }
            out.push_back('}');
            i += 2;
            continue;
        }
        if (c != '{') {
            out.push_back(c);
            ++i;
            continue;
        }
        const size_t close = tpl.find('}', i + 1);
        if (close == std::string_view::npos) {  // 未闭合：原样保留剩余内容
            report("unclosed '{' in template");
            out.append(tpl.substr(i));
            break;
        }
        const std::string_view inner = tpl.substr(i + 1, close - i - 1);
        if (inner.empty()) {
            report("empty placeholder '{}' in template");
            out.append(tpl.substr(i, close - i + 1));
            i = close + 1;
            continue;
        }
        if (isValuePlaceholder(inner)) {
            // {value} 允许调用方覆盖（与 unit 一致），否则用框架数值。
            if (std::optional<std::string> override = vars.get("value")) {
                out += *override;
                i = close + 1;
                continue;
            }
            const size_t colon = inner.find(':');
            const std::string spec = colon == std::string_view::npos
                                         ? (vars.formatSpec.empty() ? "raw" : vars.formatSpec)
                                         : std::string(inner.substr(colon + 1));
            if (!vars.hasValue) {
                report("template uses {" + std::string(inner) + "} but no value was provided");
                out.append(tpl.substr(i, close - i + 1));
            } else if (!formatSpecKnown(spec)) {
                report("unknown format spec '" + spec + "'");
                out.append(tpl.substr(i, close - i + 1));
            } else {
                out += formatValue(spec, vars.value, cfg);
            }
            i = close + 1;
            continue;
        }
        const std::string name(inner);
        if (std::optional<std::string> value = vars.get(name)) {
            out += *value;
        } else {
            report("missing text variable '" + name + "'");
            out.append(tpl.substr(i, close - i + 1));  // 保留字面 {name}，让 typo 肉眼可见
        }
        i = close + 1;
    }
    return out;
}

bool templateValid(std::string_view tpl, std::string* error) {
    const auto fail = [error](const std::string& message) {
        if (error != nullptr) *error = message;
        return false;
    };
    for (size_t i = 0; i < tpl.size();) {
        const char c = tpl[i];
        if (c == '{' && i + 1 < tpl.size() && tpl[i + 1] == '{') {
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < tpl.size() && tpl[i + 1] == '}') {
            i += 2;
            continue;
        }
        if (c == '}') {
            i += 1;
            continue;  // 单独的 '}' 按字面处理（与 renderTemplate 一致）
        }
        if (c != '{') {
            ++i;
            continue;
        }
        const size_t close = tpl.find('}', i + 1);
        if (close == std::string_view::npos) return fail("unclosed '{' in template");
        const std::string_view inner = tpl.substr(i + 1, close - i - 1);
        if (inner.empty()) return fail("empty placeholder '{}' in template");
        if (isValuePlaceholder(inner)) {
            const size_t colon = inner.find(':');
            if (colon != std::string_view::npos) {
                const std::string spec(inner.substr(colon + 1));
                if (!formatSpecKnown(spec)) return fail("unknown inline format spec '" + spec + "'");
            }
        }
        i = close + 1;
    }
    return true;
}

}  // namespace lw
