#include "tokstress/engine/worker.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>

#include "tokstress/engine/failure_backoff.hpp"
#include "tokstress/event_loop.hpp"
#include "tokstress/net/http1_client.hpp"
#include "tokstress/sse/sse_event_assembler.hpp"

namespace tokstress::engine {

namespace {
constexpr auto kPollInterval = std::chrono::milliseconds(2);
constexpr auto kAbortPollInterval = std::chrono::milliseconds(20);
constexpr std::uint32_t kMaxItlReserve = 4096;  ///< cap on the up-front ITL buffer, in gaps
}  // namespace

std::size_t prepared_ahead(LoadMode mode, unsigned per_worker_concurrency) {
    constexpr std::size_t kOpenLoopPrepared = 64;  ///< requests prepared ahead (open loop)
    constexpr std::size_t kMaxPrepared = 256;      ///< the same, closed loop
    return mode == LoadMode::ClosedLoop
               ? std::clamp<std::size_t>(per_worker_concurrency, 2, kMaxPrepared)
               : kOpenLoopPrepared;
}

Worker::Worker(std::uint16_t worker_id, WorkerSharedState shared,
               std::unique_ptr<workload::WorkloadSource> workload,
               std::unique_ptr<arrival::ArrivalProcess> arrival, const net::Endpoint& endpoint,
               std::size_t expected_requests, stats::LiveCounters& live_counters,
               unsigned per_worker_concurrency, unsigned per_worker_max_connections,
               std::size_t per_worker_connect_limit, std::shared_ptr<net::AddressBook> addresses)
    : worker_id_(worker_id),
      shared_(shared),
      preparer_(std::move(workload), *shared.backend, *shared.config, *shared.next_seq,
                prepared_ahead(shared.config->mode, per_worker_concurrency)),
      arrival_(std::move(arrival)),
      ssl_ctx_(endpoint.use_tls
                   ? std::make_unique<asio::ssl::context>(asio::ssl::context::tls_client)
                   : nullptr),
      pool_(io_context_.get_executor(), endpoint, ssl_ctx_.get(), per_worker_max_connections,
            per_worker_connect_limit, std::move(addresses), shared.config->max_idle),
      recorder_(expected_requests),
      live_(live_counters),
      concurrency_(per_worker_concurrency) {
    if (ssl_ctx_) {
        ssl_ctx_->set_default_verify_paths();
        ssl_ctx_->set_verify_mode(asio::ssl::verify_peer);
    }
}

void Worker::start_preparing() {
    if (sends_requests()) {
        preparer_.start();
    }
}

void Worker::wait_prepared() {
    if (sends_requests()) {
        preparer_.wait_full();
    }
}

void Worker::prewarm(std::atomic<std::size_t>& opened) {
    asio::co_spawn(
        io_context_,
        [this, &opened]() -> asio::awaitable<void> {
            prewarm_error_ =
                co_await pool_.prewarm(prewarm_target(), shared_.config->connect_timeout, opened);
        },
        asio::detached);
    try {
        io_context_.run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "tokstress: error: worker %u: pre-warm exception: %s\n", worker_id_,
                     e.what());
        prewarm_error_ = ErrorKind::ConnectFailed;
    }
    io_context_.restart();  // run() reuses it
}

void Worker::truncate_in_flight_and_stop() {
    for (auto* rec : in_flight_) {
        rec->truncated = true;
        if (rec->sent == TimePoint{}) {  // still queueing for a connection
            rec->connection_wait = std::max(tokstress::now() - rec->scheduled, Duration::zero());
            if (shared_.config->max_connections == 0) {  // the only other queue
                rec->connect_turn_wait = rec->connection_wait;
            }
        }
    }
    io_context_.stop();
}

asio::awaitable<void> Worker::watch_for_abort() {
    asio::steady_timer timer(io_context_);
    while (!shared_.control->aborted()) {
        timer.expires_after(kAbortPollInterval);
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
    }
    truncate_in_flight_and_stop();
}

