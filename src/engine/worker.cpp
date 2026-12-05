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
constexpr std::size_t kOpenLoopPrepared = 64;   ///< requests prepared ahead (open loop)
constexpr std::size_t kMaxPrepared = 256;       ///< the same, closed loop

[[nodiscard]] std::size_t prepared_ahead(LoadMode mode, unsigned concurrency) {
    return mode == LoadMode::ClosedLoop ? std::clamp<std::size_t>(concurrency, 2, kMaxPrepared)
                                        : kOpenLoopPrepared;
}
}  // namespace

Worker::Worker(std::uint16_t worker_id, WorkerSharedState shared,
               std::unique_ptr<workload::WorkloadSource> workload,
               std::unique_ptr<arrival::ArrivalProcess> arrival, net::Endpoint endpoint,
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
        std::fprintf(stderr, "tokstress: worker %u: pre-warm exception: %s\n", worker_id_,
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
        std::fprintf(stderr, "tokstress: worker %u: uncaught exception: %s\n", worker_id_,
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
        // keeps open-loop arrivals free of coordinated omission (docs/design.md 3.2).
        asio::co_spawn(io_context_, execute_one_request(preparer_.pop(), t_next, is_warmup(t_next)),
                       asio::detached);
        t_prev = t_next;
    }
}

asio::awaitable<Worker::RequestResult> Worker::execute_one_request(PreparedRequest request,
                                                                   TimePoint scheduled,
                                                                   bool warmup) {
    const std::uint64_t seq = request.seq;
    std::optional<Duration> retry_after;
    stats::RequestRecord& rec = recorder_.start_record(seq, worker_id_, warmup);
    rec.scheduled = scheduled;
    in_flight_.push_back(&rec);
    live_.started.fetch_add(1, std::memory_order_relaxed);

    // `drive_open_loop` spawns this detached (sending must never wait on a previous request -
    // docs/design.md 3.2), which has nowhere to deliver an exception: left uncaught, asio calls
    // std::terminate() over a single bad response instead of just failing that one request.
    try {
        co_await execute_one_request_impl(request, scheduled, warmup, rec, retry_after);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "tokstress: worker %u: request %llu exception: %s\n", worker_id_,
                     static_cast<unsigned long long>(seq), e.what());
        if (rec.error == ErrorKind::None) {
            rec.error = ErrorKind::MalformedResponse;
        }
        rec.completed = tokstress::now();
        finish_request(rec);
    }
    co_return RequestResult{rec.error, retry_after};
}

