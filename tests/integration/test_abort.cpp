#include <gtest/gtest.h>
#include <sys/resource.h>

#include <algorithm>
#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/net/connect_limiter.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// --abort-after ends runs against a dead server and nothing else; connects are limited.

namespace {

mock::MockConfig fast_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 2ms;
    cfg.itl = 1ms;
    cfg.output_tokens = 2;
    return cfg;
}

unsigned short refused_port() {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    return acceptor.local_endpoint().port();
}

struct Outcome {
    stats::RunSummary summary;
    Duration elapsed{};
};

class Records final : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> records) override {
        all.assign(records.begin(), records.end());
    }
    std::vector<stats::RequestRecord> all;
};

Outcome run(const RunConfig& cfg) {
    report::Reporter reporter;
    const auto started = tokstress::now();
    auto summary = engine::Engine(cfg).run(reporter);
    return {std::move(summary), tokstress::now() - started};
}

Outcome run_against_dead_server(double rate, Duration abort_after) {
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(refused_port()) + "/v1";
    cfg.model = "m";
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = rate;
    cfg.workers = 4;
    cfg.duration = 60s;
    cfg.abort_after = abort_after;
    cfg.prewarm_connections = false;
    cfg.progress = false;
    return run(cfg);
}

/// 1000/s against a server that is down (nothing listening) for `outage` in the middle.
Outcome run_with_outage(Duration outage, Duration abort_after) {
    auto server = std::make_unique<mock::MockServer>(fast_mock());
    server->start();
    const auto port = server->port();
    RunConfig cfg = test::config_for(*server);
    cfg.mode = LoadMode::Poisson;
    cfg.rate_per_s = 1000.0;
    cfg.workers = 4;
    cfg.duration = 4s;
    cfg.abort_after = abort_after;
    std::thread outage_thread([&] {
        std::this_thread::sleep_for(1s);
        server.reset();
        std::this_thread::sleep_for(outage);
        server = std::make_unique<mock::MockServer>(fast_mock());
        server->start(port);
    });
    auto outcome = run(cfg);
    outage_thread.join();
    return outcome;
}

[[nodiscard]] bool allow_open_files(rlim_t wanted) {
    rlimit limit{};
    if (getrlimit(RLIMIT_NOFILE, &limit) != 0) {
        return false;
    }
    if (limit.rlim_cur < wanted) {
        limit.rlim_cur =
            limit.rlim_max == RLIM_INFINITY ? wanted : std::min(wanted, limit.rlim_max);
        (void)setrlimit(RLIMIT_NOFILE, &limit);
        (void)getrlimit(RLIMIT_NOFILE, &limit);
    }
    return limit.rlim_cur >= wanted;
}

net::Endpoint local_endpoint(unsigned short port) {
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(port);
    return endpoint;
}

struct PrewarmResult {
    std::optional<ErrorKind> error;
    std::size_t open = 0;
    Duration elapsed{};
};

PrewarmResult prewarm(unsigned short port, std::size_t count, Duration timeout,
                      std::atomic<std::size_t>& opened) {
    asio::io_context io;
    net::ConnectionPool pool(io.get_executor(), local_endpoint(port), nullptr, 0);
    PrewarmResult result;
    const auto started = tokstress::now();
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            result.error = co_await pool.prewarm(count, timeout, opened);
        },
        asio::detached);
    io.run();
    result.elapsed = tokstress::now() - started;
    result.open = pool.open_connections();
    return result;
}

}  // namespace

// --- abort -----------------------------------------------------------------------------------

