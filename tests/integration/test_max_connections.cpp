#include <gtest/gtest.h>

#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <span>
#include <string>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

class Capture final : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& /*summary*/,
                   std::span<const stats::RequestRecord> recs) override {
        records.assign(recs.begin(), recs.end());
    }
    std::vector<stats::RequestRecord> records;
};

mock::MockConfig slow_mock() {
    mock::MockConfig cfg;
    cfg.ttft = 50ms;
    cfg.itl = 1ms;
    cfg.output_tokens = 3;
    return cfg;
}

/// 40/s against a server that needs ~50 ms per request on one connection: a growing queue.
RunConfig overloaded(const mock::MockServer& server) {
    RunConfig cfg = test::config_for(server);
    cfg.mode = LoadMode::ConstantRate;
    cfg.rate_per_s = 40.0;
    cfg.duration = 1s;
    cfg.workers = 4;
    cfg.max_connections = 1;
    return cfg;
}

net::Endpoint local_endpoint(unsigned short port) {
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(port);
    return endpoint;
}

}  // namespace

// --- pool ------------------------------------------------------------------------------------

TEST(ConnectionPoolLimit, WaitersAreServedInFifoOrder) {
    asio::io_context io;
    net::ConnectionPool pool(io.get_executor(), local_endpoint(1), nullptr, 1);
    std::vector<int> order;
    const auto user = [&](int id) -> asio::awaitable<void> {
        auto lease = co_await pool.acquire(tokstress::now() + 5s);
        EXPECT_NE(lease.client, nullptr);
        EXPECT_EQ(lease.waited > Duration::zero(), id > 0) << "only the first one finds it free";
        order.push_back(id);
        asio::steady_timer timer(io, 5ms);
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        pool.release(lease.client, id % 2 == 0);  // closed or not: the slot is passed on
    };
    for (int id = 0; id < 5; ++id) {
        asio::co_spawn(io, user(id), asio::detached);
    }
    io.run();
    EXPECT_EQ(order, (std::vector<int>{0, 1, 2, 3, 4}));
    EXPECT_EQ(pool.waiting(), 0U);
}

TEST(ConnectionPoolIdle, ClosesWhatIsIdleTooLongAndReusesTheRest) {
    mock::MockServer server(slow_mock());
    server.start();
    for (const Duration max_idle : {Duration(50ms), Duration::zero()}) {
        std::atomic<std::size_t> opened{0};
        asio::io_context io;
        net::ConnectionPool pool(io.get_executor(), local_endpoint(server.port()), nullptr, 2, 8,
                                 nullptr, max_idle);
        bool done = false;
        asio::co_spawn(
            io,
            [&]() -> asio::awaitable<void> {
                asio::steady_timer timer(io);
                const auto sleep = [&](Duration d) {
                    timer.expires_after(d);
                    return timer.async_wait(asio::as_tuple(asio::use_awaitable));
                };
                co_await pool.prewarm(2, 1s, opened);
                co_await sleep(80ms);
                pool.restart_idle_clock();
                auto a = co_await pool.acquire(tokstress::now() + 1s);
                EXPECT_TRUE(a.client->is_open()) << "idle since restart_idle_clock() only";
                co_await sleep(80ms);
                pool.release(a.client, true);  // fresh, while the other one is now too old
                auto b = co_await pool.acquire(tokstress::now() + 1s);
                EXPECT_TRUE(b.client->is_open());
                EXPECT_EQ(b.client, a.client);
                EXPECT_EQ(pool.open_connections(), max_idle > Duration::zero() ? 1U : 2U);
                auto c = co_await pool.acquire(tokstress::now() + 1s);
                EXPECT_NE(c.client, nullptr) << "its slot was freed";
                EXPECT_EQ(c.client->is_open(), max_idle == Duration::zero());
                done = true;
            },
            asio::detached);
        io.run();
        EXPECT_TRUE(done);
    }
}

