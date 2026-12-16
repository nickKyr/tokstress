#include <gtest/gtest.h>

#include <asio.hpp>
#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/net/http1_client.hpp"
#include "tokstress/net/http_client.hpp"
#include "tokstress/net/http_limits.hpp"
#include "tokstress/report/reporter.hpp"

using namespace tokstress;
using namespace std::chrono_literals;

// tokstress giving up is `request_timeout` / `ttft_timeout`; only the server closing the connection
// is a disconnect.

namespace {

constexpr auto kTtft = 10s;
constexpr auto kTotal = 200ms;

struct Script {
    std::string head;           ///< sent at once
    std::string drip;           ///< then sent every 20 ms, if not empty
    bool close_at_end = false;  ///< close after `head` instead of staying silent
};

struct Result {
    net::HttpOutcome outcome;
    Duration elapsed{};
};

asio::awaitable<void> serve(asio::ip::tcp::acceptor& acceptor, const Script& script) {
    auto [accept_ec, socket] = co_await acceptor.async_accept(asio::as_tuple(asio::use_awaitable));
    if (accept_ec) {
        co_return;
    }
    char request[4096];
    co_await socket.async_read_some(asio::buffer(request), asio::as_tuple(asio::use_awaitable));
    if (!script.head.empty()) {
        co_await asio::async_write(socket, asio::buffer(script.head),
                                   asio::as_tuple(asio::use_awaitable));
    }
    if (script.close_at_end) {
        co_return;
    }
    asio::steady_timer timer(co_await asio::this_coro::executor);
    for (;;) {
        timer.expires_after(20ms);
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
        if (!script.drip.empty()) {
            auto [ec, n] = co_await asio::async_write(socket, asio::buffer(script.drip),
                                                      asio::as_tuple(asio::use_awaitable));
            if (ec) {
                co_return;
            }
        }
    }
}

Result exchange(const Script& script, Duration ttft = kTtft, Duration total = kTotal,
                std::size_t body_bytes = 2, Duration first_byte = kTtft) {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(acceptor.local_endpoint().port());
    net::Http1Client client(io.get_executor(), endpoint, nullptr);

    Result result;
    asio::co_spawn(io, serve(acceptor, script), asio::detached);
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            co_await client.ensure_connected(1s);
            net::HttpRequest request;
            request.target = "/x";
            request.body.assign(body_bytes, 'x');
            const auto started = tokstress::now();
            // `false`: no body byte of these scripts is a token, so `ttft` stays in force.
            const net::SendDeadlines deadlines{started + first_byte, started + ttft,
                                               started + total};
            result.outcome = co_await client.send(
                request, [](std::string_view) { return false; }, deadlines, nullptr);
            result.elapsed = tokstress::now() - started;
            io.stop();
        },
        asio::detached);
    io.run_for(5s);
    return result;
}

void expect_timeout(const Script& script) {
    const Result r = exchange(script);
    EXPECT_FALSE(r.outcome.ok);
    EXPECT_EQ(to_string(r.outcome.error), "request_timeout");
    EXPECT_GE(r.elapsed, kTotal);
    EXPECT_LT(r.elapsed, 2s);
}

const std::string kOk = "HTTP/1.1 200 OK\r\n";
const std::string kChunked = kOk + "Transfer-Encoding: chunked\r\n\r\n";
const std::string kLength = kOk + "Content-Length: 100000\r\n\r\n";
const std::string kUnframed = kOk + "Connection: close\r\n\r\n";

}  // namespace

TEST(RequestTimeout, StallInEveryResponsePhase) {
    const std::vector<std::pair<const char*, std::string>> phases = {
        {"status line", "HTTP/1.1 2"},
        {"headers", kOk + "Content-Ty"},
        {"chunk size", kChunked},
        {"chunk data", kChunked + "a\r\n123"},
        {"trailer", kChunked + "0\r\n"},
        {"content-length body", kLength + "abc"},
        {"unframed body", kUnframed + "abc"},
    };
    for (const auto& [name, head] : phases) {
        SCOPED_TRACE(name);
        expect_timeout({head, "", false});
    }
}

