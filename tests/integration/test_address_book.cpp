#include <gtest/gtest.h>

#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/net/address_book.hpp"
#include "tokstress/net/connection_pool.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using net::AddressBook;

// The host is resolved once at startup, and again only after repeated connect failures.

namespace {

constexpr Duration kInterval = 200ms;

net::Endpoint endpoint(const std::string& host, const std::string& port) {
    net::Endpoint ep;
    ep.host = host;
    ep.port = port;
    return ep;
}

AddressBook::Addresses local(unsigned short port) {
    return {{asio::ip::address_v4::loopback(), port}};
}

unsigned short refused_port() {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    return acceptor.local_endpoint().port();
}

template <class Condition>
bool eventually(Condition condition) {
    const auto deadline = now() + 3s;
    while (!condition() && now() < deadline) {
        std::this_thread::sleep_for(2ms);
    }
    return condition();
}

}  // namespace

TEST(AddressBook, IpLiteralsNeedNoLookup) {
    const auto book = std::make_shared<AddressBook>(endpoint("127.0.0.1", "8000"));
    EXPECT_EQ(book->addresses(), local(8000));
    EXPECT_TRUE(book->resolve(1s));
    for (int i = 0; i < 10; ++i) {
        book->on_connect_failed();
    }
    EXPECT_EQ(book->lookups(), 0U);
}

TEST(AddressBook, SystemLookupFindsLocalhostAndReportsUnknownHosts) {
    EXPECT_FALSE(AddressBook::system_lookup(endpoint("localhost", "8000")).empty());
    EXPECT_TRUE(AddressBook::system_lookup(endpoint("no-such-host.invalid", "80")).empty());
}

TEST(AddressBook, ResolvesOnce) {
    const auto book = std::make_shared<AddressBook>(
        endpoint("host", "1"), [](const net::Endpoint&) { return local(1234); });
    EXPECT_TRUE(book->addresses().empty());
    EXPECT_TRUE(book->resolve(1s));
    EXPECT_TRUE(book->resolve(0s));
    EXPECT_EQ(book->addresses(), local(1234));
    EXPECT_EQ(book->lookups(), 1U);
}

TEST(AddressBook, FailedLookups) {
    const auto empty = std::make_shared<AddressBook>(
        endpoint("host", "1"), [](const net::Endpoint&) { return AddressBook::Addresses{}; });
    EXPECT_FALSE(empty->resolve(1s));
    const auto throwing = std::make_shared<AddressBook>(
        endpoint("host", "1"),
        [](const net::Endpoint&) -> AddressBook::Addresses { throw std::runtime_error("lookup"); });
    EXPECT_FALSE(throwing->resolve(1s));
}

TEST(AddressBook, TimeoutBoundsTheLookupAndZeroDoesNot) {
    std::promise<void> release;
    const auto gate = release.get_future().share();
    const auto book = std::make_shared<AddressBook>(endpoint("host", "1"), [gate](const auto&) {
        gate.wait();
        return local(1);
    });
    const auto started = now();
    EXPECT_FALSE(book->resolve(50ms));
    EXPECT_GE(now() - started, 50ms);
    EXPECT_LT(now() - started, 1s);
    std::thread releaser([&release] {
        std::this_thread::sleep_for(100ms);
        release.set_value();
    });
    EXPECT_TRUE(book->resolve(0s)) << "0 == no limit";
    releaser.join();
    EXPECT_EQ(book->lookups(), 1U) << "joined the lookup already running";
}

TEST(AddressBook, LooksUpAgainAfterThreeFailuresInARowButNotTooOften) {
    std::atomic<unsigned short> port{1};
    const auto book = std::make_shared<AddressBook>(
        endpoint("host", "1"), [&port](const auto&) { return local(port.load()); }, kInterval);
    ASSERT_TRUE(book->resolve(1s));
    port = 2;
    for (int i = 0; i < 100; ++i) {
        book->on_connect_failed();
    }
    EXPECT_EQ(book->lookups(), 1U) << "the last lookup was too recent";
    book->on_connected();
    std::this_thread::sleep_for(kInterval + 20ms);
    book->on_connect_failed();
    book->on_connect_failed();
    book->on_connected();
    book->on_connect_failed();
    book->on_connect_failed();
    EXPECT_EQ(book->lookups(), 1U) << "never three in a row";
    book->on_connect_failed();
    EXPECT_EQ(book->lookups(), 2U);
    EXPECT_TRUE(eventually([&] { return book->addresses() == local(2); }));
}

TEST(AddressBook, AFailedRefreshKeepsTheAddresses) {
    std::atomic<int> calls{0};
    const auto book = std::make_shared<AddressBook>(
        endpoint("host", "1"),
        [&calls](const auto&) { return ++calls == 1 ? local(1) : AddressBook::Addresses{}; },
        kInterval);
    ASSERT_TRUE(book->resolve(1s));
    std::this_thread::sleep_for(kInterval + 20ms);
    for (int i = 0; i < 3; ++i) {
        book->on_connect_failed();
    }
    EXPECT_TRUE(eventually([&] { return calls == 2; }));
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(book->addresses(), local(1));
}

TEST(AddressBook, ConnectionsShareOneLookupAndFollowAMovedServer) {
    mock::MockServer server{mock::MockConfig{}};
    server.start();
    std::atomic<unsigned short> port{refused_port()};
    const auto book = std::make_shared<AddressBook>(
        endpoint("host", "1"), [&port](const auto&) { return local(port.load()); }, kInterval);
    ASSERT_TRUE(book->resolve(1s));
    port = server.port();  // "moved"
    std::this_thread::sleep_for(kInterval + 20ms);

    asio::io_context io;
    net::ConnectionPool pool(io.get_executor(), endpoint("host", "1"), nullptr, 0, 8, book);
    const auto connect = [&] {
        std::optional<ErrorKind> err;
        asio::co_spawn(
            io,
            [&]() -> asio::awaitable<void> {
                auto lease = co_await pool.acquire(now() + 1s);
                const auto deadline = now() + 1s;
                EXPECT_TRUE((co_await pool.wait_to_connect(deadline)).granted);
                err = co_await pool.connect(lease.client, deadline);
            },
            asio::detached);
        io.run();
        io.restart();
        return err;
    };
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(connect(), ErrorKind::ConnectRefused);
    }
    EXPECT_TRUE(eventually([&] { return book->addresses() == local(server.port()); }));
    for (int i = 0; i < 5; ++i) {
        EXPECT_FALSE(connect().has_value());
    }
    EXPECT_EQ(book->lookups(), 2U);
}

TEST(AddressBook, UnresolvableHostFailsAtStartup) {
    RunConfig cfg;
    cfg.url = "http://no-such-host.invalid:80/v1";
    cfg.model = "m";
    cfg.prewarm_connections = false;
    cfg.progress = false;
    report::Reporter reporter;
    try {
        (void)engine::Engine(cfg).run(reporter);
        FAIL() << "should not start";
    } catch (const engine::StartupError& e) {
        EXPECT_NE(std::string(e.what()).find("cannot resolve host 'no-such-host.invalid'"),
                  std::string::npos);
    }
}

TEST(AddressBook, RunsAgainstAHostName) {
    mock::MockServer server{mock::MockConfig{}};
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.url = "http://localhost:" + std::to_string(server.port()) + "/v1";
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);
    EXPECT_GT(summary.succeeded, 0U);
    EXPECT_EQ(summary.error_count(), 0U);
}
