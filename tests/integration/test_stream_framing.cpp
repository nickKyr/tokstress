#include <gtest/gtest.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "test_helpers.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/engine/stream_dumper.hpp"
#include "tokstress/report/reporter.hpp"

// What reaches the server and what the client makes of a response, over a real socket: the mock
// sends exact bytes (`raw_response`), so framing, line endings, encodings and real captured
// streams can be replayed.

using namespace tokstress;
using namespace std::chrono_literals;

namespace {

std::string fixture(const std::string& name) {
    std::ifstream file(std::string(TOKSTRESS_FIXTURES_DIR) + "/" + name, std::ios::binary);
    EXPECT_TRUE(file.is_open()) << name;
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
    for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
    return text;
}

/// `body` in HTTP chunks of `chunk` bytes; `eol` ends the framing lines.
std::string chunked(std::string_view body, std::size_t chunk, std::string_view eol = "\r\n") {
    std::string out;
    for (std::size_t at = 0; at < body.size(); at += chunk) {
        const auto piece = body.substr(at, chunk);
        char size[32];
        std::snprintf(size, sizeof size, "%zx", piece.size());
        out.append(size).append(eol).append(piece).append(eol);
    }
    return out.append("0").append(eol).append(eol);
}

std::string sse_headers(std::string_view eol = "\r\n", std::string_view extra = "") {
    std::string h = "HTTP/1.1 200 OK";
    h.append(eol).append("Content-Type: text/event-stream").append(eol);
    h.append(extra);
    return h;
}

/// A response with chunked framing.
std::string chunked_response(std::string_view body, std::size_t chunk = 64,
                             std::string_view eol = "\r\n", std::string_view extra = "") {
    return sse_headers(eol, extra) + "Transfer-Encoding: chunked" + std::string(eol) +
           std::string(eol) + chunked(body, chunk, eol);
}

/// A response whose body ends when the connection closes.
std::string close_delimited(std::string_view body) {
    return sse_headers() + "Connection: close\r\n\r\n" + std::string(body);
}

class Recording : public report::Reporter {
public:
    void on_finish(const stats::RunSummary& summary,
                   std::span<const stats::RequestRecord> records) override {
        summary_ = summary;
        records_.assign(records.begin(), records.end());
    }
    stats::RunSummary summary_;
    std::vector<stats::RequestRecord> records_;
};

struct Result {
    stats::RunSummary summary;
    std::vector<stats::RequestRecord> records;
    std::vector<mock::ReceivedRequest> received;
};

Result replay(const std::string& raw, std::size_t piece = 0,
              const std::function<void(RunConfig&)>& adjust = {}) {
    mock::MockConfig mock_cfg;
    mock_cfg.raw_response = raw;
    mock_cfg.raw_piece_size = piece;
    mock_cfg.record_prompts = true;
    mock::MockServer server(mock_cfg);
    server.start();
    RunConfig cfg = test::config_for(server);
    cfg.concurrency = 1;
    cfg.workers = 1;
    cfg.duration = 150ms;
    cfg.prewarm_connections = false;
    if (adjust) {
        adjust(cfg);
    }
    Recording reporter;
    (void)engine::Engine(cfg).run(reporter);
    return {reporter.summary_, reporter.records_, server.received_requests()};
}

const std::string kToken =
    R"(data: {"choices":[{"index":0,"delta":{"content":"hi"},"finish_reason":null}]})"
    "\n\n";
const std::string kFinish = R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})"
                            "\n\n";
const std::string kUsage =
    R"(data: {"choices":[],"usage":{"prompt_tokens":5,"completion_tokens":2}})"
    "\n\n";
const std::string kDone = "data: [DONE]\n\n";

void expect_all(const Result& r, ErrorKind kind) {
    ASSERT_GT(r.summary.total_requests, 0U);
    const auto matching = kind == ErrorKind::None ? r.summary.succeeded : r.summary.errors_of(kind);
    EXPECT_EQ(matching, r.summary.total_requests)
        << "expected every request to be " << to_string(kind)
        << "; errors: " << r.summary.error_count() << " of " << r.summary.total_requests;
}

}  // namespace

TEST(StreamFraming, ARouterStreamInTinyChunksAndReads) {
    const auto r = replay(chunked_response(fixture("router_stream.txt"), 7), 61);
    expect_all(r, ErrorKind::None);
    for (const auto& rec : r.records) {
        EXPECT_EQ(rec.output_tokens, 4U);
        EXPECT_EQ(rec.prompt_tokens, 12U);
        EXPECT_EQ(rec.content_events, 4U);
        EXPECT_FALSE(rec.tokens_estimated);
        EXPECT_EQ(rec.finish_reason, FinishReason::Length);
        EXPECT_TRUE(rec.ttft());
    }
}

TEST(StreamFraming, BareLfInTheHttpFramingAndCrlfInTheStream) {
    const std::string body = replace_all(fixture("router_stream.txt"), "\n", "\r\n");
    expect_all(replay(chunked_response(body, 100, "\n")), ErrorKind::None);
}

TEST(StreamFraming, AChunkSizeTooLargeForSizeTIsMalformed) {
    // 17 hex digits: 2^64, which used to wrap around to 0 and end the body early and quietly.
    char size[32];
    std::snprintf(size, sizeof size, "%zx", kToken.size());
    const std::string raw = sse_headers() + "Transfer-Encoding: chunked\r\n\r\n" + size + "\r\n" +
                            kToken + "\r\n" + "10000000000000000\r\n" + kDone + "\r\n0\r\n\r\n";
    expect_all(replay(raw), ErrorKind::MalformedResponse);
}

