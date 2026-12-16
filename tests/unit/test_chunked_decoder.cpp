#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "tokstress/net/chunked_decoder.hpp"
#include "tokstress/net/http_limits.hpp"
#include "tokstress/sse/sse_event_assembler.hpp"

using tokstress::net::ChunkedDecoder;
using Status = ChunkedDecoder::Status;

namespace {

/// `body` in chunks of `size` bytes, then the last chunk, a trailer and the blank line.
std::string chunked(std::string_view body, std::size_t size, std::string_view eol = "\r\n") {
    std::string out;
    for (std::size_t at = 0; at < body.size(); at += size) {
        const auto piece = body.substr(at, size);
        char hex[32];
        std::snprintf(hex, sizeof hex, "%zx", piece.size());
        out.append(hex).append(eol).append(piece).append(eol);
    }
    return out.append("0").append(eol).append("X-Trailer: t").append(eol).append(eol);
}

struct Decoded {
    std::string data;
    Status status = Status::NeedMore;
};

/// Feeds `pieces` in order; collects the data.
Decoded decode(const std::vector<std::string_view>& pieces) {
    ChunkedDecoder decoder;
    Decoded out;
    for (const auto piece : pieces) {
        out.status = decoder.feed(piece, [&](std::string_view d) {
            EXPECT_FALSE(d.empty());
            out.data.append(d);
        });
    }
    return out;
}

}  // namespace

TEST(ChunkedDecoder, DecodesChunksAndIgnoresExtensionsAndTrailers) {
    const auto out =
        decode({"5;name=value\r\nhello\r\n1\r\n \r\n6\r\nworld!\r\n0\r\nA: b\r\n\r\n"});
    EXPECT_EQ(out.status, Status::Done);
    EXPECT_EQ(out.data, "hello world!");
}

TEST(ChunkedDecoder, BareLfLineEndingsAreAccepted) {
    const auto out = decode({chunked("some data", 4, "\n")});
    EXPECT_EQ(out.status, Status::Done);
    EXPECT_EQ(out.data, "some data");
}

TEST(ChunkedDecoder, SplitAtEveryByteBoundaryAndByteByByte) {
    const std::string body = "data: {\"x\":1}\n\ndata: [DONE]\n\n";
    const std::string wire = chunked(body, 7);
    for (std::size_t i = 0; i <= wire.size(); ++i) {
        const std::string_view all(wire);
        const auto out = decode({all.substr(0, i), all.substr(i)});
        EXPECT_EQ(out.status, Status::Done) << "split at " << i;
        EXPECT_EQ(out.data, body) << "split at " << i;
    }
    std::vector<std::string_view> bytes;
    for (std::size_t i = 0; i < wire.size(); ++i) {
        bytes.push_back(std::string_view(wire).substr(i, 1));
    }
    const auto out = decode(bytes);
    EXPECT_EQ(out.status, Status::Done);
    EXPECT_EQ(out.data, body);
}

TEST(ChunkedDecoder, A1GiBChunkPassesThroughWithoutBeingBuffered) {
    constexpr std::uint64_t kChunk = std::uint64_t{1} << 30U;
    const std::string piece(std::size_t{64} << 10U, 'x');  // fed again and again: 16,384 times
    ChunkedDecoder decoder;
    std::uint64_t delivered = 0;
    std::size_t most_buffered = 0;
    const auto count = [&delivered](std::string_view d) { delivered += d.size(); };
    const auto feed = [&](std::string_view bytes) {
        const auto status = decoder.feed(bytes, count);
        most_buffered = std::max(most_buffered, decoder.buffered_bytes());
        return status;
    };

    // The size line itself arrives in two pieces: only that much is ever held.
    EXPECT_EQ(feed("4000"), Status::NeedMore);
    EXPECT_EQ(decoder.buffered_bytes(), 4U);
    EXPECT_EQ(feed("0000\r\n"), Status::NeedMore);
    for (std::uint64_t sent = 0; sent < kChunk; sent += piece.size()) {
        ASSERT_EQ(feed(piece), Status::NeedMore);
        ASSERT_EQ(decoder.buffered_bytes(), 0U) << "after " << sent << " bytes";
        ASSERT_EQ(delivered, sent + piece.size()) << "delivered as it arrives";
    }
    EXPECT_EQ(feed("\r\n0\r\n\r\n"), Status::Done);
    EXPECT_EQ(delivered, kChunk);
    EXPECT_LE(most_buffered, 16U);
}

