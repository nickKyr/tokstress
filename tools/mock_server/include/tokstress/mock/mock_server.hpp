#pragma once

#include <asio.hpp>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "tokstress/event_loop.hpp"
#include "tokstress/time.hpp"

namespace tokstress::mock {

/// Default delays/behaviour for every request; overridden per request by a `"mock": {...}`
/// object in the request body.
struct MockConfig {
    Duration ttft = std::chrono::milliseconds(50);
    Duration itl = std::chrono::milliseconds(10);
    Duration ttft_jitter = Duration::zero();
    Duration itl_jitter = Duration::zero();
    /// Apply jitter only this long after `start()` (zero == always). Staggers streams that would
    /// otherwise stay in lockstep, while later responses get exact delays.
    Duration jitter_duration = Duration::zero();
    /// Poll instead of sleeping this long before each token deadline: kernel timers can be 1 ms
    /// late. Zero == plain timers.
    Duration spin = kDefaultSpin;
    std::uint32_t output_tokens = 16;
    int error_status = 0;  ///< 0 == never inject an HTTP error
    double error_probability = 0.0;
    std::string retry_after;  ///< sent as `Retry-After` with injected errors, unless empty
    Duration error_duration = Duration::zero();  ///< inject only this long (zero == always)
    std::uint32_t disconnect_after_tokens = 0;   ///< 0 == never disconnect mid-stream
    bool stall = false;                          ///< never respond (for timeout tests)
    bool include_usage = true;
    /// Sent as `usage.prompt_tokens_details.cached_tokens` / llama.cpp's `timings.cache_n` (next to
    /// `prompt_n`) in the final chunk.
    std::optional<std::uint32_t> cached_tokens;
    std::optional<std::uint32_t> timings_cache_n;
    bool record_prompts = false;      ///< keep `ReceivedRequest::prompt` and `body`
    bool record_slot_events = false;  ///< keep `MockServer::slot_events()` (for tests)
    /// Send a final chunk with `finish_reason` ("length" if the request's `max_tokens` capped the
    /// output, else "stop"), as real servers do. Output is always capped at `max_tokens`.
    bool send_finish_reason = true;

    /// Send a role-only delta right after the headers, before the `ttft` delay (chat only).
    bool send_role_chunk = false;
    /// Stream the first N of `output_tokens` as `reasoning_content` deltas (chat only).
    std::uint32_t reasoning_tokens = 0;
    /// Put running `usage` in every content chunk, like vLLM's continuous_usage_stats.
    bool continuous_usage = false;

    /// Length of the listen queue; the kernel caps it (Linux: net.core.somaxconn, usually 4096;
    /// macOS: kern.ipc.somaxconn, 128).
    int listen_backlog = 4096;
    /// Listen on the IPv6 loopback, ::1, instead of 127.0.0.1; `base_url()` then has `[::1]`.
    /// Server-wide only. `start()` throws where there is no IPv6 loopback.
    bool ipv6 = false;

    // --- connection faults (server-wide only) ---
    /// Close a keep-alive connection that has been idle this long, like llama.cpp's 5 s
    /// (zero == never).
    Duration idle_timeout = Duration::zero();
    /// End the response cleanly after this many tokens, without finish_reason, usage or [DONE]
    /// (0 == never). Unlike `disconnect_after_tokens` the HTTP framing stays valid.
    std::uint32_t end_stream_after_tokens = 0;
    /// No chunked framing or Content-Length: the body ends when the connection closes.
    bool close_delimited = false;
    /// Read the request, then close the connection without sending a byte.
    bool close_before_response = false;
    /// If not empty: read the request, send exactly these bytes (status line, headers and body,
    /// framing included), then close. For tests of framing and of captured real responses.
    std::string raw_response;
    /// Send `raw_response` in pieces of this many bytes, 1 ms apart (0 == all at once), so that
    /// the client reads it in many small parts.
    std::size_t raw_piece_size = 0;

    /// For `slow_duration` after the server starts (`MockServer::start()`), every request uses
    /// `slow_ttft` instead of `ttft` (`slow_duration == Duration::zero()` disables this). Lets a
    /// test make the server slow only early in a run - matching the client's own time-based
    /// warm-up window directly, so there is no ordering mismatch between "the client's warm-up
    /// clock" and "the server's request count" the way a count-based ramp would have.
    Duration slow_duration = Duration::zero();
    Duration slow_ttft = std::chrono::seconds(1);

