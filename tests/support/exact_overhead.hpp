#pragma once

// The client's overhead against the mock, computed exactly from the per-request records instead
// of from the summary's histogram p50, whose 3 significant figures make it move in steps (0.262 ms
// at a 500 ms TTFT). Used by the accuracy tests and bench_e2e_overhead (docs/design.md 5, "Exact
// overhead").

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "tokstress/report/reporter.hpp"
#include "tokstress/stats/record.hpp"
#include "tokstress/time.hpp"

namespace tokstress::test {

/// Median overheads of the measured requests; unset when no request had the value.
struct ExactOverhead {
    std::optional<Duration> ttft;  ///< median of ttft() - configured TTFT
    std::optional<Duration> tpot;  ///< median of tpot() - configured ITL
    std::size_t ttft_samples = 0;
    std::size_t tpot_samples = 0;
};

/// Median of `values` (reordered); with an even count, the mean of the two middle values.
[[nodiscard]] inline std::optional<Duration> median(std::vector<Duration>& values) {
    if (values.empty()) {
        return std::nullopt;
    }
    const auto mid = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::nth_element(values.begin(), mid, values.end());
    if (values.size() % 2 == 1) {
        return *mid;
    }
    const auto lower = *std::max_element(values.begin(), mid);
    return lower + (*mid - lower) / 2;
}

/// Over the requests the summary measures: warm-up excluded, and only those with the value
/// (`ttft()` and `tpot()` are unset for failed, truncated and token-less requests, and `tpot()`
/// also below 2 output tokens).
[[nodiscard]] inline ExactOverhead exact_overhead(std::span<const stats::RequestRecord> records,
                                                  Duration configured_ttft,
                                                  Duration configured_itl) {
    std::vector<Duration> ttft;
    std::vector<Duration> tpot;
    ttft.reserve(records.size());
    tpot.reserve(records.size());
    for (const auto& rec : records) {
        if (rec.warmup) {
            continue;
        }
        if (const auto t = rec.ttft()) {
            ttft.push_back(*t - configured_ttft);
        }
        if (const auto t = rec.tpot()) {
            tpot.push_back(*t - configured_itl);
        }
    }
    ExactOverhead out;
    out.ttft_samples = ttft.size();
    out.tpot_samples = tpot.size();
    out.ttft = median(ttft);
    out.tpot = median(tpot);
    return out;
}

/// A reporter that keeps a copy of the records the run ends with, for `exact_overhead`.
class RecordingReporter : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> records) override {
        records_.assign(records.begin(), records.end());
    }

    [[nodiscard]] std::span<const stats::RequestRecord> records() const noexcept {
        return records_;
    }

private:
    std::vector<stats::RequestRecord> records_;
};

}  // namespace tokstress::test
