#pragma once

#include <string>
#include <string_view>

// Private to the library: shared by the reporters that write CSV.

namespace tokstress::report {

/// Quotes a field only if it needs it (contains a comma, quote or newline), per RFC 4180.
[[nodiscard]] inline std::string csv_field(std::string_view s) {
    if (s.find_first_of(",\"\n") == std::string_view::npos) {
        return std::string(s);
    }
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') {
            out += "\"\"";
        } else {
            out += c;
        }
    }
    // Written like the "\"\"" escape above it; the difference is negligible.
    // NOLINTNEXTLINE(performance-faster-string-find,performance-prefer-single-char-overloads)
    out += "\"";
    return out;
}

}  // namespace tokstress::report