TEST(AbortAfter, DeadServerAt1000PerSecond) {
    const auto [summary, elapsed] = run_against_dead_server(1000.0, 1s);
    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_NE(summary.abort_reason->find("for 1 s, and "), std::string::npos);
    EXPECT_GE(elapsed, 1s) << "not before the window is over, however many fail";
    EXPECT_LT(elapsed, 2s);
    // Rates use the time measured, from the start to the abort: at least the 1 s window, at most
    // the whole run. Over the configured 60 s they would be 60 times too low.
    const double total = static_cast<double>(summary.total_requests);
    const double elapsed_s = std::chrono::duration<double>(elapsed).count();
    EXPECT_GE(summary.attempted_per_s * elapsed_s, total);
    EXPECT_LE(summary.attempted_per_s * 1.0, total);
    // The measured time (summary.json's measured_s) is that same time, and the rates are over it.
    EXPECT_GE(summary.window, 1s);
    EXPECT_LE(summary.window, elapsed);
    EXPECT_DOUBLE_EQ(
        summary.attempted_per_s * std::chrono::duration<double>(summary.window).count(), total);
    // Hundreds fail before it aborts (it needs 3), and never more than the schedule allows: a busy
    // machine can make tokstress late, never early.
    EXPECT_GE(summary.total_requests, 300U);
    EXPECT_LE(total, 1000.0 * elapsed_s + 4.0);
}

TEST(AbortAfter, DeadServerAt2PerSecondWaitsForThreeFailures) {
    const auto [summary, elapsed] = run_against_dead_server(2.0, 300ms);
    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_EQ(summary.total_requests, 3U) << "sent at 0, 0.5 and 1 s";
    EXPECT_GE(elapsed, 1s);
    EXPECT_LT(elapsed, 2s);
}

TEST(AbortAfter, DeadServerAtOneRequestPerTenSeconds) {
    const auto [summary, elapsed] = run_against_dead_server(0.1, 1s);
    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_EQ(summary.total_requests, 3U) << "constant rate: sent at 0, 10 and 20 s";
    EXPECT_GE(elapsed, 20s);
    EXPECT_LT(elapsed, 21s);
}

TEST(AbortAfter, TokensAreSignsOfLife) {
    auto mock_cfg = fast_mock();
    mock_cfg.itl = 20ms;
    mock_cfg.output_tokens = 1000;
    for (const bool stalled : {false, true}) {  // `true` is the control: no tokens, so it aborts
        SCOPED_TRACE(stalled);
        mock_cfg.stall = stalled;
        mock::MockServer server(mock_cfg);
        server.start();
        RunConfig cfg = test::config_for(server);
        cfg.abort_after = 600ms;
        cfg.request_timeout = 250ms;  // every request fails
        cfg.duration = 2s;
        cfg.output_len.mean = 1000;
        const auto [summary, elapsed] = run(cfg);
        EXPECT_EQ(summary.succeeded, 0U);
        EXPECT_GT(summary.errors_of(ErrorKind::RequestTimeout), 10U);
        EXPECT_EQ(summary.abort_reason.has_value(), stalled);
    }
}

TEST(AbortAfter, HalfSecondOutageAt1000PerSecondDoesNotAbort) {
    // Stricter than the 10 s default, under which 0.5 s could never trip it.
    const auto [summary, elapsed] = run_with_outage(500ms, 1s);
    EXPECT_FALSE(summary.abort_reason.has_value()) << *summary.abort_reason;
    EXPECT_GE(elapsed, 4s);
    EXPECT_GT(summary.error_count(), 200U) << "the outage must be real: hundreds of failures";
    EXPECT_GT(summary.succeeded, 2000U) << "and the run must recover after it";
}

TEST(AbortAfter, OutageLongerThanTheWindowAborts) {
    const auto [summary, elapsed] = run_with_outage(2s, 1s);
    EXPECT_TRUE(summary.abort_reason.has_value()) << "control for the test above";
    EXPECT_LT(elapsed, 3s);
}

TEST(AbortAfter, LongGenerationsDoNotAbort) {
    auto mock_cfg = fast_mock();
    mock_cfg.itl = 20ms;
    mock_cfg.output_tokens = 125;  // ~2.5 s without a single finished request
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.abort_after = 500ms;
    cfg.duration = 3s;
    cfg.output_len.mean = 1000;
    const auto [summary, elapsed] = run(cfg);
    EXPECT_FALSE(summary.abort_reason.has_value());
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_GT(to_millis(summary.e2e.p50), 2000.0);
}

