#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>

#include "tokstress/config.hpp"

namespace tokstress::workload {

/// Samples a token count from a configured `LengthDistribution`, always clamped into
/// `[min_tokens, max_tokens]` and at least 1. Pure function of the distribution and the RNG
/// state, so it is deterministic for a given seed (unit-tested directly in test_workload.cpp).
[[nodiscard]] inline std::uint32_t sample_length(const LengthDistribution& dist,
                                                 std::mt19937_64& rng) {
    double raw = dist.mean;  // Fixed
    // A spread of 0 (or below, should validate() have been skipped) is a fixed length: the
    // distributions require a > b (uniform) and a standard deviation above 0 (normal).
    const LengthDistKind kind = dist.spread > 0.0 ? dist.kind : LengthDistKind::Fixed;
    switch (kind) {
        case LengthDistKind::Fixed:
            break;
        case LengthDistKind::Uniform: {
            std::uniform_real_distribution<double> u(dist.mean - dist.spread,
                                                     dist.mean + dist.spread);
            raw = u(rng);
            break;
        }
        case LengthDistKind::Normal: {
            std::normal_distribution<double> n(dist.mean, dist.spread);
            raw = n(rng);
            break;
        }
    }
    if (!std::isfinite(raw)) {
        raw = 1.0;  // only without validate(): a NaN must not reach the cast below
    }
    const double rounded = std::round(raw);
    const double clamped = std::clamp(rounded, static_cast<double>(dist.min_tokens),
                                      static_cast<double>(dist.max_tokens));
    return static_cast<std::uint32_t>(std::max(1.0, clamped));
}

}  // namespace tokstress::workload