TEST(RequestTimeout, DripFeedingDoesNotExtendTheDeadline) {
    for (const auto& head : {kChunked, kLength, kUnframed}) {
        SCOPED_TRACE(head);
        expect_timeout({head, head == kChunked ? "1\r\na\r\n" : "a", false});
    }
}

TEST(RequestTimeout, AppliesWhileSendingTheRequest) {
    // Far more than the socket buffers hold, against a server that reads only once.
    const Result r = exchange({"", "", false}, kTtft, kTotal, std::size_t{64} << 20U);
    EXPECT_EQ(to_string(r.outcome.error), "request_timeout");
}

TEST(RequestTimeout, BeforeTheFirstByteTheEarlierLimitNamesTheError) {
    EXPECT_EQ(exchange({"", "", false}, 100ms, 10s).outcome.error, ErrorKind::TtftTimeout);
    EXPECT_EQ(exchange({"", "", false}, 10s, 100ms).outcome.error, ErrorKind::RequestTimeout);
    EXPECT_EQ(exchange({"", "", false}, 10s, 10s, 2, 100ms).outcome.error,
              ErrorKind::FirstByteTimeout);
    EXPECT_EQ(exchange({"", "", false}, 100ms, 100ms, 2, 100ms).outcome.error,
              ErrorKind::FirstByteTimeout)
        << "ties go to the most specific limit";
}

TEST(RequestTimeout, FirstByteLimitNoLongerAppliesAfterTheFirstByte) {
    const Result r = exchange({kOk, "", false}, kTtft, kTotal, 2, 50ms);
    EXPECT_EQ(r.outcome.error, ErrorKind::RequestTimeout);
    EXPECT_GE(r.elapsed, kTotal);
}

TEST(RequestTimeout, BytesWithoutATokenDoNotSatisfyTheTtftLimit) {
    for (const auto& head : {kOk, kChunked, kLength, kUnframed}) {
        SCOPED_TRACE(head);
        const std::string drip = head == kChunked ? "1\r\na\r\n" : head == kOk ? "" : "a";
        EXPECT_EQ(to_string(exchange({head, drip, false}, 100ms, 10s).outcome.error),
                  "ttft_timeout");
    }
}

TEST(RequestTimeout, ServerCloseIsStillADisconnect) {
    EXPECT_EQ(exchange({kOk, "", true}).outcome.error, ErrorKind::MidStreamDisconnect);
    EXPECT_EQ(exchange({kChunked + "a\r\n123", "", true}).outcome.error,
              ErrorKind::MidStreamDisconnect);
    EXPECT_EQ(exchange({kLength + "abc", "", true}).outcome.error, ErrorKind::MidStreamDisconnect);
    EXPECT_EQ(exchange({"", "", true}).outcome.error, ErrorKind::NoResponse);
    EXPECT_TRUE(exchange({kUnframed + "abc", "", true}).outcome.ok) << "EOF ends an unframed body";
}

TEST(ResponseLimits, ALineThatNeverEndsIsMalformedNotATimeout) {
    // 16 KiB every 20 ms, forever: the 64 KiB line limit ends it, not the 5 s request limit. The
    // error kind says which; the time is only bounded by that limit, slow builds (TSan) included.
    constexpr auto kLimit = 5s;
    const std::string drip(std::size_t{16} << 10U, 'x');
    for (const auto& [name, head] : std::vector<std::pair<std::string, std::string>>{
             {"status line", "HTTP/1.1 200 "},
             {"header line", kOk + "X-Long: "},
             {"chunk-size line", kChunked + "5;ext="},
             {"trailer", kChunked + "0\r\nX-Trailer: "},
         }) {
        SCOPED_TRACE(name);
        const Result r = exchange({head, drip}, kTtft, kLimit);
        EXPECT_EQ(to_string(r.outcome.error), "malformed_response") << "not request_timeout";
        EXPECT_LT(r.elapsed, kLimit);
    }
}

TEST(ResponseLimits, TooManyHeadersAreMalformed) {
    // Each header line is short, but together they pass 64 KiB.
    std::string headers;
    for (int i = 0; headers.size() <= net::kMaxHeaderBytes; ++i) {
        headers += "X-Header-" + std::to_string(i) + ": value\r\n";
    }
    const Result r = exchange({kOk + headers + "Content-Length: 2\r\n\r\nok", "", true}, kTtft, 5s);
    EXPECT_EQ(to_string(r.outcome.error), "malformed_response");
}

