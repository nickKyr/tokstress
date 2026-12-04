#pragma once

#include <simdjson.h>

#include <cstdint>
#include <optional>

#include "tokstress/backend/backend_adapter.hpp"

namespace tokstress::backend {

/// What both adapters collect from the top-level `usage` and `timings` objects of a payload.
struct UsageFields {
    std::optional<TokenUsage> usage;
    std::optional<std::uint32_t> usage_cached;  ///< usage.prompt_tokens_details.cached_tokens
    std::optional<std::uint32_t> cache_n;       ///< llama.cpp: prompt tokens reused
    std::optional<std::uint32_t> prompt_n;      ///< llama.cpp: prompt tokens processed

    void apply(StreamEvent& ev) const {
        ev.usage = usage;
        ev.cached_tokens = usage_cached ? usage_cached : cache_n;
        if (cache_n && prompt_n) {
            ev.timings_prompt_tokens = *cache_n + *prompt_n;
        }
    }
};

/// Calls `on_field(field)` for each field of the object `value`; false if it is not one (`null`).
/// A linear scan on purpose: see the note on keyed lookup in openai_chat_adapter.cpp.
template <class OnField>
bool for_each_field(simdjson::ondemand::value& value, const OnField& on_field) {
    simdjson::ondemand::object object;
    if (value.get(object) != simdjson::SUCCESS) {
        return false;
    }
    for (auto result : object) {
        simdjson::ondemand::field field;
        if (std::move(result).get(field) == simdjson::SUCCESS) {
            on_field(field);
        }
    }
    return true;
}

[[nodiscard]] inline std::optional<std::uint32_t> count_of(simdjson::ondemand::field& field) {
    std::int64_t count = 0;
    if (field.value().get(count) != simdjson::SUCCESS || count < 0) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(count);
}

inline void parse_usage(simdjson::ondemand::value& value, UsageFields& out) {
    TokenUsage usage;
    const bool present = for_each_field(value, [&](simdjson::ondemand::field& field) {
        if (field.key() == "prompt_tokens") {
            usage.prompt_tokens = count_of(field).value_or(0);
        } else if (field.key() == "completion_tokens") {
            usage.completion_tokens = count_of(field).value_or(0);
        } else if (field.key() == "prompt_tokens_details") {
            for_each_field(field.value(), [&](simdjson::ondemand::field& detail) {
                if (detail.key() == "cached_tokens") {
                    out.usage_cached = count_of(detail);
                }
            });
        }
    });
    if (present) {
        out.usage = usage;
    }
}

inline void parse_timings(simdjson::ondemand::value& value, UsageFields& out) {
    for_each_field(value, [&](simdjson::ondemand::field& field) {
        if (field.key() == "cache_n") {
            out.cache_n = count_of(field);
        } else if (field.key() == "prompt_n") {
            out.prompt_n = count_of(field);
        }
    });
}

}  // namespace tokstress::backend