TEST(ConnectionPoolLimit, TimesOutAndLeavesTheQueue) {
    asio::io_context io;
    net::ConnectionPool pool(io.get_executor(), local_endpoint(1), nullptr, 1);
    bool done = false;
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            auto first = co_await pool.acquire(tokstress::now() + 1s);
            auto second = co_await pool.acquire(tokstress::now() + 20ms);
            EXPECT_EQ(second.client, nullptr);
            EXPECT_GE(second.waited, 19ms);
            EXPECT_EQ(pool.waiting(), 0U);
            pool.release(first.client, false);
            auto third = co_await pool.acquire(tokstress::now() + 1s);
            EXPECT_NE(third.client, nullptr) << "a timed-out waiter must not keep the slot";
            EXPECT_EQ(third.waited, Duration::zero());
            done = true;
        },
        asio::detached);
    io.run();
    EXPECT_TRUE(done);
}

TEST(ConnectionPoolLimit, UnlimitedNeverWaitsAndPrewarmRespectsTheCap) {
    mock::MockServer server(slow_mock());
    server.start();
    std::atomic<std::size_t> opened{0};
    asio::io_context io;
    net::ConnectionPool unlimited(io.get_executor(), local_endpoint(server.port()), nullptr, 0);
    net::ConnectionPool capped(io.get_executor(), local_endpoint(server.port()), nullptr, 2);
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            for (int i = 0; i < 10; ++i) {
                const auto lease = co_await unlimited.acquire(tokstress::now());
                EXPECT_NE(lease.client, nullptr);
                EXPECT_EQ(lease.waited, Duration::zero());
            }
            co_await capped.prewarm(10, 1s, opened);
        },
        asio::detached);
    io.run();
    EXPECT_EQ(unlimited.open_connections(), 10U);
    EXPECT_EQ(capped.open_connections(), 2U);
}

// --- end to end ------------------------------------------------------------------------------

TEST(MaxConnections, WaitIsPartOfTtftAndReportedSeparately) {
    mock::MockServer server(slow_mock());
    server.start();
    Capture capture;
    const auto summary = engine::Engine(overloaded(server)).run(capture);

    EXPECT_EQ(server.peak_connections(), 1U) << "4 workers, but only 1 connection allowed";
    EXPECT_EQ(summary.total_requests, 40U) << "the schedule does not slow down";
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_GT(summary.connection_waits, 30U);
    EXPECT_FALSE(summary.waits_to_connect()) << "the wait is what --max-connections asked for";
    EXPECT_TRUE(summary.waits_for_free_connection());
    EXPECT_GT(to_millis(summary.connection_wait.p50), 100.0);
    // A configured limit must not look like a slow client: the wait counts as connection_wait,
    // not schedule_delay. Were it counted in both, schedule_delay would be about as long as the
    // wait itself; a busy machine adds milliseconds to it, not a quarter of a growing queue.
    EXPECT_LT(summary.schedule_delay.p50, summary.connection_wait.p50 / 4)
        << "a configured limit must not look like a slow client";

    const stats::RequestRecord* last = nullptr;
    for (const auto& rec : capture.records) {
        ASSERT_TRUE(rec.ttft().has_value());
        // TTFT runs from the planned time: wait, then the server's 50 ms.
        EXPECT_GE(*rec.ttft(), rec.connection_wait + 49ms);
        EXPECT_GE(rec.sent - rec.scheduled, rec.connection_wait);
        if (last == nullptr || rec.seq > last->seq) {
            last = &rec;
        }
    }
    // Slot 39 was planned at 975 ms but 39 requests of >= 50 ms were ahead of it.
    EXPECT_GT(to_millis(last->connection_wait), 800.0);
}

TEST(MaxConnections, UnlimitedByDefault) {
    mock::MockServer server(slow_mock());
    server.start();
    RunConfig cfg = overloaded(server);
    cfg.max_connections = 0;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_EQ(summary.connection_waits, 0U);
    EXPECT_GT(server.peak_connections(), 1U);
}

TEST(MaxConnections, WaitTimeoutIsNotBlamedOnTheServer) {
    auto mock_cfg = slow_mock();
    mock_cfg.itl = 10ms;
    mock_cfg.output_tokens = 60;  // meets the TTFT limit, then holds the connection for 600 ms
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = overloaded(server);
    cfg.ttft_timeout = 200ms;
    cfg.abort_after = 0s;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    const auto never_sent = summary.errors_of(ErrorKind::ConnectionWaitTimeout);
    EXPECT_GT(never_sent, 0U);
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(server.request_count() + never_sent, summary.total_requests);
    EXPECT_EQ(summary.errors_of(ErrorKind::FirstByteTimeout), 0U);
}

