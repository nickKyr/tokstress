#pragma once

#include <random>

#include "tokstress/config.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::workload {

/// Generates prompts of random words, unique from the first word on, sized to the configured
/// input-token distribution
/// (~4 characters/token - a sizing approximation only, documented in the README; reported token
/// metrics always come from `usage` or delta counting, never from this heuristic). The output
/// length distribution sets `max_output_tokens`. Seeded per worker (`mix_seed()`) so a run
/// is reproducible (docs/design.md 2.2).
class SyntheticWorkload final : public WorkloadSource {
public:
    SyntheticWorkload(LengthDistribution input_len, LengthDistribution output_len,
                      std::uint64_t seed)
        : input_len_(input_len), output_len_(output_len), rng_(seed) {}

    [[nodiscard]] GeneratedRequest next(std::uint64_t seq) override;
    [[nodiscard]] bool is_deterministic() const override { return true; }

private:
    LengthDistribution input_len_;
    LengthDistribution output_len_;
    std::mt19937_64 rng_;
};

}  // namespace tokstress::workload
