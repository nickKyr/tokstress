#include "tokstress/mock/mock_server.hpp"

#include <algorithm>
#include <array>
#include <asio/experimental/awaitable_operators.hpp>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <sstream>
#include <utility>

namespace tokstress::mock {

namespace {

using namespace asio::experimental::awaitable_operators;

[[nodiscard]] std::string_view trim(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) {
        ++b;
    }
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) {
        --e;
    }
    return s.substr(b, e - b);
}

[[nodiscard]] std::string ascii_lower(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

[[nodiscard]] std::string to_hex(std::size_t n) {
    std::ostringstream oss;
    oss << std::hex << n;
    return oss.str();
}

asio::awaitable<bool> write_all(asio::ip::tcp::socket& socket, std::string_view data) {
    std::size_t written = 0;
    while (written < data.size()) {
        auto [ec, n] = co_await socket.async_write_some(
            asio::buffer(data.data() + written, data.size() - written),
            asio::as_tuple(asio::use_awaitable));
        if (ec) {
            co_return false;
        }
        written += n;
    }
    co_return true;
}

asio::awaitable<bool> write_chunk(asio::ip::tcp::socket& socket, std::string_view data) {
    // One write for the whole chunk (size line + data + trailing CRLF) rather than three, so a
    // token never waits on more than one write/flush cycle.
    std::string framed = to_hex(data.size());
    framed += "\r\n";
    framed += data;
    framed += "\r\n";
    co_return co_await write_all(socket, framed);
}

asio::awaitable<void> delay(asio::any_io_executor executor, Duration d) {
    if (d <= Duration::zero()) {
        co_return;
    }
    asio::steady_timer timer(executor);
    timer.expires_after(d);
    co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
}

[[nodiscard]] Duration jitter(std::mt19937_64& rng, Duration base, Duration spread) {
    if (spread <= Duration::zero()) {
        return base;
    }
    std::uniform_int_distribution<std::int64_t> dist(-spread.count(), spread.count());
    const auto value = base.count() + dist(rng);
    return Duration(value < 0 ? 0 : value);
}

}  // namespace

MockServer::MockServer(MockConfig default_config) : default_config_(std::move(default_config)) {}

MockServer::~MockServer() {
    stop();
}

void MockServer::start(unsigned short port) {
    start_time_ = tokstress::now();
    const asio::ip::tcp::endpoint endpoint(
        default_config_.ipv6 ? asio::ip::address(asio::ip::address_v6::loopback())
                             : asio::ip::address(asio::ip::address_v4::loopback()),
        port);
    acceptor_ = std::make_unique<asio::ip::tcp::acceptor>(io_context_, endpoint.protocol());
    acceptor_->set_option(asio::ip::tcp::acceptor::reuse_address(true));
    acceptor_->bind(endpoint);
    acceptor_->listen(default_config_.listen_backlog);
    port_ = acceptor_->local_endpoint().port();
    asio::co_spawn(io_context_, accept_loop(), asio::detached);
    thread_ = std::thread([this] {
        try {
            run_event_loop();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "tokstress mock: uncaught exception: %s\n", e.what());
        }
    });
}

void MockServer::stop() {
    if (!thread_.joinable()) {
        return;
    }
    io_context_.stop();
    thread_.join();
}

void MockServer::drop_connections() {
    asio::post(io_context_, [this] {
        for (auto* socket : open_sockets_) {
            asio::error_code ec;
            // Dropping the connection on purpose: nothing to do if it fails.
            // NOLINTNEXTLINE(bugprone-unused-return-value)
            socket->set_option(asio::socket_base::linger(true, 0), ec);  // reset, not FIN
            // Dropping the connection on purpose: nothing to do if it fails.
            // NOLINTNEXTLINE(bugprone-unused-return-value)
            socket->close(ec);
        }
    });
}

std::string MockServer::base_url() const {
    return std::string(default_config_.ipv6 ? "http://[::1]:" : "http://127.0.0.1:") +
           std::to_string(port_);
}

std::vector<ReceivedRequest> MockServer::received_requests() const {
    std::lock_guard<std::mutex> lock(received_mutex_);
    return received_;
}

std::vector<SlotEvent> MockServer::slot_events() const {
    std::lock_guard<std::mutex> lock(received_mutex_);
    return slot_events_;
}

