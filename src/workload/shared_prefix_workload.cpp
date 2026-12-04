#include "tokstress/workload/shared_prefix_workload.hpp"

#include <random>
#include <stdexcept>

#include "tokstress/workload/random_text.hpp"

namespace tokstress::workload {

namespace {
constexpr std::uint64_t kPrefixStream = 0x7072656669780000U;  ///< apart from the workers' prompts
}  // namespace

SharedPrefixWorkload::SharedPrefixWorkload(std::unique_ptr<WorkloadSource> inner,
                                           std::uint32_t groups, std::uint32_t prefix_tokens,
                                           std::uint64_t seed)
    : inner_(std::move(inner)) {
    if (groups == 0) {
        throw std::invalid_argument("SharedPrefixWorkload requires groups > 0");
    }
    prefixes_.reserve(groups);
    for (std::uint32_t g = 0; g < groups; ++g) {
        std::mt19937_64 rng(mix_seed(seed ^ kPrefixStream, g));
        prefixes_.push_back(make_random_text(std::size_t{prefix_tokens} * 4, rng));
    }
}

GeneratedRequest SharedPrefixWorkload::next(std::uint64_t seq) {
    const auto group = static_cast<std::uint32_t>(seq % prefixes_.size());
    GeneratedRequest req = inner_->next(seq);
    req.messages.insert(req.messages.begin(), ChatMessage{"system", prefixes_[group]});
    req.prefix_group = group + 1;  // 0 is reserved for "no group"
    return req;
}

}  // namespace tokstress::workload
