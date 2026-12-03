#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>

namespace tokstress::workload {

/// Fixed filler text for synthetic prompts; sized at ~4 characters/token (a sizing heuristic
/// only - see docs/design.md 2.2 and the README). Shared by `SyntheticWorkload` and
/// `SharedPrefixWorkload` so both build prompts the same way.
constexpr std::string_view kLoremCorpus =
    "lorem ipsum dolor sit amet consectetur adipiscing elit sed do eiusmod tempor incididunt ut "
    "labore et dolore magna aliqua ut enim ad minim veniam quis nostrud exercitation ullamco "
    "laboris nisi ut aliquip ex ea commodo consequat duis aute irure dolor in reprehenderit in "
    "voluptate velit esse cillum dolore eu fugiat nulla pariatur excepteur sint occaecat cupidatat "
    "non proident sunt in culpa qui officia deserunt mollit anim id est laborum ";

[[nodiscard]] inline std::string make_filler_text(std::size_t char_len,
                                                  std::string_view prefix = {}) {
    std::string text(prefix);
    text.reserve(std::max(text.size(), char_len));
    while (text.size() < char_len) {
        const std::size_t take = std::min(char_len - text.size(), kLoremCorpus.size());
        text.append(kLoremCorpus.substr(0, take));
    }
    return text;
}

}  // namespace tokstress::workload
