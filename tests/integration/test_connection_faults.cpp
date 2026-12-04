#include <gtest/gtest.h>

#include <algorithm>
#include <asio.hpp>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// Regression tests for the faults found against a real llama.cpp server: idle keep-alive closes,
// streams that end without a terminator, and a server that is not (or no longer) there.

namespace {

/// Keeps the per-request records, which `RunSummary` does not expose.
class CapturingReporter final : public report::Reporter {
public:
    void on_run_start(const RunConfig& /*config*/) override { started = true; }
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> recs) override {
        records.assign(recs.begin(), recs.end());
    }
    bool started = false;
    std::vector<stats::RequestRecord> records;
};

/// A port that was free a moment ago: connecting to it is refused.
unsigned short refused_port() {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    return acceptor.local_endpoint().port();
}

RunConfig config_for_refused_port() {
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:" + std::to_string(refused_port()) + "/v1";
    cfg.model = "m";
    cfg.concurrency = 4;
    cfg.workers = 2;
    cfg.duration = 2s;
    cfg.progress = false;
    return cfg;
}

mock::MockConfig fast_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 2ms;
    cfg.itl = 1ms;
    cfg.output_tokens = 6;
    return cfg;
}

stats::RunSummary run(const RunConfig& cfg) {
    report::Reporter reporter;
    return engine::Engine(cfg).run(reporter);
}

}  // namespace

// --- bug 1: idle keep-alive connections closed by the server ---------------------------------

TEST(StaleConnection, IdleCloseIsRetriedOnAFreshConnection) {
    auto mock_cfg = fast_mock();
    mock_cfg.idle_timeout = 50ms;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 5.0;  // 200 ms gaps: every pooled connection is stale when reused
    cfg.concurrency = 1;
    cfg.workers = 1;
    cfg.duration = 2s;
    CapturingReporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);

    EXPECT_GT(summary.total_requests, 5U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_EQ(summary.succeeded, summary.total_requests);
    EXPECT_GT(summary.retries, 0U);
    std::uint64_t record_retries = 0;
    for (const auto& rec : reporter.records) {
        EXPECT_LE(rec.retries, 1U);
        record_retries += rec.retries;
    }
    EXPECT_EQ(record_retries, summary.retries);
    EXPECT_EQ(server.request_count(), summary.total_requests) << "no request was served twice";
}

TEST(StaleConnection, MaxIdleAvoidsTheRetries) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 5ms;
    mock_cfg.output_tokens = 2;
    mock_cfg.idle_timeout = 150ms;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.workers = 1;
    cfg.rate_per_s = 5.0;
    cfg.duration = 1s;
    cfg.max_idle = 75ms;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_EQ(summary.succeeded, 5U);
    EXPECT_EQ(summary.retries, 0U);
}

TEST(StaleConnection, HealthyKeepAliveIsNeverRetried) {
    mock::MockServer server(fast_mock());
    server.start();
    const auto summary = run(test::config_for(server));
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_EQ(summary.retries, 0U);
}

TEST(StaleConnection, RetriedOnlyOnceThenNoResponse) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_before_response = true;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 10.0;
    cfg.concurrency =
        1;  // exactly one pre-warmed connection, so one request starts on a reused one
    cfg.workers = 1;
    const auto summary = run(cfg);

    EXPECT_GT(summary.total_requests, 1U);
    EXPECT_EQ(summary.errors_of(ErrorKind::NoResponse), summary.total_requests);
    EXPECT_EQ(summary.errors_of(ErrorKind::MidStreamDisconnect), 0U);
    EXPECT_EQ(summary.retries, 1U);
    EXPECT_EQ(server.request_count(), summary.total_requests + 1);
}

TEST(StaleConnection, FreshConnectionIsNotRetried) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_before_response = true;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    cfg.prewarm_connections = false;
    const auto summary = run(cfg);
    EXPECT_GT(summary.errors_of(ErrorKind::NoResponse), 0U);
    EXPECT_EQ(summary.retries, 0U);
}