TEST(AbortAfter, ClosedLoopServerDyingMidRun) {
    auto server = std::make_unique<mock::MockServer>(fast_mock());
    server->start();
    RunConfig cfg = test::config_for(*server);
    cfg.abort_after = 1s;
    cfg.duration = 30s;
    std::thread killer([&server] {
        std::this_thread::sleep_for(500ms);
        server.reset();
    });
    const auto [summary, elapsed] = run(cfg);
    killer.join();
    EXPECT_GT(summary.succeeded, 0U);
    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_GE(elapsed, 1500ms);
    EXPECT_LT(elapsed, 4s);
    EXPECT_GT(summary.attempted_per_s, summary.requests_per_s);
}

TEST(AbortAfter, TimeoutsWhileDrainingDoNotAbort) {
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 1h;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 32;
    cfg.duration = 300ms;
    cfg.ttft_timeout = 1s;  // all 32 fail after the planned end, with no success for over 500 ms
    cfg.abort_after = 500ms;
    const auto [summary, elapsed] = run(cfg);
    EXPECT_EQ(summary.errors_of(ErrorKind::TtftTimeout), 32U);
    EXPECT_FALSE(summary.abort_reason.has_value());
}

// --- draining --------------------------------------------------------------------------------

TEST(Drain, StuckRequestsAreTruncatedInEveryMode) {
    for (const LoadMode mode : {LoadMode::ClosedLoop, LoadMode::ConstantRate, LoadMode::Poisson}) {
        SCOPED_TRACE(static_cast<int>(mode));
        auto mock_cfg = fast_mock();
        mock_cfg.stall = true;
        mock::MockServer server(mock_cfg);
        server.start();
        RunConfig cfg = test::config_for(server);
        cfg.mode = mode;
        cfg.concurrency = 8;
        cfg.rate_per_s = 40.0;
        cfg.duration = 500ms;
        cfg.drain_timeout = 300ms;
        const auto [summary, elapsed] = run(cfg);  // the request timeouts are 30 s and more
        EXPECT_GE(elapsed, 800ms);
        EXPECT_LT(elapsed, 2s);
        EXPECT_GE(summary.truncated, 8U);
        if (mode == LoadMode::ClosedLoop) {
            EXPECT_EQ(summary.truncated, 8U);
        }
        EXPECT_EQ(summary.truncated, summary.total_requests);
        EXPECT_FALSE(summary.abort_reason.has_value());
    }
}

TEST(Drain, ClosedLoopStillWaitsForRequestsThatFinishInTime) {
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 600ms;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.duration = 200ms;
    cfg.drain_timeout = 30s;
    const auto [summary, elapsed] = run(cfg);
    EXPECT_EQ(summary.succeeded, 8U);
    EXPECT_EQ(summary.truncated, 0U);
    EXPECT_LT(elapsed, 2s) << "and ends as soon as they are done";
}

TEST(Drain, ZeroTimeoutsMeanNoLimit) {
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 600ms;
    mock::MockServer server(mock_cfg);
    server.start();
    for (const LoadMode mode : {LoadMode::ClosedLoop, LoadMode::ConstantRate}) {
        SCOPED_TRACE(static_cast<int>(mode));
        RunConfig cfg = test::config_for(server);
        cfg.mode = mode;
        cfg.rate_per_s = 20.0;
        cfg.duration = 200ms;
        cfg.drain_timeout = 0s;
        cfg.connect_timeout = 0s;
        cfg.first_byte_timeout = 0s;
        cfg.ttft_timeout = 0s;
        cfg.request_timeout = 0s;
        cfg.abort_after = 0s;
        const auto [summary, elapsed] = run(cfg);
        EXPECT_GT(summary.succeeded, 2U);
        EXPECT_EQ(summary.error_count(), 0U);
        EXPECT_EQ(summary.truncated, 0U);
        EXPECT_GE(elapsed, 600ms);
    }
}

