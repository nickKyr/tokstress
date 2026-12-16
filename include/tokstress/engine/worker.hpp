#pragma once

#include <algorithm>
#include <asio.hpp>
#include <asio/ssl.hpp>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "tokstress/arrival/arrival_process.hpp"
#include "tokstress/backend/backend_adapter.hpp"
#include "tokstress/config.hpp"
#include "tokstress/engine/request_preparer.hpp"
#include "tokstress/engine/run_control.hpp"
#include "tokstress/engine/stream_dumper.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/stats/recorder.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::engine {

/// How many requests a worker's `RequestPreparer` keeps ready (its depth, before the byte limit):
/// its share of `--concurrency` in closed loop, between 2 and 256; 64 in open loop.
[[nodiscard]] std::size_t prepared_ahead(LoadMode mode, unsigned per_worker_concurrency);

/// Everything a `Worker` needs that is shared across workers (read-only after construction, or
/// genuinely atomic).
struct WorkerSharedState {
    const RunConfig* config = nullptr;
    const backend::BackendAdapter* backend = nullptr;
    std::atomic<std::uint64_t>* next_seq = nullptr;  ///< handed out as requests are prepared
    RunControl* control = nullptr;                   ///< abort switch
    StreamDumper* dumper = nullptr;                  ///< `--dump-stream`; null == off
};

/// One shared-nothing worker: one `io_context`, one thread, its own connection pool, workload
/// source and arrival process. `run()` blocks until the worker's
/// io_context stops (duration elapsed, in-flight requests drained or the drain timeout passed).
class Worker {
public:
    Worker(std::uint16_t worker_id, WorkerSharedState shared,
           std::unique_ptr<workload::WorkloadSource> workload,
           std::unique_ptr<arrival::ArrivalProcess> arrival, const net::Endpoint& endpoint,
           std::size_t expected_requests, stats::LiveCounters& live_counters,
           unsigned per_worker_concurrency, unsigned per_worker_max_connections,
           std::size_t per_worker_connect_limit, std::shared_ptr<net::AddressBook> addresses);

    /// Starts preparing requests ahead of time; must precede `run()`.
    void start_preparing();
    void wait_prepared();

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
    /// A closed-loop worker can be without slots (fewer streams than workers).
    [[nodiscard]] bool sends_requests() const noexcept {
        return shared_.config->mode != LoadMode::ClosedLoop || concurrency_ > 0;
    }
    asio::awaitable<void> drive_closed_loop();
    asio::awaitable<void> closed_loop_slot();
    asio::awaitable<void> drive_open_loop();
    asio::awaitable<void> watch_for_abort();
    void truncate_in_flight_and_stop();
    struct RequestResult {
        ErrorKind error = ErrorKind::None;
        std::optional<Duration> retry_after;  ///< from a 429 or 503
    };
    asio::awaitable<RequestResult> execute_one_request(PreparedRequest request, TimePoint scheduled,
                                                       bool warmup);
    asio::awaitable<void> execute_one_request_impl(const PreparedRequest& request,
                                                   stats::RequestRecord& rec,
                                                   std::optional<Duration>& retry_after);

    // The steps of `execute_one_request_impl`. What they take by reference lives in its frame, its
    // caller's or `recorder_`, and is valid whenever a step runs. No destructor in a step may use
    // it, `pool_` or `recorder_`: frames still suspended at shutdown are destroyed with
    // `io_context_`, after those two.
    struct Connection;
    struct ResponseDeadlines;
    struct StreamState;
    /// Waits for a connection and, if it is not open yet, for a turn to connect; sets `rec.sent`.
    /// Without a connection in time, `rec` has the error.
    asio::awaitable<Connection> acquire_connection(const ResponseDeadlines& deadlines,
                                                   stats::RequestRecord& rec);
    /// Connects unless already open. On failure, `rec` has the error and the client is released.
    asio::awaitable<void> connect_if_needed(const Connection& connection,
                                            stats::RequestRecord& rec);
    /// Sends the request and reads the response into `stream` and `rec`, up to `rec.completed`.
    /// Resends it once if a reused connection turns out to be closed. Releases the client only if
    /// it throws.
    asio::awaitable<net::HttpOutcome> send_and_stream(const net::HttpRequest& http,
                                                      const Connection& connection,
                                                      const ResponseDeadlines& deadlines,
                                                      StreamState& stream,
                                                      stats::RequestRecord& rec);
    /// Applies one SSE event to `stream` and `rec`, timestamping its token.
    void on_stream_event(std::string_view data, StreamState& stream,
                         stats::RequestRecord& rec) const;
    /// What went wrong with a response that has ended, if anything; `rec.error` comes first.
    [[nodiscard]] ErrorKind classify_response(const net::HttpOutcome& outcome,
                                              const StreamState& stream,
                                              const stats::RequestRecord& rec) const;
    /// Fills in the rest of `rec`, commits the ITL gaps of a success, releases the client and
    /// finishes the request.
    void finish_record(const Connection& connection, const net::HttpOutcome& outcome,
                       StreamState& stream, stats::RequestRecord& rec);
    /// Takes the request out of flight and counts its result.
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
    RequestPreparer preparer_;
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