TEST(StaleConnection, DisconnectAfterFirstByteIsNotRetried) {
    auto mock_cfg = fast_mock();
    mock_cfg.disconnect_after_tokens = 3;
    mock::MockServer server(mock_cfg);
    server.start();

    RunConfig cfg = test::config_for(server);
    const auto summary = run(cfg);
    EXPECT_GT(summary.errors_of(ErrorKind::MidStreamDisconnect), 0U);
    EXPECT_EQ(summary.errors_of(ErrorKind::NoResponse), 0U);
    EXPECT_EQ(summary.retries, 0U);
}

// --- what a retry is measured from, and when there is one ------------------------------------

namespace {

/// One connection's behaviour, once its request has been read.
struct Script {
    Duration wait{};         ///< before doing anything
    std::string send = "";   ///< then this
    bool stay_open = false;  ///< instead of closing the connection afterwards
};

const std::string kAnswer =
    "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n"
    "data: {\"choices\":[{\"delta\":{\"content\":\"x\"}}]}\n\n"
    "data: [DONE]\n\n";

/// Plays script i on the i-th connection, and the last one on all later ones.
class ScriptedServer {
public:
    explicit ScriptedServer(std::vector<Script> scripts) : scripts_(std::move(scripts)) {
        asio::co_spawn(io_, accept_loop(), asio::detached);
        thread_ = std::thread([this] { io_.run(); });
    }
    ~ScriptedServer() {
        io_.stop();
        thread_.join();
    }
    ScriptedServer(const ScriptedServer&) = delete;
    ScriptedServer& operator=(const ScriptedServer&) = delete;

    [[nodiscard]] std::string url() const {
        return "http://127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port()) + "/v1";
    }
    [[nodiscard]] int requests() const { return requests_; }

private:
    asio::awaitable<void> accept_loop() {
        for (std::size_t i = 0;; ++i) {
            auto socket = co_await acceptor_.async_accept(asio::use_awaitable);
            asio::co_spawn(io_,
                           serve(std::move(socket), scripts_[std::min(i, scripts_.size() - 1)]),
                           asio::detached);
        }
    }
    asio::awaitable<void> serve(asio::ip::tcp::socket socket, Script script) {
        std::string request;
        const auto [ec, n] = co_await asio::async_read_until(
            socket, asio::dynamic_buffer(request), "\r\n\r\n", asio::as_tuple(asio::use_awaitable));
        if (ec) {
            co_return;
        }
        // The body too: closing with unread data would reset the connection and lose `send`.
        const std::size_t body = std::stoul(request.substr(request.find("Content-Length: ") + 16));
        if (request.size() < n + body) {
            co_await asio::async_read(socket, asio::dynamic_buffer(request),
                                      asio::transfer_exactly(n + body - request.size()),
                                      asio::as_tuple(asio::use_awaitable));
        }
        ++requests_;
        asio::steady_timer timer(io_, script.wait);
        co_await timer.async_wait(asio::use_awaitable);
        co_await asio::async_write(socket, asio::buffer(script.send),
                                   asio::as_tuple(asio::use_awaitable));
        if (script.stay_open) {
            timer.expires_after(1h);
            co_await timer.async_wait(asio::use_awaitable);
        }
    }

    std::vector<Script> scripts_;
    asio::io_context io_;
    asio::ip::tcp::acceptor acceptor_{io_,
                                      asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0)};
    std::atomic<int> requests_{0};
    std::thread thread_;
};

/// Exactly one request, on the one pre-warmed (so reused) connection.
RunConfig one_request(const ScriptedServer& server, LoadMode mode = LoadMode::ConstantRate) {
    RunConfig cfg;
    cfg.url = server.url();
    cfg.model = "m";
    cfg.mode = mode;
    cfg.rate_per_s = 0.1;
    cfg.concurrency = 1;
    cfg.workers = 1;
    cfg.duration = 50ms;
    cfg.progress = false;
    return cfg;
}

stats::RequestRecord run_one(const RunConfig& cfg) {
    CapturingReporter reporter;
    (void)engine::Engine(cfg).run(reporter);
    EXPECT_EQ(reporter.records.size(), 1U);
    return reporter.records.empty() ? stats::RequestRecord{} : reporter.records.front();
}

}  // namespace