    /// At most this many requests generate at once, like llama.cpp's `--parallel` (0 ==
    /// unlimited). The rest wait in FIFO order after their headers, so their TTFT grows with the
    /// load: a server with a knee, for sweep tests. Server-wide only.
    std::uint32_t max_parallel = 0;
};

/// One accepted request, recorded for test assertions (`GET /__stats`).
struct ReceivedRequest {
    std::string model;
    bool has_system_prompt = false;
    std::size_t system_prompt_hash = 0;  ///< hash of the first "system" message, if any
    std::size_t message_count = 0;
    std::string prompt;  ///< last message (chat) or the prompt; see `record_prompts`
    std::string body;    ///< the raw request body; see `record_prompts`
    std::string head;    ///< request line and headers, as received; see `record_prompts`
};

/// How late the mock started sending first tokens: send time - (request received + configured
/// TTFT). Anything above this in a client's measured TTFT is client (or network) overhead.
struct SendDelay {
    std::size_t count = 0;
    Duration p50{};
    Duration p90{};
    Duration p99{};
    Duration max{};
};

/// One step of a request through the `MockConfig::max_parallel` slots. The mock's event loop is a
/// single thread, so the order of these events is the order they happened in: tests can check
/// causality without comparing clocks.
struct SlotEvent {
    enum class Kind {
        Arrived,   ///< the request asked for a slot
        Started,   ///< it got one, and its TTFT starts
        Finished,  ///< its response ended, and the slot went to the longest waiter or was freed
    } kind = Kind::Arrived;
    std::uint64_t request = 0;  ///< numbers the requests that asked for a slot, from 0
    bool waited = false;        ///< `Started` only: all slots were busy when it arrived
};

/// An OpenAI-compatible SSE mock server, built on the same Asio core as the client, so it can be
/// embedded in-process by tests (no port races, exact knowledge of its own configured delays).
/// Serves `POST /v1/chat/completions`, `POST /v1/completions`, and
/// `GET /__stats` / `GET /__send_delay` for test assertions.
class MockServer {
public:
    explicit MockServer(MockConfig default_config);
    ~MockServer();

    MockServer(const MockServer&) = delete;
    MockServer& operator=(const MockServer&) = delete;
    MockServer(MockServer&&) = delete;
    MockServer& operator=(MockServer&&) = delete;

    /// Starts listening on an ephemeral port (or `port` if nonzero) and spawns its own thread.
    void start(unsigned short port = 0);
    void stop();

    [[nodiscard]] unsigned short port() const noexcept { return port_; }
    [[nodiscard]] std::string base_url() const;

    [[nodiscard]] std::vector<ReceivedRequest> received_requests() const;
    [[nodiscard]] SendDelay send_delay() const;
    /// Every slot event so far, in the order they happened; empty unless `max_parallel` and
    /// `record_slot_events` are set.
    [[nodiscard]] std::vector<SlotEvent> slot_events() const;
    /// Closes every open connection (with a reset) but keeps listening.
    void drop_connections();

    /// Connections accepted so far.
    [[nodiscard]] std::size_t accepted_connections() const noexcept {
        return accepted_connections_.load();
    }
    /// Most connections open at the same time so far.
    [[nodiscard]] std::size_t peak_connections() const noexcept { return peak_connections_.load(); }
    [[nodiscard]] std::size_t request_count() const noexcept { return request_count_.load(); }

private:
    void run_event_loop();
    /// Waits for `d`, polling for the last `MockConfig::spin` of it.
    asio::awaitable<void> token_delay(Duration d);
    /// Waits for one of `MockConfig::max_parallel` slots, in arrival order; returns the number
    /// `slot_events()` gives the request.
    asio::awaitable<std::uint64_t> acquire_slot();
    /// Hands request `request`'s slot to the longest waiter, or frees it.
    void release_slot(std::uint64_t request);
    void log_slot_event(SlotEvent event);
    asio::awaitable<void> accept_loop();
    asio::awaitable<void> serve_connection(asio::ip::tcp::socket socket);
    asio::awaitable<void> serve_connection_impl(asio::ip::tcp::socket& socket);

    MockConfig default_config_;
    /// Pending token deadlines; event-loop thread only. Declared before `io_context_`, whose
    /// destructor destroys suspended coroutines that still unregister themselves here.
    std::multiset<TimePoint> deadlines_;
    std::set<asio::ip::tcp::socket*> open_sockets_;  ///< likewise
    std::deque<asio::steady_timer*> slot_waiters_;   ///< likewise; requests waiting for a slot
    std::uint32_t active_streams_ = 0;               ///< slots in use; event-loop thread only
    std::uint64_t slot_requests_ = 0;                ///< requests that asked for a slot; likewise
    asio::io_context io_context_;
    std::unique_ptr<asio::ip::tcp::acceptor> acceptor_;
    std::thread thread_;
    unsigned short port_ = 0;
    TimePoint start_time_{};
    std::atomic<std::size_t> request_count_{0};
    std::atomic<std::size_t> accepted_connections_{0};
    std::atomic<std::size_t> peak_connections_{0};

    mutable std::mutex received_mutex_;
    std::vector<ReceivedRequest> received_;
    std::vector<Duration> send_delays_;   ///< guarded by `received_mutex_`
    std::vector<SlotEvent> slot_events_;  ///< likewise
};

}  // namespace tokstress::mock
