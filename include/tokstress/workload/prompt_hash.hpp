#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "tokstress/workload/workload_source.hpp"

namespace tokstress::workload {

/// 64-bit FNV-1a over every message's role and content, each followed by a 0 byte so that message
/// boundaries count. Stable across platforms and runs, unlike `std::hash`: equal hashes mean the
/// same prompt, within a run or across runs with the same seed (docs/design.md 2.7).
[[nodiscard]] inline std::uint64_t prompt_hash(const GeneratedRequest& request) noexcept {
    constexpr std::uint64_t kOffset = 0xCBF29CE484222325U;
    constexpr std::uint64_t kPrime = 0x100000001B3U;
    std::uint64_t hash = kOffset;
    const auto add = [&hash](std::string_view bytes) {
        for (const char c : bytes) {
            hash = (hash ^ static_cast<unsigned char>(c)) * kPrime;
        }
        hash *= kPrime;  // the terminating 0 byte: x ^ 0 == x
    };
    for (const auto& message : request.messages) {
        add(message.role);
        add(message.content);
    }
    return hash;
}

/// `hash` as 16 lower-case hex digits: JSON numbers lose bits above 2^53.
[[nodiscard]] inline std::string to_hex(std::uint64_t hash) {
    constexpr std::string_view kDigits = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = kDigits[hash & 0xFU];
        hash >>= 4U;
    }
    return out;
}

}  // namespace tokstress::workload
