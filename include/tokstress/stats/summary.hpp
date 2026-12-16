#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "tokstress/error.hpp"
#include "tokstress/stats/log_bins.hpp"
#include "tokstress/stats/percentiles.hpp"
#include "tokstress/stats/prepare_waits.hpp"
#include "tokstress/time.hpp"

namespace tokstress::stats {

/// The fully-aggregated result of a run: everything the reporters write to stdout/JSON/CSV.
struct RunSummary {
    std::uint64_t total_requests = 0;  ///< measured requests: warm-up excluded
    std::uint64_t succeeded = 0;
    std::uint64_t truncated = 0;  ///< still in flight at the drain deadline; counted, not timed
    std::map<ErrorKind, std::uint64_t> errors_by_kind;
    std::map<std::uint16_t, std::uint64_t> http_errors_by_status;  ///< breakdown of `HttpError`
    /// Failures of warm-up requests, by kind and by HTTP status. Not statistics (warm-up is
    /// excluded from all of those, and from the reports): only to diagnose a run that failed, which
    /// may have aborted before warm-up ended.
    std::map<ErrorKind, std::uint64_t> warmup_errors_by_kind;
    std::map<std::uint16_t, std::uint64_t> warmup_http_errors_by_status;
    std::uint64_t retries = 0;  ///< stale keep-alive connections retried; not errors by themselves
    bool precise_timers = false;  ///< `--precise-timers` was on; not comparable to runs without
    std::uint64_t seed = 0;       ///< the seed the run used, to repeat it
    bool seed_random = false;     ///< `seed` was drawn because no `--seed` was given
    bool shared_prefix = false;   ///< `--prefix-groups` was on: cached prompts are expected
    /// Start of the measurement window (t0 + warm-up), for the per-request times relative to it in
    /// raw.jsonl and report.csv. Not in summary.json; the epoch if unknown.
    TimePoint window_start{};
    /// The measured time: `duration`, or less if the run aborted (summary.json: `measured_s`).
    Duration window{};
    std::string tokstress_version;            ///< the tokstress that ran it
    std::string platform;                     ///< where it ran: "macOS arm64", "Linux x86_64", ...
    std::optional<std::string> abort_reason;  ///< set if the run stopped early on errors
    /// The `Location` of a redirect the server answered with (one of them, if several), made
    /// printable; nullopt if there was none, or no 3xx had a `Location`.
    std::optional<std::string> redirect_location;

    Percentiles ttft;
    Percentiles tpot;
    Percentiles itl;
    /// The ITL histogram as at most `kMaxBins` log-spaced bins (`LogBinner`), for the HTML report.
    std::vector<HistogramBin> itl_bins;
    Percentiles e2e;
    Percentiles schedule_delay;  ///< client-health signal

    /// Time queued for a connection (--max-connections) or to connect (--connect-concurrency), over
    /// all measured requests (zero for those that did not wait). Part of TTFT and E2E.
    Percentiles connection_wait;
    Percentiles pool_wait;               ///< the --max-connections part of it
    Percentiles connect_turn_wait;       ///< the --connect-concurrency part of it
    std::uint64_t connection_waits = 0;  ///< requests that had to wait

    /// Waits for a request to be prepared, over all workers and measured requests.
    PrepareWaits prepare_waits;
    /// Share of the measured time (0-1) that those waits blocked the worst worker's event loop.
    double worst_worker_blocked_share = 0.0;

    double requests_per_s = 0.0;   ///< succeeded requests only
    double attempted_per_s = 0.0;  ///< every measured request
    double output_tokens_per_s = 0.0;
    std::uint64_t output_tokens_total = 0;
    std::uint64_t prompt_tokens_total = 0;

    /// Per-request token means over succeeded requests. `mean_prompt_tokens` is nullopt when no
    /// request reported `usage` (prompt size is only known from the server); the output mean is
    /// estimated when `tokens_estimated` is set. `mean_max_output_tokens` is the mean `max_tokens`
    /// cap that was requested, so "stopped early" is visible at a glance next to the output mean.
    std::optional<double> mean_prompt_tokens;
    /// Over the `cache_reported` succeeded requests whose server reported cached prompt tokens;
    /// nullopt if none (the share also if their prompt size is unknown).
    std::uint64_t cache_reported = 0;
    std::optional<double> mean_cached_prompt_tokens;
    std::optional<double> cached_prompt_share;  ///< of their prompt tokens, 0-1
    double mean_output_tokens = 0.0;
    std::optional<double> mean_max_output_tokens;

