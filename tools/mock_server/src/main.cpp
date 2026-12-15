#include <CLI/CLI.hpp>
#include <csignal>
#include <cstdint>
#include <iostream>
#include <thread>

#include "tokstress/mock/mock_server.hpp"

namespace {

int run(int argc, char** argv) {
    // Writing to a socket whose peer has already reset the connection raises SIGPIPE on BSD/macOS;
    // the default disposition terminates the process outright, bypassing every try/catch. Every
    // long-running network server needs this.
    std::signal(SIGPIPE, SIG_IGN);

    CLI::App app{
        "tokstress-mock-server: a standalone OpenAI-compatible SSE mock, for manual "
        "testing against tokstress"};

    unsigned short port = 0;
    std::int64_t ttft_ms = 50;
    std::int64_t itl_ms = 10;
    std::uint32_t output_tokens = 16;
    int error_status = 0;
    double error_probability = 0.0;
    std::uint32_t disconnect_after_tokens = 0;
    bool stall = false;
    std::int64_t idle_timeout_ms = 0;
    std::uint32_t end_stream_after_tokens = 0;
    bool no_usage = false;
    std::int64_t ttft_jitter_ms = 0;
    std::int64_t spin_us = 2000;
    std::uint32_t max_parallel = 0;

    app.add_option("--port", port, "TCP port to listen on (0 = pick an ephemeral port)");
    app.add_option("--ttft-ms", ttft_ms, "delay before the first content token");
    app.add_option("--itl-ms", itl_ms, "delay between subsequent content tokens");
    app.add_option("--ttft-jitter-ms", ttft_jitter_ms, "uniform +/- jitter on --ttft-ms");
    app.add_option("--spin-us", spin_us,
                   "poll this long before each token deadline for precision (0 = sleep only)");
    app.add_option("--output-tokens", output_tokens, "content tokens to stream per response");
    app.add_option("--error-status", error_status, "inject this HTTP status (0 = never)");
    app.add_option("--error-probability", error_probability,
                   "probability of injecting --error-status (default: 1.0 once a status is set)");
    app.add_option("--disconnect-after-tokens", disconnect_after_tokens,
                   "close the connection mid-stream after this many tokens (0 = never)");
    app.add_option("--idle-timeout-ms", idle_timeout_ms,
                   "close keep-alive connections idle for this long (0 = never)");
    app.add_option("--end-stream-after-tokens", end_stream_after_tokens,
                   "end the stream cleanly but without [DONE] after this many tokens (0 = never)");
    app.add_option("--max-parallel", max_parallel,
                   "generate at most this many responses at once; the rest wait their turn, so "
                   "TTFT grows with the load, like llama.cpp's --parallel (0 = unlimited)");
    app.add_flag("--stall", stall, "never respond (for timeout testing)");
    app.add_flag("--no-usage", no_usage, "omit the `usage` field from the final chunk");

    CLI11_PARSE(app, argc, argv);

    tokstress::mock::MockConfig cfg;
    cfg.ttft = std::chrono::milliseconds(ttft_ms);
    cfg.itl = std::chrono::milliseconds(itl_ms);
    cfg.output_tokens = output_tokens;
    cfg.error_status = error_status;
    cfg.error_probability = error_probability;
    cfg.disconnect_after_tokens = disconnect_after_tokens;
    cfg.stall = stall;
    cfg.ttft_jitter = std::chrono::milliseconds(ttft_jitter_ms);
    cfg.spin = std::chrono::microseconds(spin_us);
    cfg.idle_timeout = std::chrono::milliseconds(idle_timeout_ms);
    cfg.end_stream_after_tokens = end_stream_after_tokens;
    cfg.include_usage = !no_usage;
    cfg.max_parallel = max_parallel;

    tokstress::mock::MockServer server(cfg);
    server.start(port);
    std::cout << "tokstress-mock-server listening on " << server.base_url() << '\n';
    std::cout << "  POST " << server.base_url() << "/v1/chat/completions" << '\n';
    std::cout << "  GET  " << server.base_url() << "/__stats" << '\n';
    std::cout << "  GET  " << server.base_url() << "/__send_delay" << '\n';
    std::cout << "Press Ctrl+C to stop.\n" << std::flush;  // scripts wait for these lines

    // The server's own io_context runs on its internal thread (MockServer::start); block the
    // main thread here forever rather than returning, which would destroy the server.
    for (;;) {
        std::this_thread::sleep_for(std::chrono::hours(24));
    }
}

}  // namespace

int main(int argc, char** argv) {
    // A port already in use, for one, ends in a message and exit code 1, not std::terminate().
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "tokstress-mock-server: error: " << e.what() << '\n';
    } catch (...) {
        std::cerr << "tokstress-mock-server: error: unknown exception\n";
    }
    return 1;
}
