#pragma once

#include <hdr/hdr_histogram.h>

#include <cstdint>
#include <stdexcept>

namespace tokstress::stats {

/// RAII wrapper around HdrHistogram_c (vcpkg port `hdr-histogram`, CC0-1.0).
/// Tracks values from 1 ns to 5 minutes at 3 significant figures, which bounds
/// percentile error at 0.1% (the documented error bound referenced in the README). Values are
/// recorded in nanoseconds; callers convert at the edges, never inside the hot loop.
class Histogram {
public:
    Histogram() : Histogram(1, static_cast<std::int64_t>(5LL * 60 * 1'000'000'000), 3) {}

    Histogram(std::int64_t lowest_discernible_value, std::int64_t highest_trackable_value,
              int significant_figures) {
        struct hdr_histogram* raw = nullptr;
        if (hdr_init(lowest_discernible_value, highest_trackable_value, significant_figures,
                     &raw) != 0) {
            throw std::runtime_error("hdr_init failed");
        }
        handle_ = raw;
    }

    ~Histogram() {
        if (handle_ != nullptr) {
            hdr_close(handle_);
        }
    }

    Histogram(const Histogram&) = delete;
    Histogram& operator=(const Histogram&) = delete;

    Histogram(Histogram&& other) noexcept : handle_(other.handle_) { other.handle_ = nullptr; }
    Histogram& operator=(Histogram&& other) noexcept {
        if (this != &other) {
            if (handle_ != nullptr) {
                hdr_close(handle_);
            }
            handle_ = other.handle_;
            other.handle_ = nullptr;
        }
        return *this;
    }

    /// Records a value, clamping out-of-range values into the trackable range instead of
    /// dropping the sample (an outlier should still move the max/high percentiles).
    void record(std::int64_t value_ns) noexcept {
        // The clamp reads more plainly next to the capped record below.
        // NOLINTNEXTLINE(readability-use-std-min-max)
        if (value_ns < 1) {
            value_ns = 1;
        }
        // hdr_record_value() silently drops a value above highest_trackable_value; the capped
        // variant clamps it into range instead, which is what the doc comment above promises.
        hdr_record_value_capped(handle_, value_ns);
    }

    /// Merges `other`'s recorded values into this histogram. Used by Aggregator to combine the
    /// per-worker histograms after a run; never called on the hot path.
    void merge_from(const Histogram& other) { hdr_add(handle_, other.handle_); }

    [[nodiscard]] std::int64_t value_at_percentile(double percentile) const noexcept {
        return hdr_value_at_percentile(handle_, percentile);
    }

    /// Calls `fn(value_ns, count)` for every distinct recorded value, lowest first. After a run
    /// only.
    template <class Fn>
    // Called once per value, so it cannot be forwarded (moved from).
    // NOLINTNEXTLINE(cppcoreguidelines-missing-std-forward)
    void for_each_recorded(Fn&& fn) const {
        struct hdr_iter iter{};
        hdr_iter_recorded_init(&iter, handle_);
        while (hdr_iter_next(&iter)) {
            fn(iter.value, iter.count);
        }
    }

    [[nodiscard]] std::int64_t min() const noexcept { return hdr_min(handle_); }
    [[nodiscard]] std::int64_t max() const noexcept { return hdr_max(handle_); }
    [[nodiscard]] double mean() const noexcept { return hdr_mean(handle_); }
    [[nodiscard]] std::int64_t count() const noexcept { return hdr_total_count(handle_); }

private:
    struct hdr_histogram* handle_ = nullptr;
};

}  // namespace tokstress::stats