TEST(ChunkedDecoder, The64BitMaximumSizeIsCountedDownWithoutWrapping) {
    ChunkedDecoder decoder;
    std::string data;
    const auto collect = [&data](std::string_view d) { data.append(d); };
    // 2^64 - 1: the old `size + 1` wrapped to 0 and misparsed what followed.
    EXPECT_EQ(decoder.feed("ffffffffffffffff\r\n", collect), Status::NeedMore);
    EXPECT_EQ(decoder.feed("0\r\n\r\nnot framing, data", collect), Status::NeedMore)
        << "still inside the chunk: this is data, not a last chunk";
    EXPECT_EQ(data, "0\r\n\r\nnot framing, data");
    EXPECT_EQ(decoder.buffered_bytes(), 0U);
}

TEST(ChunkedDecoder, MalformedFramingIsReportedAndSticks) {
    for (const char* wire : {
             "10000000000000000\r\n",    // 17 hex digits: above the cap
             "0000000000000000001\r\n",  // leading zeros count too
             "xyz\r\n",                  // not hex
             "\r\n",                     // no size
             "-1\r\n",                   // not a size
             "3\r\nabcX",                // no line ending after the data
             "3\r\nabc\rX",              // a CR not followed by LF
         }) {
        ChunkedDecoder decoder;
        std::string data;
        const auto collect = [&data](std::string_view d) { data.append(d); };
        EXPECT_EQ(decoder.feed(wire, collect), Status::Malformed) << wire;
        EXPECT_EQ(decoder.feed("0\r\n\r\n", collect), Status::Malformed) << "and stays so";
    }
}

TEST(ChunkedDecoder, NothingIsConsumedAfterTheEnd) {
    ChunkedDecoder decoder;
    std::string data;
    const auto collect = [&data](std::string_view d) { data.append(d); };
    EXPECT_EQ(decoder.feed("2\r\nab\r\n0\r\n\r\n", collect), Status::Done);
    EXPECT_EQ(decoder.feed("2\r\ncd\r\n", collect), Status::Done);
    EXPECT_EQ(data, "ab");
}

TEST(ChunkedDecoder, SseEventsSpanningChunkBoundariesAreAssembledWhole) {
    std::string stream;
    for (int i = 0; i < 20; ++i) {
        stream += "data: {\"choices\":[{\"delta\":{\"content\":\"token " + std::to_string(i) +
                  "\"}}]}\r\n\r\n";
    }
    stream += "data: [DONE]\n\n";
    tokstress::sse::SseEventAssembler whole;
    std::vector<std::string> expected;
    whole.feed(stream, [&](const tokstress::sse::SseEvent& e) { expected.push_back(e.data); });
    ASSERT_EQ(expected.size(), 21U);

    for (const std::size_t size : {1U, 3U, 7U, 64U}) {
        SCOPED_TRACE(size);
        const std::string wire = chunked(stream, size);
        ChunkedDecoder decoder;
        tokstress::sse::SseEventAssembler assembler;
        std::vector<std::string> events;
        // Also read in pieces that do not line up with the chunks.
        for (std::size_t at = 0; at < wire.size(); at += 5) {
            decoder.feed(std::string_view(wire).substr(at, 5), [&](std::string_view d) {
                assembler.feed(
                    d, [&](const tokstress::sse::SseEvent& e) { events.push_back(e.data); });
            });
        }
        EXPECT_EQ(decoder.status(), Status::Done);
        EXPECT_EQ(events, expected);
    }
}

TEST(ChunkedDecoder, AFramingLineOfMoreThan64KiBIsMalformedAndNeverHeldWhole) {
    using tokstress::net::kMaxLineBytes;
    const auto ignore = [](std::string_view) {};
    for (const std::string_view start : {"5;ext=", "0\r\nX-Trailer: "}) {
        SCOPED_TRACE(start);
        ChunkedDecoder decoder;
        EXPECT_EQ(decoder.feed(start, ignore), Status::NeedMore);
        const std::string piece(1000, 'x');
        Status status = Status::NeedMore;
        while (status == Status::NeedMore) {
            status = decoder.feed(piece, ignore);
            ASSERT_LE(decoder.buffered_bytes(), kMaxLineBytes);
        }
        EXPECT_EQ(status, Status::Malformed);
    }
}

TEST(ChunkedDecoder, ALineOfExactly64KiBBeforeItsLfIsFine) {
    using tokstress::net::kMaxLineBytes;
    const auto ignore = [](std::string_view) {};
    // "1;" and an extension, padded so that the line with its CR is exactly the limit.
    std::string line = "1;e=";
    line.append(kMaxLineBytes - line.size() - 1, 'v');
    line += "\r";
    ASSERT_EQ(line.size(), kMaxLineBytes);
    {
        ChunkedDecoder decoder;
        EXPECT_EQ(decoder.feed(line + "\na\r\n0\r\n\r\n", ignore), Status::Done);
    }
    {
        ChunkedDecoder decoder;
        // "01": still a valid size, so only the length can make it malformed.
        EXPECT_EQ(decoder.feed("0" + line + "\na\r\n0\r\n\r\n", ignore), Status::Malformed)
            << "one byte more";
    }
}
