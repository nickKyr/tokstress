#include "tokstress/workload/shared_prefix_workload.hpp"

#include <fmt/format.h>

#include <stdexcept>

#include "tokstress/workload/lorem_corpus.hpp"

namespace tokstress::workload {

SharedPrefixWorkload::SharedPrefixWorkload(std::unique_ptr<WorkloadSource> inner,
                                           std::uint32_t groups, std::uint32_t prefix_tokens)
    : inner_(std::move(inner)) {
    if (groups == 0) {
        throw std::invalid_argument("SharedPrefixWorkload requires groups > 0");
    }
    prefixes_.reserve(groups);
    for (std::uint32_t g = 0; g < groups; ++g) {
        // The group marker makes prefixes distinct *across* groups while every request within a
        // group gets the exact same bytes, which is what the mock server's /__stats check verifies.
        const std::string marker = fmt::format("[shared-prefix-group-{}] ", g);
        prefixes_.push_back(make_filler_text(static_cast<std::size_t>(prefix_tokens) * 4, marker));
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
