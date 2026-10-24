#pragma once

#include <cstdint>
#include <string>

namespace lw {

// 稳定 FNV-1a 64 位：状态摘要与生成配置标识共用。
inline std::uint64_t fnv1a64(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}

}  // namespace lw
