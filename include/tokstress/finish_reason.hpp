#pragma once

#include <cstdint>
#include <string_view>

namespace tokstress {

/// Why the server ended a successful stream: the OpenAI `finish_reason` field, or inferred from
/// authoritative `usage` counts when the server never sent one (docs/design.md 2.7).
/// Distinguishes "the model stopped early" (`Stop`) from "it hit `max_tokens`" (`Length`).
enum class FinishReason : std::uint8_t {
    Unknown,  ///< not reported and not inferable (no `usage`, or the request failed)
    Stop,     ///< natural stop: EOS or a stop sequence, before the `max_tokens` cap
    Length,   ///< generation hit the `max_tokens` cap
    Other,    ///< any other reported value (`content_filter`, `tool_calls`, ...)
};

/// Maps an OpenAI `finish_reason` string. An empty string means "not reported" (`Unknown`).
[[nodiscard]] constexpr FinishReason finish_reason_from_string(std::string_view s) noexcept {
    if (s.empty()) {
        return FinishReason::Unknown;
    }
    if (s == "stop" || s == "eos" || s == "stop_sequence") {
        return FinishReason::Stop;
    }
    if (s == "length" || s == "max_tokens") {
        return FinishReason::Length;
    }
    return FinishReason::Other;
}

[[nodiscard]] constexpr std::string_view to_string(FinishReason reason) noexcept {
    switch (reason) {
        case FinishReason::Unknown:
            return "unknown";
        case FinishReason::Stop:
            return "stop";
        case FinishReason::Length:
            return "length";
        case FinishReason::Other:
            return "other";
    }
    return "unknown";
}

}  // namespace tokstress