void Worker::run(TimePoint t0) {
    t0_ = t0;
    pool_.restart_idle_clock();
    asio::co_spawn(io_context_, watch_for_abort(), asio::detached);
    asio::co_spawn(
        io_context_,
        [this]() -> asio::awaitable<void> {
            if (shared_.config->mode == LoadMode::ClosedLoop) {
                co_await drive_closed_loop();
            } else {
                co_await drive_open_loop();
            }

            // Both modes drain from the planned end, whenever the last request was sent.
            const auto deadline = deadline_after(stop_time(), shared_.config->drain_timeout);
            while (!in_flight_.empty() && tokstress::now() < deadline) {
                asio::steady_timer t(io_context_);
                t.expires_after(kPollInterval);
                co_await t.async_wait(asio::as_tuple(asio::use_awaitable));
            }
            truncate_in_flight_and_stop();
        },
        asio::detached);
    try {
        if (shared_.config->precise_timers) {
            run_precise(io_context_, kDefaultSpin, [this] { return next_send_; });
        } else {
            io_context_.run();
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "tokstress: error: worker %u: uncaught exception: %s\n", worker_id_,
                     e.what());
    }
}

asio::awaitable<void> Worker::drive_closed_loop() {
    if (concurrency_ == 0) {
        co_return;
    }
    // Not waiting for the slots: what is in flight at the end is drained like in open loop.
    for (unsigned i = 0; i < concurrency_; ++i) {
        asio::co_spawn(io_context_, closed_loop_slot(), asio::detached);
    }
    asio::steady_timer end(io_context_, stop_time());
    co_await end.async_wait(asio::as_tuple(asio::use_awaitable));
}

asio::awaitable<void> Worker::closed_loop_slot() {
    asio::steady_timer timer(io_context_);
    FailureBackoff delay;
    while (tokstress::now() < stop_time() && !shared_.control->aborted()) {
        const auto scheduled = tokstress::now();
        const RequestResult result =
            co_await execute_one_request(preparer_.pop(), scheduled, is_warmup(scheduled));
        if (result.error == ErrorKind::None) {
            delay.on_success();
            continue;
        }
        // Without this, anything that fails fast (a refused port, an instant 503, a tiny timeout)
        // turns the slot into a hot loop.
        timer.expires_at(
            std::min(tokstress::now() + delay.on_failure(result.retry_after), stop_time()));
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
    }
}

asio::awaitable<void> Worker::drive_open_loop() {
    TimePoint t_prev = t0_;
    while (true) {
        const TimePoint t_next = arrival_->next(t_prev);
        if (t_next >= stop_time()) {
            break;
        }
        asio::steady_timer timer(io_context_);
        timer.expires_at(t_next);
        next_send_ = t_next;
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        next_send_.reset();
        if (shared_.control->aborted()) {
            break;
        }

        // Fire-and-forget: sending never waits for a previous request to complete, which is what
        // keeps open-loop arrivals free of coordinated omission.
        asio::co_spawn(io_context_, execute_one_request(preparer_.pop(), t_next, is_warmup(t_next)),
                       asio::detached);
        t_prev = t_next;
    }
}

namespace {

/// A request's prompt, counted by `RunControl` while the request is in flight: the body, and the
/// copy `send()` writes.
class InFlightPrompt {
public:
    InFlightPrompt(RunControl& control, std::size_t body_bytes)
        : control_(control), bytes_(std::uint64_t{2} * body_bytes) {
        control_.add_prompt(bytes_, tokstress::now());
    }
    ~InFlightPrompt() { control_.remove_prompt(bytes_); }
    InFlightPrompt(const InFlightPrompt&) = delete;
    InFlightPrompt& operator=(const InFlightPrompt&) = delete;
    InFlightPrompt(InFlightPrompt&&) = delete;
    InFlightPrompt& operator=(InFlightPrompt&&) = delete;

private:
    RunControl& control_;
    std::uint64_t bytes_;
};

}  // namespace