SendDelay MockServer::send_delay() const {
    std::vector<Duration> sorted;
    {
        std::lock_guard<std::mutex> lock(received_mutex_);
        sorted = send_delays_;
    }
    SendDelay out;
    if (sorted.empty()) {
        return out;
    }
    std::sort(sorted.begin(), sorted.end());
    const auto at = [&](std::size_t percent) {
        return sorted[(sorted.size() - 1) * percent / 100];
    };
    out.count = sorted.size();
    out.p50 = at(50);
    out.p90 = at(90);
    out.p99 = at(99);
    out.max = sorted.back();
    return out;
}

void MockServer::run_event_loop() {
    run_precise(io_context_, default_config_.spin, [this]() -> std::optional<TimePoint> {
        return deadlines_.empty() ? std::nullopt : std::optional(*deadlines_.begin());
    });
}

asio::awaitable<void> MockServer::token_delay(Duration d) {
    if (d <= Duration::zero()) {
        co_return;
    }
    // Unregisters even if the coroutine is destroyed while suspended (server shutdown).
    struct Registration {
        std::multiset<TimePoint>& set;
        std::multiset<TimePoint>::iterator it;
        Registration(std::multiset<TimePoint>& s, TimePoint t) : set(s), it(s.insert(t)) {}
        ~Registration() { set.erase(it); }
        Registration(const Registration&) = delete;
        Registration& operator=(const Registration&) = delete;
        Registration(Registration&&) = delete;
        Registration& operator=(Registration&&) = delete;
    };
    asio::steady_timer timer(io_context_);
    timer.expires_after(d);
    const Registration registration(deadlines_, timer.expiry());
    co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
}

void MockServer::log_slot_event(SlotEvent event) {
    if (!default_config_.record_slot_events) {
        return;
    }
    std::lock_guard<std::mutex> lock(received_mutex_);
    slot_events_.push_back(event);
}

asio::awaitable<std::uint64_t> MockServer::acquire_slot() {
    const std::uint64_t request = slot_requests_++;
    log_slot_event({SlotEvent::Kind::Arrived, request});
    if (active_streams_ < default_config_.max_parallel) {
        ++active_streams_;
        log_slot_event({SlotEvent::Kind::Started, request, /*waited=*/false});
        co_return request;
    }
    // Woken by release_slot(), which hands its slot over without freeing it, so a request that
    // arrives meanwhile cannot overtake the queue.
    asio::steady_timer timer(io_context_, asio::steady_timer::time_point::max());
    // Unregisters even if the coroutine is destroyed while suspended (server shutdown).
    struct Registration {
        std::deque<asio::steady_timer*>& waiters;
        asio::steady_timer* timer;
        Registration(std::deque<asio::steady_timer*>& w, asio::steady_timer* t)
            : waiters(w), timer(t) {
            waiters.push_back(timer);
        }
        ~Registration() {
            const auto it = std::find(waiters.begin(), waiters.end(), timer);
            if (it != waiters.end()) {
                waiters.erase(it);
            }
        }
        Registration(const Registration&) = delete;
        Registration& operator=(const Registration&) = delete;
        Registration(Registration&&) = delete;
        Registration& operator=(Registration&&) = delete;
    };
    const Registration registration(slot_waiters_, &timer);
    co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
    log_slot_event({SlotEvent::Kind::Started, request, /*waited=*/true});
    co_return request;
}

void MockServer::release_slot(std::uint64_t request) {
    log_slot_event({SlotEvent::Kind::Finished, request});
    if (!slot_waiters_.empty()) {
        asio::steady_timer* next = slot_waiters_.front();
        slot_waiters_.pop_front();
        next->cancel();
        return;
    }
    --active_streams_;
}

asio::awaitable<void> MockServer::accept_loop() {
    // `co_spawn(..., asio::detached)` has nowhere to deliver an exception - left uncaught
    // anywhere in this call chain, asio calls std::terminate() and takes the whole process down
    // over one bad request or a transient allocation failure under load. A test server must
    // survive whatever its (possibly buggy, mid-development) client throws at it, so every step
    // here - accepting, and spawning the handler - is defensive, not just the handler itself.
    for (;;) {
        try {
            auto [ec, socket] =
                co_await acceptor_->async_accept(asio::as_tuple(asio::use_awaitable));
            if (ec) {
                if (ec == asio::error::operation_aborted || !acceptor_->is_open()) {
                    co_return;  // server stopping
                }
                // Transient, so never stop accepting over it. A connection that died in the queue
                // (EINVAL on macOS) is consumed by the failed accept; running out of descriptors is
                // not, and must not spin.
                if (ec == asio::error::no_descriptors) {
                    co_await delay(io_context_.get_executor(), std::chrono::milliseconds(1));
                }
                continue;
            }
            asio::error_code nodelay_ec;
            // A failure only leaves Nagle on, and the tests check the mock's timing.
            // NOLINTNEXTLINE(bugprone-unused-return-value)
            socket.set_option(asio::ip::tcp::no_delay(true), nodelay_ec);
            asio::co_spawn(io_context_, serve_connection(std::move(socket)), asio::detached);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "tokstress mock: accept_loop exception: %s\n", e.what());
        }
    }
}

