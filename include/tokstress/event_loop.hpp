#pragma once

#include <asio.hpp>
#include <optional>

#include "tokstress/time.hpp"

namespace tokstress {

/// How long before a deadline `run_precise` stops sleeping: longer than the ~1 ms by which macOS
/// wakes sleeping threads late.
inline constexpr Duration kDefaultSpin = std::chrono::milliseconds(2);

/// Runs `io` until it is stopped or out of work, like `io.run()`, but polls instead of sleeping for
/// the last `spin` before each deadline, so that timers expiring there fire on time.
/// `next_deadline()` returns the nearest one (or nullopt) and is called on this thread. Polling
/// serves every other handler too, so it starves nothing; it costs CPU, not latency.
template <class NextDeadline>
void run_precise(asio::io_context& io, Duration spin, NextDeadline next_deadline) {
    while (!io.stopped()) {
        const std::optional<TimePoint> deadline = next_deadline();
        if (!deadline || spin <= Duration::zero()) {
            io.run_one();
        } else if (tokstress::now() < *deadline - spin) {
            io.run_one_until(*deadline - spin);
        } else {
            io.poll();
        }
    }
}

}  // namespace tokstress
