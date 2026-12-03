#pragma once

#include <algorithm>
#include <asio.hpp>
#include <asio/ssl.hpp>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include "tokstress/arrival/arrival_process.hpp"
#include "tokstress/backend/backend_adapter.hpp"
#include "tokstress/config.hpp"
#include "tokstress/engine/run_control.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/stats/recorder.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::engine {

/// Everything a `Worker` needs that is shared across workers (read-only after construction, or
/// genuinely atomic - see docs/design.md 2.9).
struct WorkerSharedState {
    const RunConfig* config = nullptr;
    const backend::BackendAdapter* backend = nullptr;
    std::atomic<std::uint64_t>* next_seq = nullptr;
    RunControl* control = nullptr;  ///< abort switch
};

/// One shared-nothing worker: one `io_context`, one thread, its own connection pool, workload
/// source and arrival process (docs/design.md 2.1/2.9). `run()` blocks until the worker's
/// io_context stops (duration elapsed, in-flight requests drained or the drain timeout passed).
class Worker {
public:
    Worker(std::uint16_t worker_id, WorkerSharedState shared,
           std::unique_ptr<workload::WorkloadSource> workload,
           std::unique_ptr<arrival::ArrivalProcess> arrival, net::Endpoint endpoint,
           std::size_t expected_requests, stats::LiveCounters& live_counters,
           unsigned per_worker_concurrency, unsigned per_worker_max_connections,
           std::size_t per_worker_connect_limit, std::shared_ptr<net::AddressBook> addresses);

    /// Opens this worker's connections; blocks until done. Must return before `run()` is called.
    /// `opened` counts the connections opened by all workers.
    void prewarm(std::atomic<std::size_t>& opened);
    /// Runs the worker's io_context to completion; call from a dedicated thread. `t0` is the run
    /// start, common across all workers.
    void run(TimePoint t0);

    /// Connections `prewarm()` aims for.
    [[nodiscard]] std::size_t prewarm_target() const noexcept {
        const std::size_t n = std::max(1U, concurrency_);
        const std::size_t cap = pool_.max_connections();
        return cap == 0 ? n : std::min(n, cap);
    }
    [[nodiscard]] std::size_t open_connections() const noexcept { return pool_.open_connections(); }
    [[nodiscard]] std::optional<ErrorKind> prewarm_error() const noexcept { return prewarm_error_; }

    [[nodiscard]] const stats::WorkerRecorder& recorder() const noexcept { return recorder_; }

private:
    asio::awaitable<void> drive_closed_loop();
    asio::awaitable<void> closed_loop_slot();
    asio::awaitable<void> drive_open_loop();
    asio::awaitable<void> watch_for_abort();
    void truncate_in_flight_and_stop();
    /// Returns the request's outcome (`ErrorKind::None` on success).
    asio::awaitable<ErrorKind> execute_one_request(std::uint64_t seq, TimePoint scheduled,
                                                   bool warmup);
    asio::awaitable<void> execute_one_request_impl(std::uint64_t seq, TimePoint scheduled,
                                                   bool warmup, stats::RequestRecord& rec);
    void finish_request(stats::RequestRecord& rec);

    [[nodiscard]] bool is_warmup(TimePoint t) const noexcept {
        return t < t0_ + shared_.config->warmup;
    }
    [[nodiscard]] TimePoint stop_time() const noexcept {
        return t0_ + shared_.config->warmup + shared_.config->duration;
    }

    std::uint16_t worker_id_;
    TimePoint t0_{};
    std::optional<TimePoint> next_send_;  ///< open loop: the scheduled send being waited for
    std::optional<ErrorKind> prewarm_error_;
    WorkerSharedState shared_;
    std::unique_ptr<workload::WorkloadSource> workload_;
    std::unique_ptr<arrival::ArrivalProcess> arrival_;

    asio::io_context io_context_;
    std::unique_ptr<asio::ssl::context> ssl_ctx_;
    net::ConnectionPool pool_;
    stats::WorkerRecorder recorder_;
    stats::LiveCounters& live_;

    std::vector<stats::RequestRecord*> in_flight_;
    unsigned concurrency_;
};

}  // namespace tokstress::engine