TEST(Drain, StartsAtThePlannedEndAlsoAtLowRates) {
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 900ms;  // sent at 0: done after the last send + drain, before the end + drain
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 0.1;
    cfg.duration = 700ms;
    cfg.drain_timeout = 500ms;
    const auto [summary, elapsed] = run(cfg);
    EXPECT_EQ(summary.succeeded, 1U);
    EXPECT_EQ(summary.truncated, 0U);
}

// --- dropped connections ---------------------------------------------------------------------

TEST(Reconnect, ServerThatHangsUpDoesNotCauseAHotLoop) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_before_response = true;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 4;
    cfg.duration = 2s;
    cfg.abort_after = 0s;
    const auto [summary, elapsed] = run(cfg);
    EXPECT_EQ(summary.errors_of(ErrorKind::NoResponse), summary.total_requests);
    EXPECT_LE(summary.total_requests, 4U * 7U) << "7 attempts per slot in 2 s with backoff";
}

TEST(Reconnect, DroppedConnectionsRecoverWithoutAbort) {
    constexpr unsigned kStreams = 200;
    if (!allow_open_files(1000)) {
        GTEST_SKIP() << "needs about 1000 open files";
    }
    auto mock_cfg = fast_mock();
    mock_cfg.ttft = 300ms;  // a light load, so that slow (instrumented) builds keep up
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = kStreams;
    cfg.duration = 5s;
    cfg.abort_after = 2s;
    TimePoint dropped_at{};
    std::thread dropper([&] {
        std::this_thread::sleep_for(2s);
        dropped_at = tokstress::now();
        server.drop_connections();
    });
    Records records;
    const auto summary = engine::Engine(cfg).run(records);
    dropper.join();
    EXPECT_FALSE(summary.abort_reason.has_value());
    EXPECT_GT(summary.error_count() + summary.retries, kStreams / 2)
        << "in-flight requests were hit";
    EXPECT_GE(server.accepted_connections(), 2U * kStreams) << "every slot reconnected";
    std::size_t late_failures = 0;
    std::size_t late_successes = 0;
    for (const auto& rec : records.all) {
        if (rec.scheduled > dropped_at + 1s) {
            (rec.error == ErrorKind::None ? late_successes : late_failures)++;
        }
    }
    EXPECT_EQ(late_failures, 0U) << "back to normal within a second";
    EXPECT_GT(late_successes, kStreams);
}

TEST(Reconnect, MockKeepsAcceptingAfterConnectionsDieInItsQueue) {
    // The accept error this causes (EINVAL on macOS) used to end the mock's accept loop for good.
    mock::MockServer server(fast_mock());
    server.start();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&server] {
            asio::io_context io;
            const asio::ip::tcp::endpoint endpoint(asio::ip::address_v4::loopback(), server.port());
            for (int i = 0; i < 250; ++i) {
                asio::ip::tcp::socket socket(io);
                asio::error_code ec;
                socket.connect(endpoint, ec);
                socket.set_option(asio::socket_base::linger(true, 0), ec);
                socket.close(ec);  // reset at once, usually before it is accepted
            }
        });
    }
    for (auto& t : threads) {
        t.join();
    }
    RunConfig cfg = test::config_for(server);
    cfg.duration = 300ms;
    cfg.ttft_timeout = 2s;
    const auto [summary, elapsed] = run(cfg);
    // A few requests may still meet the overrun queue; with the bug, nothing succeeds at all.
    EXPECT_GT(summary.succeeded, 10 * summary.error_count());
}

// --- pre-warm ramp ---------------------------------------------------------------------------