TEST(Retry, LatencyRunsFromThePlannedSendNotFromTheRetry) {
    for (const LoadMode mode : {LoadMode::ConstantRate, LoadMode::ClosedLoop}) {
        SCOPED_TRACE(static_cast<int>(mode));
        ScriptedServer server({{300ms, ""}, {50ms, kAnswer}});
        const auto rec = run_one(one_request(server, mode));
        EXPECT_EQ(rec.error, ErrorKind::None);
        EXPECT_EQ(rec.retries, 1U);
        EXPECT_EQ(server.requests(), 2);
        ASSERT_TRUE(rec.ttft().has_value());
        EXPECT_GE(*rec.ttft(), 350ms) << "the failed attempt (300 ms) and the retry (50 ms)";
        EXPECT_LT(*rec.ttft(), 700ms);
        EXPECT_GE(*rec.e2e(), *rec.ttft());
        EXPECT_LT(rec.sent - rec.scheduled, 100ms) << "`sent` is the first attempt";
    }
}

TEST(Retry, DoesNotRestartTheTtftLimit) {
    ScriptedServer server({{200ms, ""}, {250ms, kAnswer}});
    RunConfig cfg = one_request(server);
    cfg.ttft_timeout = 350ms;  // either attempt alone would be fast enough
    cfg.first_byte_timeout = 10s;
    const auto rec = run_one(cfg);
    EXPECT_EQ(rec.retries, 1U);
    EXPECT_EQ(rec.error, ErrorKind::TtftTimeout);
}

TEST(Retry, AtMostOnce) {
    ScriptedServer server({{0ms, ""}, {0ms, ""}, {0ms, kAnswer}});  // a third attempt would work
    const auto rec = run_one(one_request(server));
    EXPECT_EQ(rec.error, ErrorKind::NoResponse);
    EXPECT_EQ(rec.retries, 1U);
    EXPECT_EQ(server.requests(), 2);
}

TEST(Retry, NotAfterASingleResponseByte) {
    ScriptedServer server({{0ms, "H"}, {0ms, kAnswer}});
    const auto rec = run_one(one_request(server));
    EXPECT_EQ(rec.error, ErrorKind::MidStreamDisconnect);
    EXPECT_EQ(rec.retries, 0U);
    EXPECT_EQ(server.requests(), 1);
}

TEST(Retry, NotAfterATimeout) {
    ScriptedServer server({{0ms, "", true}, {0ms, kAnswer}});
    RunConfig cfg = one_request(server);
    cfg.first_byte_timeout = 200ms;
    const auto rec = run_one(cfg);
    EXPECT_EQ(rec.error, ErrorKind::FirstByteTimeout);
    EXPECT_EQ(rec.retries, 0U);
    EXPECT_EQ(server.requests(), 1);
}

TEST(Retry, NotOnAFreshConnection) {
    ScriptedServer server({{0ms, ""}, {0ms, kAnswer}});
    RunConfig cfg = one_request(server);
    cfg.prewarm_connections = false;
    const auto rec = run_one(cfg);
    EXPECT_EQ(rec.error, ErrorKind::NoResponse);
    EXPECT_EQ(rec.retries, 0U);
    EXPECT_EQ(server.requests(), 1);
}

// --- bug 2: streams that end without [DONE] or finish_reason ---------------------------------

namespace {

void expect_incomplete_and_unmeasured(const mock::MockConfig& mock_cfg, ErrorKind expected) {
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    const auto summary = run(cfg);

    EXPECT_GT(summary.errors_of(expected), 0U);
    EXPECT_EQ(summary.errors_of(expected), summary.error_count());
    EXPECT_EQ(summary.succeeded, 0U);
    EXPECT_FALSE(summary.tokens_estimated);
    EXPECT_EQ(summary.finished_unknown, 0U);
    EXPECT_EQ(summary.ttft.count, 0U);
    EXPECT_EQ(summary.tpot.count, 0U);
    EXPECT_EQ(summary.itl.count, 0U) << "gaps of a failed stream must not be recorded";
    EXPECT_EQ(summary.e2e.count, 0U);
}

}  // namespace

TEST(IncompleteStream, CleanEndWithoutTerminator) {
    auto mock_cfg = fast_mock();
    mock_cfg.end_stream_after_tokens = 3;
    expect_incomplete_and_unmeasured(mock_cfg, ErrorKind::IncompleteStream);
}

