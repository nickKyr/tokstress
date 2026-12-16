#pragma once

#include <cstdint>
#include <string>

namespace tokstress::engine {

/// The run-time limit on the prompts of the requests in flight (open loop): half of the memory
/// available, less the prompts the run holds anyway. Made by `make_prompt_limit()`.
struct PromptLimit {
    std::uint64_t bytes = 0;      ///< 0: no limit
    std::uint64_t available = 0;  ///< the memory available, for the message
    std::uint64_t certain = 0;    ///< what the run holds anyway, for the message
    std::string load;             ///< what the server fell behind, e.g. "--rate 50"
    std::string lower;            ///< what to lower, e.g. "--rate or --input-mean/--input-spread"
};

/// Why the run was aborted, once `requests` in flight held `bytes` of prompts above `limit`.
[[nodiscard]] std::string prompt_limit_reason(const PromptLimit& limit, std::uint64_t requests,
                                              std::uint64_t bytes);

}  // namespace tokstress::engine