TEST(PrewarmRamp, ThousandsOfStreamsStartWithoutErrors) {
    // Used to overrun the listen backlog: hundreds of refused connects, and an abort.
    if (!allow_open_files(4500)) {
        GTEST_SKIP() << "needs about 4500 open files";
    }
    for (const unsigned streams : {1000U, 2000U}) {
        SCOPED_TRACE(streams);
        auto mock_cfg = fast_mock();
        mock_cfg.ttft = 1s;  // a light load: this is about connecting
        mock::MockServer server(mock_cfg);
        server.start();
        RunConfig cfg = test::config_for(server);
        cfg.concurrency = streams;
        cfg.workers = 8;
        const auto [summary, elapsed] = run(cfg);
        EXPECT_FALSE(summary.abort_reason.has_value());
        EXPECT_EQ(summary.error_count(), 0U);
        EXPECT_GE(summary.succeeded, streams);
    }
}

TEST(PrewarmRamp, GivesUpQuicklyIfNobodyCanConnect) {
    std::atomic<std::size_t> opened{0};
    const auto result = prewarm(refused_port(), 100, 10s, opened);
    EXPECT_EQ(result.error, ErrorKind::ConnectRefused);
    EXPECT_EQ(result.open, 0U);
    EXPECT_LT(result.elapsed, 500ms);
}

TEST(PrewarmRamp, RetriesUntilTheTimeoutIfOthersCanConnect) {
    std::atomic<std::size_t> opened{1};  // another worker has connected
    const auto result = prewarm(refused_port(), 100, 300ms, opened);
    EXPECT_EQ(result.error, ErrorKind::ConnectRefused);
    EXPECT_GE(result.elapsed, 150ms);
    EXPECT_LT(result.elapsed, 1s);
}

TEST(PrewarmRamp, UnlimitedConnectTimeoutStillGivesUp) {
    std::atomic<std::size_t> opened{0};
    const auto result = prewarm(refused_port(), 100, 0s, opened);
    EXPECT_EQ(result.error, ErrorKind::ConnectRefused);
    EXPECT_LT(result.elapsed, 500ms);
}

TEST(PrewarmRamp, RetryConnectsOnceTheServerAccepts) {
    const auto port = refused_port();
    mock::MockServer server(fast_mock());
    std::thread starter([&] {
        std::this_thread::sleep_for(50ms);
        server.start(port);
    });
    std::atomic<std::size_t> opened{1};  // another worker has connected
    const auto result = prewarm(port, 5, 5s, opened);
    starter.join();
    EXPECT_FALSE(result.error.has_value());
    EXPECT_EQ(result.open, 5U);
    EXPECT_EQ(opened.load(), 6U);
}

// --- connect limiter -------------------------------------------------------------------------

TEST(ConnectLimiter, SharesTheTotalButNeverGivesAWorkerNone) {
    using net::ConnectLimiter;
    EXPECT_EQ(ConnectLimiter::share(8, 0, 1), 8U);
    EXPECT_EQ(ConnectLimiter::share(8, 0, 3) + ConnectLimiter::share(8, 1, 3) +
                  ConnectLimiter::share(8, 2, 3),
              8U);
    EXPECT_EQ(ConnectLimiter::share(8, 7, 8), 1U);
    EXPECT_EQ(ConnectLimiter::share(8, 15, 16), 1U);
    EXPECT_EQ(ConnectLimiter::share(64, 0, 4), 16U);
}

TEST(ConnectLimiter, LimitsAndServesWaitersInOrder) {
    asio::io_context io;
    net::ConnectLimiter limiter(io.get_executor(), 3);
    std::size_t peak = 0;
    std::vector<int> order;
    for (int i = 0; i < 12; ++i) {
        asio::co_spawn(
            io,
            [&, i]() -> asio::awaitable<void> {
                EXPECT_TRUE((co_await limiter.acquire(tokstress::now() + 10s)).granted);
                order.push_back(i);
                peak = std::max(peak, limiter.in_use());
                asio::steady_timer t(io, 2ms);
                co_await t.async_wait(asio::use_awaitable);
                limiter.release();
            },
            asio::detached);
    }
    io.run();
    EXPECT_EQ(peak, 3U);
    EXPECT_EQ(limiter.in_use(), 0U);
    ASSERT_EQ(order.size(), 12U);
    EXPECT_TRUE(std::is_sorted(order.begin(), order.end()));
}

