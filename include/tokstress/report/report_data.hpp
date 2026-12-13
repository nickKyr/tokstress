#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "tokstress/config.hpp"
#include "tokstress/engine/sweep_runner.hpp"
#include "tokstress/error.hpp"
#include "tokstress/report/platform.hpp"
#include "tokstress/stats/record.hpp"
#include "tokstress/stats/summary.hpp"
#include "tokstress/time.hpp"

// The data of the HTML report (docs/design.md section 10.3): one JSON object, built after the run
// from what tokstress already has. No HTML here.

namespace tokstress::report {

/// Bump whenever the layout of the report data changes.
inline constexpr int kReportSchemaVersion = 1;

/// One request as the report sees it, in ms from the start of the measurement window: the same
/// numbers raw.jsonl has, so that a page built at the end of a run and one rebuilt from the files
/// are computed from identical values.
struct ReportRecord {
    std::optional<double> t_ms{};    ///< scheduled; absent in results from before 0.5.0
    std::optional<double> end_ms{};  ///< completed; absent if truncated
    double schedule_delay_ms = 0.0;
    double connection_wait_ms = 0.0;
    bool warmup = false;
    bool truncated = false;
    ErrorKind error = ErrorKind::None;
    std::optional<double> ttft_ms{};  ///< successful requests only, as in raw.jsonl
    std::optional<double> tpot_ms{};
    std::optional<double> e2e_ms{};
    std::uint64_t output_tokens = 0;

    [[nodiscard]] bool succeeded() const noexcept { return error == ErrorKind::None && !truncated; }
    /// When it was sent: `schedule_delay` is `sent - scheduled - connection_wait`.
    [[nodiscard]] std::optional<double> sent_ms() const noexcept {
        if (!t_ms) {
            return std::nullopt;
        }
        return *t_ms + schedule_delay_ms + connection_wait_ms;
    }
};

[[nodiscard]] ReportRecord to_report_record(const stats::RequestRecord& record,
                                            TimePoint window_start);

/// Calls its argument once for every request, in the same order each time. The report calls it
/// twice, so records are read in place (or streamed from a file) and never copied.
using RecordVisitor = std::function<void(const std::function<void(const ReportRecord&)>&)>;

/// A visitor over records in memory, at the end of a run.
[[nodiscard]] RecordVisitor visit_records(std::span<const stats::RequestRecord> records,
                                          TimePoint window_start);

/// What the page says about itself.
struct PageInfo {
    std::string generated_at{};  ///< UTC, ISO 8601: the only value that differs between two builds
    std::string generator{};     ///< "tokstress 0.5.0": the tokstress that built the page
    Platform platform = kPlatform;  ///< for the remedies in the warnings
};

/// For a sweep level's page: which level it is and where the sweep's page is.
struct SweepStepLink {
    std::size_t step = 0;  ///< from 1
    double level = 0.0;
    std::string sweep_page{};  ///< relative: "../report.html"
};

struct RunReportInput {
    const RunConfig& config;
    const stats::RunSummary& summary;
    std::string_view config_toml{};  ///< the run's config.toml; empty if missing
    PageInfo page{};
    std::optional<SweepStepLink> sweep_step{};
    RecordVisitor records{};  ///< empty: no per-request data (a summary-only page)
};

/// The embedded data of a run's page.
[[nodiscard]] nlohmann::json build_run_report(const RunReportInput& input);

/// The embedded data of a sweep's page. `complete` is false while the sweep is still running (or
/// was interrupted): the conclusion then says how many levels ran.
[[nodiscard]] nlohmann::json build_sweep_report(const engine::SweepResult& result,
                                                const RunConfig& base, std::string_view config_toml,
                                                const PageInfo& page, bool complete);

// ---- the timeline rules, exposed for their tests

/// Per bucket, the fewest successful requests that p90 and p99 are plotted from (p50: 1).
inline constexpr std::uint64_t kP90MinSamples = 10;
inline constexpr std::uint64_t kP99MinSamples = 100;
/// The most buckets a timeline gets; the fewest it is cut to when requests are scarce; and the
/// requests per bucket it aims for on average, so that p50 and p90 have samples to come from.
inline constexpr std::int64_t kMaxBuckets = 1000;
inline constexpr std::int64_t kMinBuckets = 10;
inline constexpr std::uint64_t kRequestsPerBucket = 20;

/// The bucket size in ms for a timeline from `first_ms` to `last_ms` with `requests` scheduled in
/// it (docs/design.md 10.4). Sizes are 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 30, 60, 120, 300, 600, ...
/// s, at most 1,000 buckets, and at least 1 s for spans of 20 s or more. Of these: the smallest
/// with at least 20 requests per bucket on average; but if that leaves fewer than 10 buckets, the
/// largest that still has 10 (the smallest allowed if none has). Buckets are aligned to the
/// window's start, so none straddles the end of the warm-up.
[[nodiscard]] std::int64_t timeline_bucket_ms(double first_ms, double last_ms,
                                              std::uint64_t requests);

}  // namespace tokstress::report