TEST(StreamFraming, ContentLengthAndCloseDelimitedBodies) {
    const std::string body = kToken + kFinish + kUsage + kDone;
    expect_all(replay(sse_headers() + "Content-Length: " + std::to_string(body.size()) +
                      "\r\n\r\n" + body),
               ErrorKind::None);
    expect_all(replay(close_delimited(body), 3), ErrorKind::None);
}

TEST(StreamFraming, RequestsAskForUncompressedResponses) {
    const auto r = replay(chunked_response(kToken + kDone));
    ASSERT_FALSE(r.received.empty());
    EXPECT_NE(r.received[0].head.find("Accept-Encoding: identity\r\n"), std::string::npos)
        << r.received[0].head;
}

TEST(StreamFraming, ACompressedResponseIsUnsupportedEncoding) {
    expect_all(replay(chunked_response(kToken + kDone, 64, "\r\n", "Content-Encoding: gzip\r\n")),
               ErrorKind::UnsupportedEncoding);
    expect_all(
        replay(chunked_response(kToken + kDone, 64, "\r\n", "Content-Encoding: identity\r\n")),
        ErrorKind::None);
}

// --- when a clean HTTP end counts as success -----------------------------------------------------

TEST(StreamCompletion, AnyOneOfDoneFinishReasonOrUsageCompletesAStream) {
    expect_all(replay(close_delimited(kToken + kDone)), ErrorKind::None);
    expect_all(replay(close_delimited(kToken + kFinish)), ErrorKind::None);
    expect_all(replay(close_delimited(kToken + kUsage)), ErrorKind::None);
}

TEST(StreamCompletion, TokensWithoutAnEndAreIncomplete) {
    expect_all(replay(close_delimited(kToken + kToken)), ErrorKind::IncompleteStream);
    expect_all(replay(chunked_response(kToken)), ErrorKind::IncompleteStream);
}

TEST(StreamCompletion, NoTokenIsAnEmptyResponseWhateverElseCame) {
    expect_all(replay(close_delimited("")), ErrorKind::EmptyResponse);
    expect_all(replay(close_delimited(kFinish + kUsage + kDone)), ErrorKind::EmptyResponse);
    expect_all(replay(chunked_response(": keep-alive\n\n" + kDone)), ErrorKind::EmptyResponse);
    // A server that ignores stream: true and answers with one JSON object.
    const std::string json =
        R"({"choices":[{"message":{"role":"assistant","content":"hi"},"finish_reason":"stop"}],)"
        R"("usage":{"prompt_tokens":5,"completion_tokens":2}})";
    expect_all(replay("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                      std::to_string(json.size()) + "\r\n\r\n" + json),
               ErrorKind::EmptyResponse);
}

TEST(StreamCompletion, TheFirstRealFinishReasonStays) {
    const std::string null_finish_usage =
        R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":null}],"usage":{"prompt_tokens":5,"completion_tokens":1}})"
        "\n\n";
    const std::string later_stop =
        R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})"
        "\n\n";
    const std::string length =
        R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"length"}]})"
        "\n\n";
    const auto r =
        replay(close_delimited(kToken + length + null_finish_usage + later_stop + kDone));
    expect_all(r, ErrorKind::None);
    for (const auto& rec : r.records) {
        EXPECT_EQ(rec.finish_reason, FinishReason::Length);
        EXPECT_EQ(rec.output_tokens, 1U) << "the usage after the finish_reason counts";
    }
}

// --- --dump-stream -------------------------------------------------------------------------------

TEST(DumpStream, WritesEachResponseAsReceived) {
    const std::string dir =
        (std::filesystem::temp_directory_path() / ("tokstress_dump_" + std::to_string(::getpid())))
            .string();
    std::filesystem::remove_all(dir);
    const std::string raw = chunked_response(kToken + kFinish + kDone, 9);
    const auto r = replay(raw, 4, [&](RunConfig& cfg) { cfg.dump_stream = dir; });
    expect_all(r, ErrorKind::None);
    ASSERT_FALSE(r.records.empty());
    for (const auto& rec : r.records) {
        std::ifstream file(dir + "/" + engine::StreamDumper::file_name(rec.seq), std::ios::binary);
        ASSERT_TRUE(file.is_open()) << "seq " << rec.seq;
        const std::string dumped{std::istreambuf_iterator<char>(file),
                                 std::istreambuf_iterator<char>()};
        EXPECT_EQ(dumped, raw) << "headers and chunk framing, byte for byte";
    }
    std::filesystem::remove_all(dir);
}

TEST(DumpStream, FileNamesSortInRequestOrder) {
    EXPECT_EQ(engine::StreamDumper::file_name(0), "000000.http");
    EXPECT_EQ(engine::StreamDumper::file_name(42), "000042.http");
    EXPECT_EQ(engine::StreamDumper::file_name(1234567), "1234567.http");
}

TEST(DumpStream, AnUnusableDirectoryStopsTheRunAtStartup) {
    const std::string file = (std::filesystem::temp_directory_path() /
                              ("tokstress_dump_file_" + std::to_string(::getpid())))
                                 .string();
    std::ofstream(file) << "x";
    RunConfig cfg;
    cfg.url = "http://127.0.0.1:1/v1";
    cfg.model = "m";
    cfg.dump_stream = file + "/sub";
    report::Reporter reporter;
    EXPECT_THROW((void)engine::Engine(cfg).run(reporter), engine::StartupError);
    std::filesystem::remove(file);
}