    /// Succeeded requests by `RequestRecord::effective_finish_reason()`.
    std::uint64_t finished_stop = 0;     ///< model stopped on its own, before the cap
    std::uint64_t finished_length = 0;   ///< hit the `max_tokens` cap
    std::uint64_t finished_other = 0;    ///< any other reported reason
    std::uint64_t finished_unknown = 0;  ///< not reported and not inferable

    /// Share of measured requests that succeeded AND met every SLO; nullopt when no SLO is
    /// configured, because "100% of requests met no thresholds" says nothing.
    std::optional<double> goodput;
    bool tokens_estimated = false;  ///< true if any measured record fell back to counting deltas

    /// The client sends late enough (p50 > 1 ms) that it is measuring itself.
    [[nodiscard]] bool sends_late() const noexcept {
        return schedule_delay.count > 0 && schedule_delay.p50 > std::chrono::milliseconds(1);
    }
    /// The same for waiting for a turn to connect. Not if nothing succeeded: requests queueing to
    /// connect to an unreachable server are not the client's fault.
    [[nodiscard]] bool waits_to_connect() const noexcept {
        return succeeded > 0 && connect_turn_wait.count > 0 &&
               connect_turn_wait.p50 > std::chrono::milliseconds(1);
    }
    /// Waiting for one of the `--max-connections` is what the user asked for: worth a note, but not
    /// a saturated client.
    [[nodiscard]] bool waits_for_free_connection() const noexcept {
        return pool_wait.count > 0 && pool_wait.p50 > std::chrono::milliseconds(1);
    }
    /// The largest `worst_worker_blocked_share` that is still fine. While a worker is blocked, the
    /// tokens of all its streams are read late: for more than 1% of the time, that can reach the
    /// p99s.
    static constexpr double kMaxBlockedShare = 0.01;

    /// Preparing requests cannot keep up with sending them on at least one worker.
    [[nodiscard]] bool waits_for_preparation() const noexcept {
        return worst_worker_blocked_share > kMaxBlockedShare;
    }
    [[nodiscard]] bool client_saturated() const noexcept {
        return sends_late() || waits_to_connect() || waits_for_preparation();
    }

    /// Cached share of the prompt above which unique prompts cannot explain it: the server had seen
    /// them before, most likely in a rerun with the same seed.
    static constexpr double kSeenBeforeShare = 0.8;

    /// TTFT is optimistic: the server answered most prompts from its cache although they were
    /// meant to be new to it. Never with `--prefix-groups`, where cache hits are the point.
    [[nodiscard]] bool prompts_seen_before() const noexcept {
        return !shared_prefix && cached_prompt_share && *cached_prompt_share >= kSeenBeforeShare;
    }

    [[nodiscard]] std::uint64_t error_count() const noexcept {
        std::uint64_t total = 0;
        for (const auto& [kind, count] : errors_by_kind) {
            total += count;
        }
        return total;
    }

    /// Const-safe lookup (`errors_by_kind[k]` would require a non-const map, and `.at()` would
    /// throw for a kind that never occurred): returns 0 for any kind not present.
    [[nodiscard]] std::uint64_t errors_of(ErrorKind kind) const noexcept {
        const auto it = errors_by_kind.find(kind);
        return it == errors_by_kind.end() ? 0 : it->second;
    }

    /// Requests that hit any time limit. They have no latency samples, so the latencies look better
    /// than they were (survivorship bias).
    [[nodiscard]] std::uint64_t timed_out() const noexcept {
        std::uint64_t total = 0;
        for (const auto& [kind, count] : errors_by_kind) {
            total += is_timeout(kind) ? count : 0;
        }
        return total;
    }

    [[nodiscard]] double timed_out_rate() const noexcept {
        return total_requests == 0
                   ? 0.0
                   : static_cast<double>(timed_out()) / static_cast<double>(total_requests);
    }

    [[nodiscard]] double error_rate() const noexcept {
        return total_requests == 0
                   ? 0.0
                   : static_cast<double>(error_count()) / static_cast<double>(total_requests);
    }
};

}  // namespace tokstress::stats