asio::awaitable<Worker::RequestResult> Worker::execute_one_request(PreparedRequest request,
                                                                   TimePoint scheduled,
                                                                   bool warmup) {
    const std::uint64_t seq = request.seq;
    std::optional<Duration> retry_after;
    stats::RequestRecord& rec = recorder_.start_record(seq, worker_id_, warmup);
    rec.scheduled = scheduled;
    in_flight_.push_back(&rec);
    live_.started.fetch_add(1, std::memory_order_relaxed);
    // Its prompt counts against the limit until this frame ends, on every path out of it.
    const InFlightPrompt prompt(*shared_.control, request.http.body.size());
    if (!warmup && request.waited > Duration::zero()) {
        recorder_.record_prepare_wait(request.waited);
    }

    // `drive_open_loop` spawns this detached (sending must never wait on a previous request),
    // which has nowhere to deliver an exception: left uncaught, asio calls
    // std::terminate() over a single bad response instead of just failing that one request.
    try {
        co_await execute_one_request_impl(request, rec, retry_after);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "tokstress: warning: worker %u: request %llu exception: %s\n",
                     worker_id_, static_cast<unsigned long long>(seq), e.what());
        if (rec.error == ErrorKind::None) {
            rec.error = ErrorKind::MalformedResponse;
        }
        rec.completed = tokstress::now();
        finish_request(rec);
    }
    co_return RequestResult{rec.error, retry_after};
}

/// A leased client and how far it is from being usable.
struct Worker::Connection {
    std::shared_ptr<net::HttpClient> client;  ///< null: none was free in time
    /// Already open (pre-warmed or used before): the server may have closed it while idle, which
    /// only shows when it is used.
    bool reused = false;
    bool may_connect = true;       ///< false: no turn to connect before `connect_deadline`
    TimePoint connect_deadline{};  ///< `connect_timeout` covers waiting for a turn, too
};

struct Worker::ResponseDeadlines {
    TimePoint first_byte{};
    TimePoint first_token{};
};

/// What is known about a response while it streams in, apart from its `RequestRecord`.
struct Worker::StreamState {
    sse::SseEventAssembler assembler;
    /// Committed to the histogram only if the request succeeds: a failed stream must not leave
    /// samples behind in the latency stats.
    std::vector<Duration> itl_gaps;
    /// [DONE], a finish_reason or usage: the server says the stream is complete.
    bool terminator_seen = false;
    bool usage_received = false;
    bool finish_reason_seen = false;
    /// [DONE] or a finish_reason: nothing more will come, so the wait for a first token is over.
    /// Not usage, which some servers send in every chunk, the first one included.
    bool end_seen = false;
    std::string raw;  ///< `--dump-stream`: the response bytes as read
    bool first_token_seen = false;
    bool first_token_late = false;  ///< after `ResponseDeadlines::first_token`
    TimePoint last_token_time{};
};

asio::awaitable<void> Worker::execute_one_request_impl(const PreparedRequest& request,
                                                       stats::RequestRecord& rec,
                                                       std::optional<Duration>& retry_after) {
    if (!request.error.empty()) {
        throw std::runtime_error(request.error);
    }
    rec.prefix_group = request.prefix_group;
    rec.prompt_hash = request.prompt_hash;
    rec.max_output_tokens = request.max_output_tokens;

    // Same epoch as RequestRecord::ttft(), so the limit and the metric cannot disagree.
    const ResponseDeadlines deadlines{
        .first_byte = deadline_after(rec.scheduled, shared_.config->first_byte_timeout),
        .first_token = deadline_after(rec.scheduled, shared_.config->ttft_timeout)};

    const Connection connection = co_await acquire_connection(deadlines, rec);
    if (connection.client) {
        co_await connect_if_needed(connection, rec);
    }
    if (rec.error != ErrorKind::None) {  // never sent
        finish_request(rec);
        co_return;
    }

    StreamState stream;
    stream.itl_gaps.reserve(std::min(request.max_output_tokens, kMaxItlReserve));
    const net::HttpOutcome outcome =
        co_await send_and_stream(request.http, connection, deadlines, stream, rec);
    retry_after = outcome.retry_after;
    finish_record(connection, outcome, stream, rec);
}