TEST(ConnectLimiter, TimesOutAndLeavesTheQueue) {
    asio::io_context io;
    net::ConnectLimiter limiter(io.get_executor(), 1);
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            const auto first = co_await limiter.acquire(tokstress::now() + 1s);
            EXPECT_TRUE(first.granted);
            EXPECT_EQ(first.waited, Duration::zero());
            const auto second = co_await limiter.acquire(tokstress::now() + 20ms);
            EXPECT_FALSE(second.granted);
            EXPECT_GE(second.waited, 20ms);
            EXPECT_EQ(limiter.waiting(), 0U);
            limiter.release();
            EXPECT_EQ(limiter.in_use(), 0U);
            EXPECT_TRUE((co_await limiter.acquire(tokstress::now())).granted);
        },
        asio::detached);
    io.run();
}

TEST(ConnectLimiter, PoolFreesTheSlotAfterSuccessAndFailure) {
    mock::MockServer server(fast_mock());
    server.start();
    for (const auto port : {server.port(), refused_port()}) {
        asio::io_context io;
        net::ConnectionPool pool(io.get_executor(), local_endpoint(port), nullptr, 0, 1);
        int done = 0;
        for (int i = 0; i < 5; ++i) {
            asio::co_spawn(
                io,
                [&]() -> asio::awaitable<void> {
                    auto lease = co_await pool.acquire(tokstress::now() + 1s);
                    const auto deadline = tokstress::now() + 5s;
                    EXPECT_TRUE((co_await pool.wait_to_connect(deadline)).granted);
                    const auto err = co_await pool.connect(lease.client, deadline);
                    EXPECT_EQ(err.has_value(), port != server.port());
                    ++done;
                },
                asio::detached);
        }
        io.run();
        EXPECT_EQ(done, 5);
    }
}

TEST(ConnectLimiter, ConnectConcurrencyLimitsARun) {
    // Every handshake hangs until the 300 ms connect timeout, so the turns bound how many get to
    // connect at all; the others time out while waiting.
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    for (const unsigned limit : {2U, 20U}) {
        SCOPED_TRACE(limit);
        RunConfig cfg;
        cfg.url = "https://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/v1";
        cfg.model = "m";
        cfg.concurrency = 10;
        cfg.workers = 2;
        cfg.connect_concurrency = limit;
        cfg.duration = 100ms;  // one attempt per slot
        cfg.prewarm_connections = false;
        cfg.connect_timeout = 300ms;
        cfg.abort_after = 0s;
        cfg.progress = false;
        const auto [summary, elapsed] = run(cfg);
        EXPECT_EQ(summary.errors_of(ErrorKind::ConnectTimeout), 10U);
        EXPECT_EQ(summary.connection_waits, limit == 2 ? 8U : 0U);
        EXPECT_FALSE(summary.client_saturated()) << "an unreachable server is not our fault";
    }
}

TEST(ConnectLimiter, AppliesDuringARunAndCountsAsConnectionWait) {
    // TLS to a plain-TCP server that never answers the handshake keeps the one slot busy.
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    RunConfig cfg;
    cfg.url = "https://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()) + "/v1";
    cfg.model = "m";
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 100.0;
    cfg.workers = 1;
    cfg.duration = 500ms;
    cfg.prewarm_connections = false;
    cfg.connect_timeout = 200ms;
    cfg.drain_timeout = 2s;
    cfg.abort_after = 0s;
    cfg.progress = false;
    const auto [summary, elapsed] = run(cfg);
    EXPECT_EQ(summary.errors_of(ErrorKind::ConnectTimeout), 50U)
        << "an unreachable server is connect_timeout, also for those still waiting their turn";
    EXPECT_LT(elapsed, 2s) << "connect_timeout covers the wait and the connect";
    EXPECT_GT(summary.connection_waits, 10U);
}
