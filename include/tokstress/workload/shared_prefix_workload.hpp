#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "tokstress/workload/workload_source.hpp"

namespace tokstress::workload {

/// Decorator (not a parallel copy of the generator logic) that prepends a byte-identical system
/// prompt per group to whatever `inner` generates, to exercise prefix caching. Builds `groups`
/// distinct random prompts of `prefix_tokens` tokens once at construction, from `seed` and the
/// group alone, so every worker builds the same ones; `next(seq)` assigns
/// `seq % groups` deterministically, so the acceptance criterion ("identical system prompts
/// within a group") holds by construction (docs/design.md 2.2).
class SharedPrefixWorkload final : public WorkloadSource {
public:
    SharedPrefixWorkload(std::unique_ptr<WorkloadSource> inner, std::uint32_t groups,
                         std::uint32_t prefix_tokens, std::uint64_t seed = 42);

    [[nodiscard]] GeneratedRequest next(std::uint64_t seq) override;
    [[nodiscard]] bool is_deterministic() const override { return inner_->is_deterministic(); }

private:
    std::unique_ptr<WorkloadSource> inner_;
    std::vector<std::string> prefixes_;
};

}  // namespace tokstress::workload