asio::awaitable<Worker::Connection> Worker::acquire_connection(const ResponseDeadlines& deadlines,
                                                               stats::RequestRecord& rec) {
    auto lease = co_await pool_.acquire(std::min(deadlines.first_byte, deadlines.first_token));
    Connection connection;
    connection.client = std::move(lease.client);
    rec.connection_wait = lease.waited;
    connection.reused = connection.client && connection.client->is_open();
    connection.connect_deadline = deadline_after(tokstress::now(), shared_.config->connect_timeout);
    if (connection.client && !connection.reused) {
        const auto turn = co_await pool_.wait_to_connect(connection.connect_deadline);
        connection.may_connect = turn.granted;
        rec.connection_wait += turn.waited;
        rec.connect_turn_wait = turn.waited;
    }
    rec.sent = tokstress::now();
    if (!rec.warmup) {
        recorder_.record_schedule_delay(rec.schedule_delay());
    }
    if (!connection.client) {
        rec.error = ErrorKind::ConnectionWaitTimeout;  // never sent: not the server's doing
        rec.completed = rec.sent;
    }
    co_return connection;
}

asio::awaitable<void> Worker::connect_if_needed(const Connection& connection,
                                                stats::RequestRecord& rec) {
    std::optional<ErrorKind> error;
    if (!connection.may_connect) {
        error = ErrorKind::ConnectTimeout;
    } else if (!connection.reused) {
        error = co_await pool_.connect(connection.client, connection.connect_deadline);
    }
    if (error) {
        rec.error = *error;
        rec.completed = tokstress::now();
        pool_.release(connection.client, false);
    }
}

asio::awaitable<net::HttpOutcome> Worker::send_and_stream(const net::HttpRequest& http,
                                                          const Connection& connection,
                                                          const ResponseDeadlines& deadlines,
                                                          StreamState& stream,
                                                          stats::RequestRecord& rec) {
    const net::BodySink on_body = [&](std::string_view chunk) {
        stream.assembler.feed(
            chunk, [&](const sse::SseEvent& event) { on_stream_event(event.data, stream, rec); });
        stream.first_token_late =
            stream.first_token_seen && rec.first_token > deadlines.first_token;
        // A finished stream without any token has no first token left to wait for.
        return stream.end_seen || (stream.first_token_seen && !stream.first_token_late);
    };
    const auto send_deadlines = [&] {
        return net::SendDeadlines{
            deadlines.first_byte, deadlines.first_token,
            deadline_after(tokstress::now(), shared_.config->request_timeout)};
    };
    std::string* const raw_capture = shared_.dumper != nullptr ? &stream.raw : nullptr;

    net::HttpOutcome outcome;
    try {
        outcome = co_await connection.client->send(http, on_body, send_deadlines(), raw_capture);
        if (connection.reused && outcome.error == ErrorKind::NoResponse) {
            // Stale keep-alive connection: reconnect (send() closed it) and resend, once. No body
            // byte has been delivered, so `stream` is still pristine.
            rec.retries = 1;
            const TimePoint connect_deadline =
                deadline_after(tokstress::now(), shared_.config->connect_timeout);
            std::optional<ErrorKind> connect_error = ErrorKind::ConnectTimeout;
            if ((co_await pool_.wait_to_connect(connect_deadline)).granted) {
                connect_error = co_await pool_.connect(connection.client, connect_deadline);
            }
            if (connect_error) {
                outcome = net::HttpOutcome{};
                outcome.error = *connect_error;
            } else {
                outcome =
                    co_await connection.client->send(http, on_body, send_deadlines(), raw_capture);
            }
        }
    } catch (...) {
        // Or the slot would leak and starve --max-connections.
        pool_.release(connection.client, false);
        throw;
    }
    rec.completed = tokstress::now();
    co_return outcome;
}

