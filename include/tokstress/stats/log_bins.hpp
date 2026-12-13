#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

namespace tokstress::stats {

/// One bin of a histogram of times: `[lo_ms, hi_ms)` and how many values fell in it.
struct HistogramBin {
    double lo_ms = 0.0;
    double hi_ms = 0.0;
    std::uint64_t count = 0;

    bool operator==(const HistogramBin&) const = default;
};

/// Log-spaced bins of times in ms, with edges at powers of 2^(1/n) ms for n = `per_octave` (1, 2,
/// 4, 8, 16 or 32 bins per factor of 2). Bin i is [2^(i/n), 2^((i+1)/n)) ms.
///
/// No floating-point library function is involved (`frexp` and a table of the 32 constants
/// 2^(j/32) instead of `log2`/`exp2`), so a value lands in the same bin, and the edges have the
/// same bits, on every platform: the HTML report's data and its golden files do not depend on the
/// C library. Times below 1 us, including zero, count as 1 us.
inline constexpr double kMinBinnedMs = 0.001;

[[nodiscard]] std::int32_t log_bin_index(double ms, int per_octave) noexcept;
[[nodiscard]] double log_bin_edge(std::int32_t index, int per_octave) noexcept;

/// The most bins a distribution gets, however wide its range (`LogBinner::bins`).
inline constexpr std::size_t kMaxBins = 200;

/// Collects times into bins of 8 per factor of 2, and returns them with as many per factor of 2
/// (8, 4, 2 or 1) as keep them within `max_bins`. The coarser bins are unions of the finer ones,
/// so coarsening is exact. Memory: one entry per distinct fine bin (a few hundred at most).
class LogBinner {
public:
    static constexpr int kFinePerOctave = 8;

    void add(double ms, std::uint64_t count = 1) {
        if (count > 0) {
            fine_[log_bin_index(ms, kFinePerOctave)] += count;
        }
    }
    [[nodiscard]] bool empty() const noexcept { return fine_.empty(); }

    /// From the first to the last non-empty bin, empty bins between them included.
    [[nodiscard]] std::vector<HistogramBin> bins(std::size_t max_bins = kMaxBins) const;

private:
    std::map<std::int32_t, std::uint64_t> fine_;
};

}  // namespace tokstress::stats