TEST(ResponseLimits, LargeButReasonableHeadersAreFine) {
    // 32 KiB of headers, one of them a 16 KiB line: well within both limits.
    std::string headers = "X-Big: " + std::string(std::size_t{16} << 10U, 'b') + "\r\n";
    for (int i = 0; headers.size() < (std::size_t{32} << 10U); ++i) {
        headers += "X-Header-" + std::to_string(i) + ": value\r\n";
    }
    const Result r = exchange({kOk + headers + "Content-Length: 2\r\n\r\nok", "", true}, kTtft, 5s);
    EXPECT_TRUE(r.outcome.ok) << to_string(r.outcome.error);
    EXPECT_EQ(r.outcome.status, 200);
}

TEST(Http10, KeepsTheConnectionOnlyWithConnectionKeepAlive) {
    // The server stays silent after the response: whether the connection is kept is the client's
    // own reading of the response, not a close it saw.
    const std::string body = "Content-Length: 2\r\n\r\nok";
    struct Case {
        std::string name;
        std::string head;
        bool keep_alive;
    };
    for (const auto& c : std::vector<Case>{
             {"HTTP/1.0", "HTTP/1.0 200 OK\r\n" + body, false},
             {"HTTP/1.0 with keep-alive", "HTTP/1.0 200 OK\r\nConnection: keep-alive\r\n" + body,
              true},
             {"HTTP/1.0 with Keep-Alive", "HTTP/1.0 200 OK\r\nConnection: Keep-Alive\r\n" + body,
              true},
             {"HTTP/1.1", kOk + body, true},
             {"HTTP/1.1 with close", kOk + "Connection: close\r\n" + body, false},
         }) {
        SCOPED_TRACE(c.name);
        const Result r = exchange({c.head, ""}, kTtft, 5s);
        EXPECT_TRUE(r.outcome.ok) << to_string(r.outcome.error);
        EXPECT_EQ(r.outcome.keep_alive, c.keep_alive);
    }
}

TEST(Redirect, Any3xxIsAnHttpErrorWithItsLocation) {
    for (const int status : {301, 302, 303, 307, 308}) {
        SCOPED_TRACE(status);
        const std::string head = "HTTP/1.1 " + std::to_string(status) +
                                 " Moved\r\nLocation: https://h/v1/chat/completions\r\n"
                                 "Content-Length: 0\r\n\r\n";
        const Result r = exchange({head, ""}, kTtft, 5s);
        EXPECT_EQ(to_string(r.outcome.error), "http_error");
        EXPECT_EQ(r.outcome.status, status);
        EXPECT_EQ(r.outcome.location, "https://h/v1/chat/completions");
    }
    // 304 Not Modified has no Location: still an error, with nothing to point to.
    const Result r = exchange({"HTTP/1.1 304 Not Modified\r\n\r\n", ""}, kTtft, 5s);
    EXPECT_EQ(to_string(r.outcome.error), "http_error");
    EXPECT_EQ(r.outcome.status, 304);
    EXPECT_TRUE(r.outcome.location.empty());
    // A Location on any other status is not a redirect and is not kept.
    const Result not_found = exchange(
        {"HTTP/1.1 404 Not Found\r\nLocation: /x\r\nContent-Length: 0\r\n\r\n", ""}, kTtft, 5s);
    EXPECT_TRUE(not_found.outcome.location.empty());
}

