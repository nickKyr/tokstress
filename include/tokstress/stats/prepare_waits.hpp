#pragma once

#include <algorithm>
#include <cstdint>

#include "tokstress/time.hpp"

namespace tokstress::stats {

/// How often and how long a worker had no prepared request to send and waited for one. The wait
/// blocks its event loop: it delays the tokens of every stream on that worker, not just the next
/// request.
struct PrepareWaits {
    std::uint64_t count = 0;
    Duration total{};
    Duration longest{};

    void record(Duration waited) noexcept {
        ++count;
        total += waited;
        longest = std::max(longest, waited);
    }
    void merge_from(const PrepareWaits& other) noexcept {
        count += other.count;
        total += other.total;
        longest = std::max(longest, other.longest);
    }
};

}  // namespace tokstress::stats