asio::awaitable<void> MockServer::serve_connection(asio::ip::tcp::socket socket) {
    // Unregisters even if the coroutine is destroyed while suspended (server shutdown).
    struct Registration {
        std::set<asio::ip::tcp::socket*>& set;
        asio::ip::tcp::socket* socket;
        Registration(std::set<asio::ip::tcp::socket*>& s, asio::ip::tcp::socket* p)
            : set(s), socket(p) {
            set.insert(socket);
        }
        ~Registration() { set.erase(socket); }
        Registration(const Registration&) = delete;
        Registration& operator=(const Registration&) = delete;
        Registration(Registration&&) = delete;
        Registration& operator=(Registration&&) = delete;
    };
    const Registration registration(open_sockets_, &socket);
    accepted_connections_.fetch_add(1);
    peak_connections_ = std::max(peak_connections_.load(), open_sockets_.size());
    try {
        co_await serve_connection_impl(socket);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "tokstress mock: serve_connection exception: %s\n", e.what());
    }
}

asio::awaitable<void> MockServer::serve_connection_impl(asio::ip::tcp::socket& socket) {
    std::mt19937_64 rng(std::random_device{}());
    for (;;) {
        std::string buf;
        std::size_t pos = 0;
        // A non-negative constant, 64 KiB.
        // NOLINTNEXTLINE(bugprone-signed-bitwise)
        std::array<char, 1 << 16> read_arr{};

        const auto fill = [&]() -> asio::awaitable<bool> {
            auto [ec, n] = co_await socket.async_read_some(asio::buffer(read_arr),
                                                           asio::as_tuple(asio::use_awaitable));
            if (ec || n == 0) {
                co_return false;
            }
            buf.append(read_arr.data(), n);
            co_return true;
        };

        if (default_config_.idle_timeout > Duration::zero()) {
            const auto first =
                co_await (socket.async_wait(asio::ip::tcp::socket::wait_read,
                                            asio::as_tuple(asio::use_awaitable)) ||
                          delay(socket.get_executor(), default_config_.idle_timeout));
            if (first.index() == 1) {
                co_return;  // idle keep-alive timeout: drop the connection
            }
        }

        auto nl = buf.find("\r\n", pos);
        while (nl == std::string::npos) {
            if (!co_await fill()) {
                co_return;
            }
            nl = buf.find("\r\n", pos);
        }
        const std::string_view request_line(buf.data() + pos, nl - pos);
        const auto first_space = request_line.find(' ');
        const auto second_space = first_space == std::string_view::npos
                                      ? std::string_view::npos
                                      : request_line.find(' ', first_space + 1);
        if (first_space == std::string_view::npos || second_space == std::string_view::npos) {
            co_return;
        }
        const std::string target(
            request_line.substr(first_space + 1, second_space - first_space - 1));
        pos = nl + 2;

        std::size_t content_length = 0;
        bool client_wants_close = false;
        while (true) {
            auto hnl = buf.find("\r\n", pos);
            while (hnl == std::string::npos) {
                if (!co_await fill()) {
                    co_return;
                }
                hnl = buf.find("\r\n", pos);
            }
            if (hnl == pos) {
                pos = hnl + 2;
                break;
            }
            const std::string_view line(buf.data() + pos, hnl - pos);
            const auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string name = ascii_lower(trim(line.substr(0, colon)));
                const std::string_view value = trim(line.substr(colon + 1));
                if (name == "content-length") {
                    std::size_t v = 0;
                    std::from_chars(value.data(), value.data() + value.size(), v);
                    content_length = v;
                } else if (name == "connection" &&
                           ascii_lower(value).find("close") != std::string::npos) {
                    client_wants_close = true;
                }
            }
            pos = hnl + 2;
        }
        while (buf.size() - pos < content_length) {
            if (!co_await fill()) {
                co_return;
            }
        }
        const TimePoint received_at = tokstress::now();
        const std::string head = buf.substr(0, pos);
        const std::string body = buf.substr(pos, content_length);

        if (target == "/__stats") {
            nlohmann::json doc = nlohmann::json::array();
            {
                // Released before the writes below: a coroutine must not suspend holding a
                // std::mutex, or another connection on this thread that locks it deadlocks.
                const std::lock_guard<std::mutex> lock(received_mutex_);
                for (const auto& r : received_) {
                    doc.push_back({{"model", r.model},
                                   {"has_system_prompt", r.has_system_prompt},
                                   {"system_prompt_hash", r.system_prompt_hash},
                                   {"message_count", r.message_count}});
                }
            }
            const std::string response_body = doc.dump();
            const std::string headers =
                "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                "Content-Length: " +
                std::to_string(response_body.size()) + "\r\nConnection: close\r\n\r\n";
            co_await write_all(socket, headers);
            co_await write_all(socket, response_body);
            co_return;
        }

        if (target == "/__send_delay") {
            const SendDelay d = send_delay();
            const std::string response_body = nlohmann::json{
                {"count", d.count},
                {"p50_ms", to_millis(d.p50)},
                {"p90_ms", to_millis(d.p90)},
                {"p99_ms", to_millis(d.p99)},
                {"max_ms", to_millis(d.max)}}.dump();
            co_await write_all(socket,
                               "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                               "Content-Length: " +
                                   std::to_string(response_body.size()) +
                                   "\r\nConnection: close\r\n\r\n" + response_body);
            co_return;
        }

        const auto parsed = nlohmann::json::parse(body, nullptr, false);
        const bool is_chat = target.find("chat/completions") != std::string::npos;

        std::string model;
        bool has_system = false;
        std::size_t system_hash = 0;
        std::size_t message_count = 0;
        std::string prompt;
        MockConfig effective = default_config_;
        bool probability_overridden = false;
        std::optional<std::uint32_t> max_tokens;

        if (!parsed.is_discarded() && parsed.is_object()) {
            if (parsed.contains("model") && parsed["model"].is_string()) {
                model = parsed["model"].get<std::string>();
            }
            if (parsed.contains("max_tokens") && parsed["max_tokens"].is_number_unsigned()) {
                max_tokens = parsed["max_tokens"].get<std::uint32_t>();
            }
            if (is_chat && parsed.contains("messages") && parsed["messages"].is_array()) {
                message_count = parsed["messages"].size();
                if (effective.record_prompts && message_count > 0) {
                    prompt = parsed["messages"].back().value("content", std::string{});
                }
                if (message_count > 0 && parsed["messages"][0].contains("role") &&
                    parsed["messages"][0]["role"] == "system" &&
                    parsed["messages"][0].contains("content")) {
                    has_system = true;
                    system_hash = std::hash<std::string>{}(
                        parsed["messages"][0]["content"].get<std::string>());
                }
            }
            if (!is_chat && effective.record_prompts) {
                prompt = parsed.value("prompt", std::string{});
            }
            if (parsed.contains("mock") && parsed["mock"].is_object()) {
                const auto& m = parsed["mock"];
                if (m.contains("ttft_ms")) {
                    effective.ttft = std::chrono::milliseconds(m["ttft_ms"].get<std::int64_t>());
                }
                if (m.contains("itl_ms")) {
                    effective.itl = std::chrono::milliseconds(m["itl_ms"].get<std::int64_t>());
                }
                if (m.contains("output_tokens")) {
                    effective.output_tokens = m["output_tokens"].get<std::uint32_t>();
                }
                if (m.contains("status")) {
                    effective.error_status = m["status"].get<int>();
                }
                if (m.contains("error_probability")) {
                    effective.error_probability = m["error_probability"].get<double>();
                    probability_overridden = true;
                }
                if (m.contains("disconnect_after_tokens")) {
                    effective.disconnect_after_tokens =
                        m["disconnect_after_tokens"].get<std::uint32_t>();
                }
                if (m.contains("stall")) {
                    effective.stall = m["stall"].get<bool>();
                }
                if (m.contains("include_usage")) {
                    effective.include_usage = m["include_usage"].get<bool>();
                }
                if (m.contains("send_finish_reason")) {
                    effective.send_finish_reason = m["send_finish_reason"].get<bool>();
                }
            }
        }
        // Like a real server: never generate past max_tokens, and say so in finish_reason.
        const bool hit_length = max_tokens && effective.output_tokens >= *max_tokens;
        if (hit_length) {
            effective.output_tokens = *max_tokens;
        }
        if (effective.error_status != 0 && !probability_overridden) {
            effective.error_probability = 1.0;
        }
        request_count_.fetch_add(1, std::memory_order_relaxed);
        if (effective.slow_duration > Duration::zero() &&
            tokstress::now() - start_time_ < effective.slow_duration) {
            effective.ttft = effective.slow_ttft;
        }

        {
            std::lock_guard<std::mutex> lock(received_mutex_);
            received_.push_back(ReceivedRequest{model, has_system, system_hash, message_count,
                                                std::move(prompt),
                                                effective.record_prompts ? body : std::string{},
                                                effective.record_prompts ? head : std::string{}});
        }

        if (effective.close_before_response) {
            co_return;
        }
        if (!effective.raw_response.empty()) {
            const std::string_view raw = effective.raw_response;
            const std::size_t piece =
                effective.raw_piece_size == 0 ? raw.size() : effective.raw_piece_size;
            for (std::size_t at = 0; at < raw.size(); at += piece) {
                if (at > 0) {
                    co_await token_delay(std::chrono::milliseconds(1));
                }
                if (!co_await write_all(socket, raw.substr(at, piece))) {
                    co_return;
                }
            }
            co_return;  // closes the connection
        }

        if (effective.stall) {
            co_await delay(io_context_.get_executor(), std::chrono::hours(1));
            co_return;
        }

        const bool errors_on = effective.error_duration == Duration::zero() ||
                               tokstress::now() - start_time_ < effective.error_duration;
        if (effective.error_status != 0 && errors_on) {
            std::uniform_real_distribution<double> roll(0.0, 1.0);
            if (roll(rng) < effective.error_probability) {
                const std::string response =
                    "HTTP/1.1 " + std::to_string(effective.error_status) +
                    " Injected Error\r\nContent-Length: 0\r\n" +
                    (effective.retry_after.empty()
                         ? std::string()
                         : "Retry-After: " + effective.retry_after + "\r\n") +
                    "Connection: close\r\n\r\n";
                co_await write_all(socket, response);
                co_return;
            }
        }

        const bool keep_alive = !client_wants_close && !effective.close_delimited;
        const std::string status_headers =
            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n" +
            std::string(effective.close_delimited ? "" : "Transfer-Encoding: chunked\r\n") +
            "Cache-Control: no-cache\r\nConnection: " +
            std::string(keep_alive ? "keep-alive" : "close") + "\r\n\r\n";
        if (!co_await write_all(socket, status_headers)) {
            co_return;
        }

        const auto write_event = [&](std::string_view event) -> asio::awaitable<bool> {
            if (effective.close_delimited) {
                return write_all(socket, event);
            }
            return write_chunk(socket, event);
        };

        if (effective.send_role_chunk && is_chat) {
            const nlohmann::json role = {{"id", "mock"},
                                         {"object", "chat.completion.chunk"},
                                         {"choices",
                                          {{{"index", 0},
                                            {"delta", {{"role", "assistant"}, {"content", ""}}},
                                            {"finish_reason", nullptr}}}}};
            if (!co_await write_event("data: " + role.dump() + "\n\n")) {
                co_return;
            }
        }

        if (effective.jitter_duration > Duration::zero() &&
            tokstress::now() - start_time_ >= effective.jitter_duration) {
            effective.ttft_jitter = Duration::zero();
            effective.itl_jitter = Duration::zero();
        }
        // --max-parallel: wait for a slot, held until this response ends. The TTFT and the send
        // delay then count from getting it, as a real server's prefill starts with its slot.
        TimePoint ttft_from = received_at;
        struct SlotRelease {
            SlotRelease(MockServer* s, std::uint64_t r) : server(s), request(r) {}
            ~SlotRelease() {
                try {
                    server->release_slot(request);
                } catch (...) {  // NOLINT(bugprone-empty-catch): a destructor must not throw
                }
            }
            SlotRelease(const SlotRelease&) = delete;
            SlotRelease& operator=(const SlotRelease&) = delete;
            SlotRelease(SlotRelease&&) = delete;
            SlotRelease& operator=(SlotRelease&&) = delete;
            MockServer* server;
            std::uint64_t request;
        };
        std::optional<SlotRelease> slot;  // set only once held: a waiter never releases
        if (default_config_.max_parallel > 0) {
            const std::uint64_t request = co_await acquire_slot();
            slot.emplace(this, request);
            ttft_from = tokstress::now();
        }
        const Duration ttft = jitter(rng, effective.ttft, effective.ttft_jitter);
        co_await token_delay(ttft);
        if (effective.output_tokens > 0) {
            const Duration late = tokstress::now() - (ttft_from + ttft);
            std::lock_guard<std::mutex> lock(received_mutex_);
            send_delays_.push_back(late);
        }

        bool disconnected = false;
        bool ended_early = false;
        for (std::uint32_t i = 0; i < effective.output_tokens; ++i) {
            if (effective.disconnect_after_tokens != 0 && i >= effective.disconnect_after_tokens) {
                disconnected = true;
                break;
            }
            if (effective.end_stream_after_tokens != 0 && i >= effective.end_stream_after_tokens) {
                ended_early = true;
                break;
            }
            if (i > 0) {
                co_await token_delay(jitter(rng, effective.itl, effective.itl_jitter));
            }
            nlohmann::json chunk;
            if (is_chat) {
                chunk = {{"id", "mock"},
                         {"object", "chat.completion.chunk"},
                         {"choices",
                          {{{"index", 0},
                            {"delta", {{"content", "tok "}}},
                            {"finish_reason", nullptr}}}}};
            } else {
                chunk = {{"id", "mock"},
                         {"object", "text_completion"},
                         {"choices", {{{"index", 0}, {"text", "tok "}}}}};
            }
            if (is_chat && i < effective.reasoning_tokens) {
                chunk["choices"][0]["delta"] = {{"reasoning_content", "hm "}};
            }
            if (effective.continuous_usage) {
                chunk["usage"] = {{"prompt_tokens", body.size() / 4}, {"completion_tokens", i + 1}};
            }
            const std::string sse_event = "data: " + chunk.dump() + "\n\n";
            if (!co_await write_event(sse_event)) {
                co_return;
            }
        }

        if (disconnected) {
            co_return;  // closing the socket now is the "mid-stream disconnect" injection
        }

        if (effective.send_finish_reason && !ended_early) {
            const char* reason = hit_length ? "length" : "stop";
            nlohmann::json final_chunk;
            if (is_chat) {
                final_chunk = {{"id", "mock"},
                               {"object", "chat.completion.chunk"},
                               {"choices",
                                {{{"index", 0},
                                  {"delta", nlohmann::json::object()},
                                  {"finish_reason", reason}}}}};
            } else {
                final_chunk = {
                    {"id", "mock"},
                    {"object", "text_completion"},
                    {"choices", {{{"index", 0}, {"text", ""}, {"finish_reason", reason}}}}};
            }
            if (!co_await write_event("data: " + final_chunk.dump() + "\n\n")) {
                co_return;
            }
        }
        if (effective.include_usage && !ended_early) {
            const std::size_t prompt_chars = body.size();
            nlohmann::json usage_chunk = {{"id", "mock"},
                                          {"choices", nlohmann::json::array()},
                                          {"usage",
                                           {{"prompt_tokens", prompt_chars / 4},
                                            {"completion_tokens", effective.output_tokens}}}};
            if (effective.cached_tokens) {
                usage_chunk["usage"]["prompt_tokens_details"] = {
                    {"cached_tokens", *effective.cached_tokens}};
            }
            if (effective.timings_cache_n) {
                usage_chunk["timings"] = {{"cache_n", *effective.timings_cache_n},
                                          {"prompt_n", 10}};
            }
            const std::string sse_event = "data: " + usage_chunk.dump() + "\n\n";
            if (!co_await write_event(sse_event)) {
                co_return;
            }
        }
        if (!ended_early && !co_await write_event("data: [DONE]\n\n")) {
            co_return;
        }
        if (!effective.close_delimited && !co_await write_all(socket, "0\r\n\r\n")) {
            co_return;
        }

        if (!keep_alive) {
            co_return;
        }
        // Loop again for the next request on this keep-alive connection; any bytes already
        // buffered past the body we just consumed belong to it and are intentionally dropped -
        // the client never pipelines, so there are none in practice.
    }
}

}  // namespace tokstress::mock