asio::awaitable<void> Worker::execute_one_request_impl(const PreparedRequest& request,
                                                       TimePoint scheduled, bool warmup,
                                                       stats::RequestRecord& rec,
                                                       std::optional<Duration>& retry_after) {
    if (!request.error.empty()) {
        throw std::runtime_error(request.error);
    }
    rec.prefix_group = request.prefix_group;
    rec.prompt_hash = request.prompt_hash;
    rec.max_output_tokens = request.max_output_tokens;

    // Same epoch as RequestRecord::ttft(), so the limit and the metric cannot disagree.
    const TimePoint ttft_deadline = deadline_after(scheduled, shared_.config->ttft_timeout);
    const TimePoint first_byte_deadline =
        deadline_after(scheduled, shared_.config->first_byte_timeout);

    auto lease = co_await pool_.acquire(std::min(first_byte_deadline, ttft_deadline));
    const auto client = std::move(lease.client);
    rec.connection_wait = lease.waited;
    // A connection that was already open (pre-warmed or used before) may have been closed by the
    // server while idle, which only shows when it is used.
    const bool reused = client && client->is_open();
    // `connect_timeout` covers waiting for a turn to connect, too.
    TimePoint connect_deadline = deadline_after(tokstress::now(), shared_.config->connect_timeout);
    bool may_connect = true;
    if (client && !reused) {
        const auto turn = co_await pool_.wait_to_connect(connect_deadline);
        may_connect = turn.granted;
        rec.connection_wait += turn.waited;
        rec.connect_turn_wait = turn.waited;
    }
    rec.sent = tokstress::now();
    if (!warmup) {
        recorder_.record_schedule_delay(rec.schedule_delay());
    }

    if (!client) {
        rec.error = ErrorKind::ConnectionWaitTimeout;  // never sent: not the server's doing
        rec.completed = rec.sent;
        finish_request(rec);
        co_return;
    }

    std::optional<ErrorKind> connect_err;
    if (!may_connect) {
        connect_err = ErrorKind::ConnectTimeout;
    } else if (!reused) {
        connect_err = co_await pool_.connect(client, connect_deadline);
    }
    if (connect_err) {
        rec.error = *connect_err;
        rec.completed = tokstress::now();
        pool_.release(client, false);
        finish_request(rec);
        co_return;
    }

    sse::SseEventAssembler assembler;
    // Committed to the histogram only if the request succeeds: a failed stream must not leave
    // samples behind in the latency stats.
    std::vector<Duration> itl_gaps;
    itl_gaps.reserve(std::min(request.max_output_tokens, kMaxItlReserve));
    /// [DONE], a finish_reason or usage: the server says the stream is complete.
    bool terminator_seen = false;
    bool usage_received = false;
    bool finish_reason_seen = false;
    /// [DONE] or a finish_reason: nothing more will come, so the wait for a first token is over.
    /// Not usage, which some servers send in every chunk, the first one included.
    bool end_seen = false;
    std::string raw;  ///< `--dump-stream`: the response bytes as read
    std::string* const raw_capture = shared_.dumper != nullptr ? &raw : nullptr;
    bool first_token_seen = false;
    TimePoint last_token_time{};

    const auto first_token_late = [&] {
        return first_token_seen && rec.first_token > ttft_deadline;
    };

    const net::BodySink on_body = [&](std::string_view chunk) {
        assembler.feed(chunk, [&](const sse::SseEvent& event) {
            const backend::StreamEvent ev = shared_.backend->parse_event(event.data);
            // The first real finish_reason stays: a router may send another chunk later, from
            // another backend (docs/design.md 2.4).
            if (ev.finish_reason && *ev.finish_reason != FinishReason::Unknown &&
                !finish_reason_seen) {
                rec.finish_reason = *ev.finish_reason;
                finish_reason_seen = true;
                terminator_seen = true;
                end_seen = true;
            }
            switch (ev.kind) {
                case backend::StreamEvent::Kind::Content: {
                    const TimePoint t = tokstress::now();
                    rec.content_events++;
                    if (!first_token_seen) {
                        first_token_seen = true;
                        rec.first_token = t;
                    } else if (!warmup) {
                        itl_gaps.push_back(t - last_token_time);
                    }
                    last_token_time = t;
                    shared_.control->on_token(t);
                    if (!usage_received) {
                        // Fallback counting; overwritten by the authoritative count if/when a
                        // `usage` event arrives (decision 1, docs/design.md).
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
                    terminator_seen = true;
                    end_seen = true;
                    break;
                case backend::StreamEvent::Kind::Usage:  // handled below, it may accompany Content
                case backend::StreamEvent::Kind::Empty:
                    break;
            }
            if (ev.usage) {
                rec.prompt_tokens = ev.usage->prompt_tokens;
                rec.output_tokens = ev.usage->completion_tokens;
                rec.tokens_estimated = false;
                usage_received = true;
                terminator_seen = true;
            }
            if (ev.cached_tokens) {
                rec.cached_prompt_tokens = ev.cached_tokens;
            }
            if (ev.timings_prompt_tokens && !usage_received) {
                rec.prompt_tokens = *ev.timings_prompt_tokens;
            }
        });
        // A finished stream without any token has no first token left to wait for.
        return end_seen || (first_token_seen && !first_token_late());
    };
    const auto deadlines = [&] {
        return net::SendDeadlines{
            first_byte_deadline, ttft_deadline,
            deadline_after(tokstress::now(), shared_.config->request_timeout)};
    };

    net::HttpOutcome outcome;
    try {
        outcome = co_await client->send(request.http, on_body, deadlines(), raw_capture);
        if (reused && outcome.error == ErrorKind::NoResponse) {
            // Stale keep-alive connection: reconnect (send() closed it) and resend, once. No body
            // byte has been delivered, so `on_body`'s state is still pristine.
            rec.retries = 1;
            connect_deadline = deadline_after(tokstress::now(), shared_.config->connect_timeout);
            may_connect = (co_await pool_.wait_to_connect(connect_deadline)).granted;
            connect_err = std::optional(ErrorKind::ConnectTimeout);
            if (may_connect) {
                connect_err = co_await pool_.connect(client, connect_deadline);
            }
            if (connect_err) {
                outcome = net::HttpOutcome{};
                outcome.error = *connect_err;
            } else {
                outcome = co_await client->send(request.http, on_body, deadlines(), raw_capture);
            }
        }
    } catch (...) {
        pool_.release(client, false);  // or the slot would leak and starve --max-connections
        throw;
    }
    rec.completed = tokstress::now();
    if (outcome.first_byte_at) {
        rec.first_byte = *outcome.first_byte_at;
    }
    rec.http_status = static_cast<std::uint16_t>(outcome.status);
    retry_after = outcome.retry_after;
    const bool timed_out = outcome.error == ErrorKind::FirstByteTimeout ||
                           outcome.error == ErrorKind::TtftTimeout ||
                           outcome.error == ErrorKind::RequestTimeout;
    if (timed_out && !outcome.request_sent && rec.retries == 0) {
        // The deadline passed while queueing or connecting (a retry was sent the first time).
        outcome.error = ErrorKind::ConnectionWaitTimeout;
    }

    if (rec.error == ErrorKind::None && !outcome.ok) {
        rec.error = outcome.error;
    }
    if (rec.error == ErrorKind::None && first_token_late()) {
        rec.error = ErrorKind::TtftTimeout;  // read before the deadline, parsed just after it
    }
    // A clean HTTP end is judged by what was recognized in it (docs/design.md 2.5).
    if (rec.error == ErrorKind::None && !first_token_seen) {
        rec.error = ErrorKind::EmptyResponse;
    }
    if (rec.error == ErrorKind::None && !terminator_seen) {
        rec.error = ErrorKind::IncompleteStream;
    }
    if (rec.error == ErrorKind::None && !usage_received &&
        shared_.config->tokens_from == TokensFrom::UsageStrict) {
        rec.error = ErrorKind::MissingUsage;
    }
    if (rec.error == ErrorKind::None && !warmup) {
        for (const Duration gap : itl_gaps) {
            recorder_.record_itl(gap);
        }
    }
    pool_.release(client, outcome.keep_alive);
    if (shared_.dumper != nullptr) {
        shared_.dumper->submit(rec.seq, std::move(raw));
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