TEST(Redirect, TheLocationIsMadePrintableCappedAndMasked) {
    const auto location_of = [](const std::string& value) {
        return exchange({"HTTP/1.1 301 Moved\r\nLocation: " + value + "\r\n\r\n", ""}, kTtft, 5s)
            .outcome.location;
    };
    // An escape sequence that would recolour (or worse) the terminal it is printed to.
    EXPECT_EQ(location_of("https://h/\x1b]0;pwned\x07\x1b[31mred"), "https://h/?]0;pwned??[31mred");
    // 10 KB: kept to the cap, ending in "...".
    const std::string kept = location_of("https://h/" + std::string(10'240, 'a'));
    EXPECT_EQ(kept.size(), net::kMaxLocationChars);
    EXPECT_TRUE(kept.ends_with("...")) << kept;
    // Credentials never get as far as a message.
    EXPECT_EQ(location_of("https://user:s3cret@h/v1"), "https://***@h/v1");
}

TEST(UnframedBody, IsNotKeptInMemoryAsItArrives) {
    // A body with neither Content-Length nor chunking ends at EOF. What has been delivered must
    // not stay in the read buffer: if it did, each piece would sit further into a growing buffer,
    // at a new address every time. Reused, the buffer hands them out from a few addresses.
    constexpr std::size_t kBody = std::size_t{8} << 20U;
    const Script script{kUnframed + std::string(kBody, 'x'), "", true};
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(io,
                                     asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(acceptor.local_endpoint().port());
    net::Http1Client client(io.get_executor(), endpoint, nullptr);

    net::HttpOutcome outcome;
    std::size_t received = 0;
    std::size_t pieces = 0;
    std::set<const char*> addresses;
    asio::co_spawn(io, serve(acceptor, script), asio::detached);
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            co_await client.ensure_connected(1s);
            net::HttpRequest request;
            request.target = "/x";
            const auto started = tokstress::now();
            const net::SendDeadlines deadlines{started + 10s, started + 10s, started + 10s};
            outcome = co_await client.send(
                request,
                [&](std::string_view piece) {
                    received += piece.size();
                    ++pieces;
                    addresses.insert(piece.data());
                    return false;
                },
                deadlines, nullptr);
            io.stop();
        },
        asio::detached);
    io.run_for(10s);

    EXPECT_TRUE(outcome.ok) << to_string(outcome.error);
    EXPECT_EQ(received, kBody);
    ASSERT_GT(pieces, 10U) << "the body must arrive in many reads for this test to mean anything";
    EXPECT_LE(addresses.size(), 3U) << "in " << pieces << " pieces";
}

TEST(RequestTimeout, PassedDeadlineSendsNothingAndKeepsTheConnection) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 1ms;
    mock::MockServer server(mock_cfg);
    server.start();
    asio::io_context io;
    net::Endpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = std::to_string(server.port());
    net::Http1Client client(io.get_executor(), endpoint, nullptr);
    asio::co_spawn(
        io,
        [&]() -> asio::awaitable<void> {
            co_await client.ensure_connected(1s);
            const auto past = tokstress::now() - 1ms;
            const auto future = tokstress::now() + 1h;
            net::HttpRequest request;
            request.target = "/v1/chat/completions";
            request.body = "{}";
            for (const auto& d : {net::SendDeadlines{past, future, future},
                                  net::SendDeadlines{future, past, future},
                                  net::SendDeadlines{future, future, past}}) {
                const auto outcome = co_await client.send(
                    request, [](std::string_view) { return true; }, d, nullptr);
                EXPECT_FALSE(outcome.request_sent);
                EXPECT_NE(outcome.error, ErrorKind::None);
                EXPECT_TRUE(client.is_open());
            }
            const auto outcome = co_await client.send(
                request, [](std::string_view) { return true; },
                net::SendDeadlines{future, future, future}, nullptr);
            EXPECT_TRUE(outcome.ok) << "the connection is still usable";
            EXPECT_TRUE(outcome.request_sent);
        },
        asio::detached);
    io.run();
    EXPECT_EQ(server.request_count(), 1U);
}

TEST(RequestTimeout, SlowStreamIsReportedEndToEnd) {
    mock::MockConfig mock_cfg;
    mock_cfg.ttft = 5ms;
    mock_cfg.itl = 50ms;  // each gap is far below the limit; the whole response is far above it
    mock_cfg.output_tokens = 100;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.request_timeout = 300ms;
    report::Reporter reporter;
    const auto summary = engine::Engine(cfg).run(reporter);

    EXPECT_GT(summary.total_requests, 0U);
    EXPECT_EQ(summary.errors_of(ErrorKind::RequestTimeout), summary.total_requests);
    EXPECT_EQ(summary.retries, 0U);
    EXPECT_EQ(summary.itl.count, 0U);
}
