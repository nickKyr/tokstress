#include "tokstress/stats/log_bins.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace tokstress::stats {

namespace {

/// 2^(j/32) for j = 0..31, rounded to the nearest double. Constants, not `exp2()`, so every
/// platform has the same bits.
constexpr std::array<double, 32> kPow2Over32{
    1.0,
    1.0218971486541166,
    1.0442737824274138,
    1.0671404006768237,
    1.0905077326652577,
    1.1143867425958924,
    1.1387886347566916,
    1.1637248587775775,
    1.189207115002721,
    1.215247359980469,
    1.241857812073484,
    1.2690509571917332,
    1.2968395546510096,
    1.3252366431597413,
    1.3542555469368927,
    1.383909881963832,
    // An entry of the 2^(k/32) table, written like its neighbours.
    // NOLINTNEXTLINE(modernize-use-std-numbers)
    1.4142135623730951,
    1.4451808069770467,
    1.4768261459394993,
    1.5091644275934228,
    1.5422108254079407,
    1.5759808451078865,
    1.6104903319492543,
    1.645755478153965,
    1.681792830507429,
    1.718619298122478,
    1.7562521603732995,
    1.7947090750031072,
    1.8340080864093424,
    1.8741676341103,
    1.9152065613971474,
    1.9571441241754002,
};

/// Rounds towards minus infinity, unlike `/`.
[[nodiscard]] constexpr std::int32_t floor_div(std::int32_t a, std::int32_t b) noexcept {
    return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0);
}

[[nodiscard]] constexpr std::int32_t floor_mod(std::int32_t a, std::int32_t b) noexcept {
    return a - floor_div(a, b) * b;
}

[[nodiscard]] constexpr bool valid_per_octave(int n) noexcept {
    return n == 1 || n == 2 || n == 4 || n == 8 || n == 16 || n == 32;
}

}  // namespace

std::int32_t log_bin_index(double ms, int per_octave) noexcept {
    if (!valid_per_octave(per_octave)) {
        per_octave = LogBinner::kFinePerOctave;
    }
    if (!(ms >= kMinBinnedMs)) {  // also NaN
        ms = kMinBinnedMs;
    }
    int exponent = 0;
    const double mantissa = 2.0 * std::frexp(ms, &exponent);  // in [1, 2): ms = mantissa * 2^(e-1)
    const auto* const above = std::upper_bound(kPow2Over32.begin(), kPow2Over32.end(), mantissa);
    const auto j = static_cast<std::int32_t>(above - kPow2Over32.begin()) - 1;
    const std::int32_t fine = (exponent - 1) * 32 + j;
    return floor_div(fine, 32 / per_octave);
}

double log_bin_edge(std::int32_t index, int per_octave) noexcept {
    if (!valid_per_octave(per_octave)) {
        per_octave = LogBinner::kFinePerOctave;
    }
    const std::int32_t octave = floor_div(index, per_octave);
    // Both factors are below 32, so the product cannot overflow.
    // NOLINTNEXTLINE(bugprone-misplaced-widening-cast)
    const auto j = static_cast<std::size_t>(floor_mod(index, per_octave) * (32 / per_octave));
    return std::ldexp(kPow2Over32[j], octave);
}

std::vector<HistogramBin> LogBinner::bins(std::size_t max_bins) const {
    std::vector<HistogramBin> out;
    if (fine_.empty() || max_bins == 0) {
        return out;
    }
    int per_octave = kFinePerOctave;
    std::int32_t first = 0;
    std::int32_t last = 0;
    while (true) {
        const std::int32_t group = kFinePerOctave / per_octave;
        first = floor_div(fine_.begin()->first, group);
        last = floor_div(fine_.rbegin()->first, group);
        // Last >= first, so the count is positive and small.
        // NOLINTNEXTLINE(bugprone-misplaced-widening-cast,modernize-use-integer-sign-comparison)
        if (static_cast<std::size_t>(last - first + 1) <= max_bins || per_octave == 1) {
            break;
        }
        per_octave /= 2;
    }
    const std::int32_t group = kFinePerOctave / per_octave;
    std::vector<std::uint64_t> counts(static_cast<std::size_t>(last - first + 1), 0);
    for (const auto& [fine, count] : fine_) {
        counts[static_cast<std::size_t>(floor_div(fine, group) - first)] += count;
    }
    // Wider than max_bins octaves even at 1 per octave (over 2^200 ms): keep the first ones.
    if (counts.size() > max_bins) {
        counts.resize(max_bins);
    }
    out.reserve(counts.size());
    for (std::size_t k = 0; k < counts.size(); ++k) {
        const auto index = first + static_cast<std::int32_t>(k);
        out.push_back(
            {log_bin_edge(index, per_octave), log_bin_edge(index + 1, per_octave), counts[k]});
    }
    return out;
}

}  // namespace tokstress::stats
