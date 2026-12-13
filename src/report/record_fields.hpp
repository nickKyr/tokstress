#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include "tokstress/stats/record.hpp"
#include "tokstress/time.hpp"
#include "tokstress/workload/prompt_hash.hpp"

// Private to the library: the per-request fields of raw.jsonl and report.csv, defined once so the
// two files cannot drift apart. Add a field here and both reporters write it.

namespace tokstress::report {

/// One field's value: absent (`std::monostate`: JSONL omits the key, CSV leaves the cell empty),
/// a flag, a count, milliseconds or text.
using FieldValue = std::variant<std::monostate, bool, std::uint64_t, double, std::string>;

/// What a field may need besides the record itself.
struct RecordContext {
    /// Start of the measurement window (`RunSummary::window_start`); the epoch if unknown, and then
    /// the fields relative to it are absent.
    TimePoint window_start{};
};

/// Milliseconds from the start of the measurement window to `t`: negative during warm-up. Absent if
/// `t` or the window's start is unknown (the epoch).
[[nodiscard]] inline FieldValue millis_since_window_start(TimePoint t, const RecordContext& ctx) {
    if (t == TimePoint{} || ctx.window_start == TimePoint{}) {
        return std::monostate{};
    }
    return tokstress::to_millis(t - ctx.window_start);
}

struct RecordField {
    std::string_view name;
    FieldValue (*value)(const stats::RequestRecord&, const RecordContext&);
};

/// In report.csv column order (raw.jsonl sorts its keys). New fields go at the end, so that CSV
/// columns keep their positions.
inline constexpr std::array kRecordFields{
    RecordField{"seq",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return r.seq;
                }},
    RecordField{"worker",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.worker};
                }},
    RecordField{"warmup",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return r.warmup;
                }},
    RecordField{"truncated",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return r.truncated;
                }},
    RecordField{"error",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::string(to_string(r.error));
                }},
    RecordField{"http_status",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.http_status};
                }},
    RecordField{"prefix_group",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.prefix_group};
                }},
    RecordField{"prompt_tokens",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.prompt_tokens};
                }},
    RecordField{"output_tokens",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.output_tokens};
                }},
    RecordField{"max_output_tokens",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.max_output_tokens};
                }},
    RecordField{"finish_reason",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::string(to_string(r.effective_finish_reason()));
                }},
    RecordField{"tokens_estimated",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return r.tokens_estimated;
                }},
    RecordField{"schedule_delay_ms",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return tokstress::to_millis(r.schedule_delay());
                }},
    RecordField{"ttft_ms",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    if (const auto t = r.ttft()) {
                        return tokstress::to_millis(*t);
                    }
                    return std::monostate{};
                }},
    RecordField{"tpot_ms",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    if (const auto t = r.tpot()) {
                        return tokstress::to_millis(*t);
                    }
                    return std::monostate{};
                }},
    RecordField{"e2e_ms",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    if (const auto t = r.e2e()) {
                        return tokstress::to_millis(*t);
                    }
                    return std::monostate{};
                }},
    RecordField{"retries",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return std::uint64_t{r.retries};
                }},
    RecordField{"connection_wait_ms",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return tokstress::to_millis(r.connection_wait);
                }},
    RecordField{"cached_prompt_tokens",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    if (r.cached_prompt_tokens) {
                        return std::uint64_t{*r.cached_prompt_tokens};
                    }
                    return std::monostate{};
                }},
    // Hex: a JSON number would lose bits of a 64-bit hash.
    RecordField{"prompt_hash",
                [](const stats::RequestRecord& r, const RecordContext& /*ctx*/) -> FieldValue {
                    return workload::to_hex(r.prompt_hash);
                }},
    // When the request was scheduled and when it completed (any outcome; absent if truncated), in
    // ms from the start of the measurement window: what the HTML report's timelines are built from.
    RecordField{"t_ms",
                [](const stats::RequestRecord& r, const RecordContext& ctx) -> FieldValue {
                    return millis_since_window_start(r.scheduled, ctx);
                }},
    RecordField{"end_ms",
                [](const stats::RequestRecord& r, const RecordContext& ctx) -> FieldValue {
                    return millis_since_window_start(r.completed, ctx);
                }},
};

}  // namespace tokstress::report