TEST(MaxConnections, NeverSentIsConnectionWaitTimeoutWhicheverLimitFires) {
    // Limits that have passed before anything can be sent, with and without queueing.
    struct Limits {
        const char* name;
        Duration first_byte, ttft, request;
    };
    for (const auto& limits : {Limits{"first byte", 1ns, 10s, 10s}, Limits{"ttft", 10s, 1ns, 10s},
                               Limits{"request", 10s, 10s, 1ns}}) {
        for (const unsigned cap : {0U, 1U}) {
            SCOPED_TRACE(testing::Message() << limits.name << ", max_connections " << cap);
            mock::MockServer server(slow_mock());
            server.start();
            RunConfig cfg = overloaded(server);
            cfg.duration = 300ms;
            cfg.max_connections = cap;
            cfg.first_byte_timeout = limits.first_byte;
            cfg.ttft_timeout = limits.ttft;
            cfg.request_timeout = limits.request;
            cfg.abort_after = 0s;
            report::Reporter reporter;
            const auto summary = engine::Engine(cfg).run(reporter);
            EXPECT_GT(summary.total_requests, 0U);
            EXPECT_EQ(summary.errors_of(ErrorKind::ConnectionWaitTimeout), summary.total_requests);
            EXPECT_EQ(server.request_count(), 0U) << "nothing may reach the server";
        }
    }
}

TEST(MaxConnections, TtftTimeoutOnlyForRequestsThatWereSent) {
    // Held connections and short limits: a mix of both errors.
    auto mock_cfg = slow_mock();
    mock_cfg.itl = 10ms;
    mock_cfg.output_tokens = 30;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = overloaded(server);
    cfg.ttft_timeout = 100ms;
    cfg.abort_after = 0s;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    const auto never_sent = summary.errors_of(ErrorKind::ConnectionWaitTimeout);
    EXPECT_GT(never_sent, 0U);
    EXPECT_EQ(server.request_count(), summary.total_requests - never_sent)
        << "every other request, ttft_timeout included, reached the server";
}

TEST(MaxConnections, WarnsIfTheCapDoesNotSplitEvenly) {
    using engine::connection_split_warning;
    EXPECT_FALSE(connection_split_warning(0, 8).has_value()) << "unlimited";
    EXPECT_FALSE(connection_split_warning(8, 8).has_value());
    EXPECT_FALSE(connection_split_warning(24, 8).has_value());
    const auto fewer = connection_split_warning(3, 8);
    ASSERT_TRUE(fewer.has_value());
    EXPECT_NE(fewer->find("smaller than the number of workers (8): only 3 workers"),
              std::string::npos)
        << *fewer;
    const auto uneven = connection_split_warning(10, 8);
    ASSERT_TRUE(uneven.has_value());
    EXPECT_NE(uneven->find("not divisible by the number of workers (8): some workers get 1"),
              std::string::npos)
        << *uneven;
}

TEST(MaxConnections, ClosedLoopBelowConcurrencyQueuesToo) {
    mock::MockServer server(slow_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 8;
    cfg.workers = 2;
    cfg.max_connections = 4;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_LE(server.peak_connections(), 4U);
    EXPECT_EQ(summary.error_count(), 0U);
    EXPECT_GT(summary.connection_waits, summary.total_requests / 2);
    EXPECT_GT(to_millis(summary.ttft.p50), 90.0) << "one request ahead, then 50 ms of its own";
}

TEST(MaxConnections, TruncatedWhileQueueingStillShowsTheWait) {
    mock::MockServer server(slow_mock());
    server.start();
    RunConfig cfg = overloaded(server);
    cfg.drain_timeout = 50ms;
    Capture capture;
    const auto summary = engine::Engine(cfg).run(capture);
    EXPECT_GT(summary.truncated, 0U);
    std::size_t queued = 0;
    for (const auto& rec : capture.records) {
        if (rec.truncated && rec.sent == TimePoint{}) {
            ++queued;
            EXPECT_GT(rec.connection_wait, Duration::zero());
            EXPECT_EQ(rec.schedule_delay(), Duration::zero());
        }
    }
    EXPECT_GT(queued, 0U);
}

TEST(PinThreads, RunsNormallyWhereverItIsOrIsNotSupported) {
    mock::MockServer server(slow_mock());
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.pin_threads = true;
    cfg.duration = 300ms;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
}
