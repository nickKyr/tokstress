#include "tokstress/workload/synthetic_workload.hpp"

#include "tokstress/workload/length_distribution.hpp"
#include "tokstress/workload/random_text.hpp"

namespace tokstress::workload {

GeneratedRequest SyntheticWorkload::next(std::uint64_t /*seq*/) {
    const std::uint32_t input_tokens = sample_length(input_len_, rng_);
    const std::uint32_t output_tokens = sample_length(output_len_, rng_);

    GeneratedRequest req;
    req.messages.push_back(
        ChatMessage{"user", make_random_text(std::size_t{input_tokens} * 4, rng_)});
    req.max_output_tokens = output_tokens;
    return req;
}

}  // namespace tokstress::workload