void Worker::on_stream_event(std::string_view data, StreamState& stream,
                             stats::RequestRecord& rec) const {
    const backend::StreamEvent ev = shared_.backend->parse_event(data);
    // The first real finish_reason stays: a router may send another chunk later, from another
    // backend.
    if (ev.finish_reason && *ev.finish_reason != FinishReason::Unknown &&
        !stream.finish_reason_seen) {
        rec.finish_reason = *ev.finish_reason;
        stream.finish_reason_seen = true;
        stream.terminator_seen = true;
        stream.end_seen = true;
    }
    switch (ev.kind) {
        case backend::StreamEvent::Kind::Content: {
            const TimePoint t = tokstress::now();
            rec.content_events++;
            if (!stream.first_token_seen) {
                stream.first_token_seen = true;
                rec.first_token = t;
            } else if (!rec.warmup) {
                stream.itl_gaps.push_back(t - stream.last_token_time);
            }
            stream.last_token_time = t;
            shared_.control->on_token(t);
            if (!stream.usage_received) {
                // Fallback counting; overwritten by the authoritative count if/when a `usage`
                // event arrives.
                rec.output_tokens++;
                rec.tokens_estimated = true;
            }
            break;
        }
        case backend::StreamEvent::Kind::Malformed:
            if (rec.error == ErrorKind::None) {
                rec.error = ErrorKind::MalformedResponse;
            }
            break;
        case backend::StreamEvent::Kind::Done:
            stream.terminator_seen = true;
            stream.end_seen = true;
            break;
        case backend::StreamEvent::Kind::Usage:  // handled below, it may accompany Content
        case backend::StreamEvent::Kind::Empty:
            break;
    }
    if (ev.usage) {
        rec.prompt_tokens = ev.usage->prompt_tokens;
        rec.output_tokens = ev.usage->completion_tokens;
        rec.tokens_estimated = false;
        stream.usage_received = true;
        stream.terminator_seen = true;
    }
    if (ev.cached_tokens) {
        rec.cached_prompt_tokens = ev.cached_tokens;
    }
    if (ev.timings_prompt_tokens && !stream.usage_received) {
        rec.prompt_tokens = *ev.timings_prompt_tokens;
    }
}

ErrorKind Worker::classify_response(const net::HttpOutcome& outcome, const StreamState& stream,
                                    const stats::RequestRecord& rec) const {
    if (rec.error != ErrorKind::None) {
        return rec.error;  // a malformed event
    }
    if (!outcome.ok && outcome.error != ErrorKind::None) {
        const bool timed_out = outcome.error == ErrorKind::FirstByteTimeout ||
                               outcome.error == ErrorKind::TtftTimeout ||
                               outcome.error == ErrorKind::RequestTimeout;
        // The deadline passed while queueing or connecting (a retry was sent the first time).
        const bool never_sent = timed_out && !outcome.request_sent && rec.retries == 0;
        return never_sent ? ErrorKind::ConnectionWaitTimeout : outcome.error;
    }
    if (stream.first_token_late) {
        return ErrorKind::TtftTimeout;  // read before the deadline, parsed just after it
    }
    // A clean HTTP end is judged by what was recognized in it.
    if (!stream.first_token_seen) {
        return ErrorKind::EmptyResponse;
    }
    if (!stream.terminator_seen) {
        return ErrorKind::IncompleteStream;
    }
    if (!stream.usage_received && shared_.config->tokens_from == TokensFrom::UsageStrict) {
        return ErrorKind::MissingUsage;
    }
    return ErrorKind::None;
}

void Worker::finish_record(const Connection& connection, const net::HttpOutcome& outcome,
                           StreamState& stream, stats::RequestRecord& rec) {
    if (outcome.first_byte_at) {
        rec.first_byte = *outcome.first_byte_at;
    }
    rec.http_status = static_cast<std::uint16_t>(outcome.status);
    rec.error = classify_response(outcome, stream, rec);
    recorder_.note_redirect(outcome.location);
    if (rec.error == ErrorKind::None && !rec.warmup) {
        for (const Duration gap : stream.itl_gaps) {
            recorder_.record_itl(gap);
        }
    }
    pool_.release(connection.client, outcome.keep_alive);
    if (shared_.dumper != nullptr) {
        shared_.dumper->submit(rec.seq, std::move(stream.raw));
    }
    finish_request(rec);
}

void Worker::finish_request(stats::RequestRecord& rec) {
    std::erase(in_flight_, &rec);
    shared_.control->on_result(rec.error, tokstress::now());
    live_.completed.fetch_add(1, std::memory_order_relaxed);
    if (rec.error != ErrorKind::None) {
        live_.errors.fetch_add(1, std::memory_order_relaxed);
    }
    live_.output_tokens.fetch_add(rec.output_tokens, std::memory_order_relaxed);
}

}  // namespace tokstress::engine