TEST(IncompleteStream, AbruptCloseOfACloseDelimitedBody) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_delimited = true;
    mock_cfg.disconnect_after_tokens = 3;
    expect_incomplete_and_unmeasured(mock_cfg, ErrorKind::IncompleteStream);
}

TEST(IncompleteStream, AbruptCloseOfAChunkedBodyIsMidStreamDisconnect) {
    auto mock_cfg = fast_mock();
    mock_cfg.disconnect_after_tokens = 3;
    expect_incomplete_and_unmeasured(mock_cfg, ErrorKind::MidStreamDisconnect);
}

TEST(IncompleteStream, CompleteCloseDelimitedBodySucceeds) {
    auto mock_cfg = fast_mock();
    mock_cfg.close_delimited = true;
    mock::MockServer server(mock_cfg);
    server.start();
    const auto summary = run(test::config_for(server));
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_GT(summary.itl.count, 0U);
}

// --- bug 3: dead servers ---------------------------------------------------------------------

TEST(DeadServer, PrewarmFailureAbortsBeforeTheRunStarts) {
    const RunConfig cfg = config_for_refused_port();
    CapturingReporter reporter;
    const auto started = tokstress::now();
    try {
        (void)engine::Engine(cfg).run(reporter);
        FAIL() << "expected StartupError";
    } catch (const engine::StartupError& e) {
        const std::string what = e.what();
        EXPECT_NE(what.find(cfg.url), std::string::npos) << what;
        EXPECT_NE(what.find("connect_refused"), std::string::npos) << what;
    }
    EXPECT_LT(tokstress::now() - started, 1s) << "must not wait out the duration";
    EXPECT_FALSE(reporter.started);
}

TEST(DeadServer, PoolPrewarmReportsTheFailure) {
    asio::io_context io;
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(refused_port());
    net::ConnectionPool pool(io.get_executor(), endpoint, nullptr, 0);
    std::atomic<std::size_t> opened{0};
    std::optional<ErrorKind> error;
    asio::co_spawn(
        io, [&]() -> asio::awaitable<void> { error = co_await pool.prewarm(3, 1s, opened); },
        asio::detached);
    io.run();
    EXPECT_EQ(error, ErrorKind::ConnectRefused);
    EXPECT_EQ(pool.open_connections(), 0U);
}

TEST(DeadServer, ClosedLoopSlotsBackOffAfterConnectFailures) {
    RunConfig cfg = config_for_refused_port();
    cfg.prewarm_connections = false;
    cfg.abort_after = 0s;
    const auto summary = run(cfg);

    EXPECT_GT(summary.errors_of(ErrorKind::ConnectRefused), 0U);
    EXPECT_FALSE(summary.abort_reason.has_value());
    // 50+100+200+400+500+500 ms: 7 attempts per slot in 2 s. (It was ~90 per slot per second.)
    EXPECT_LE(summary.total_requests, 4U * 7U);
    EXPECT_DOUBLE_EQ(summary.requests_per_s, 0.0) << "failures are not throughput";
    EXPECT_GT(summary.attempted_per_s, 0.0);
}

TEST(DeadServer, AbortAfterKeepsPartialResults) {
    RunConfig cfg = config_for_refused_port();
    cfg.prewarm_connections = false;
    cfg.abort_after = 1s;
    cfg.duration = 30s;
    CapturingReporter reporter;
    const auto started = tokstress::now();
    const auto summary = engine::Engine(cfg).run(reporter);

    EXPECT_LT(tokstress::now() - started, 5s);
    ASSERT_TRUE(summary.abort_reason.has_value());
    EXPECT_GE(summary.error_count(), 3U);
    EXPECT_EQ(reporter.records.size(), summary.total_requests) << "partial results are reported";
    EXPECT_GT(summary.attempted_per_s, 1.0) << "rates use the time measured, not all 30 s";
}

TEST(DeadServer, AbortAlsoStopsAnOpenLoopSchedule) {
    RunConfig cfg = config_for_refused_port();
    cfg.prewarm_connections = false;
    cfg.abort_after = 1s;
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 20.0;
    cfg.duration = 60s;
    const auto started = tokstress::now();
    const auto summary = run(cfg);
    EXPECT_TRUE(summary.abort_reason.has_value());
    EXPECT_LT(tokstress::now() - started, 3s);
}
