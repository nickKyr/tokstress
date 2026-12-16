#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "tokstress/sse/sse_event_assembler.hpp"

using tokstress::sse::SseEvent;
using tokstress::sse::SseEventAssembler;

namespace {

std::vector<SseEvent> feed_whole(std::string_view stream) {
    SseEventAssembler a;
    std::vector<SseEvent> events;
    a.feed(stream, [&](const SseEvent& e) { events.push_back(e); });
    return events;
}

/// Feeds `stream` split into two pieces at every possible byte offset, and separately one byte
/// at a time, asserting the resulting events are identical every time - the acceptance criterion
/// ("events split across reads at every byte offset").
void expect_split_invariant(std::string_view stream, const std::vector<SseEvent>& expected) {
    for (std::size_t i = 0; i <= stream.size(); ++i) {
        SseEventAssembler a;
        std::vector<SseEvent> events;
        a.feed(stream.substr(0, i), [&](const SseEvent& e) { events.push_back(e); });
        a.feed(stream.substr(i), [&](const SseEvent& e) { events.push_back(e); });
        ASSERT_EQ(events.size(), expected.size()) << "split at byte " << i;
        for (std::size_t j = 0; j < events.size(); ++j) {
            EXPECT_EQ(events[j].data, expected[j].data) << "split at byte " << i << " event " << j;
            EXPECT_EQ(events[j].event, expected[j].event)
                << "split at byte " << i << " event " << j;
        }
    }

    SseEventAssembler byte_by_byte;
    std::vector<SseEvent> byte_events;
    for (char c : stream) {
        byte_by_byte.feed(std::string_view(&c, 1),
                          [&](const SseEvent& e) { byte_events.push_back(e); });
    }
    ASSERT_EQ(byte_events.size(), expected.size());
    for (std::size_t j = 0; j < byte_events.size(); ++j) {
        EXPECT_EQ(byte_events[j].data, expected[j].data) << "byte-by-byte event " << j;
    }
}

}  // namespace

TEST(SseParser, SingleEventWholeBuffer) {
    const auto events = feed_whole("data: hello\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "hello");
}

TEST(SseParser, MultiLineDataJoinedWithNewline) {
    const auto events = feed_whole("data: hello\ndata: world\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "hello\nworld");
}

TEST(SseParser, EventFieldCaptured) {
    const auto events = feed_whole("event: ping\ndata: hi\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].event, "ping");
    EXPECT_EQ(events[0].data, "hi");
}

TEST(SseParser, CommentAndKeepAliveLinesProduceNoEvent) {
    const auto events = feed_whole(": keep-alive\n: another comment\n\ndata: real\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "real");
}

TEST(SseParser, BlankLineWithNoDataProducesNoEvent) {
    // event/id without data must not fire per the SSE spec's dispatch rule.
    const auto events = feed_whole("event: ping\nid: 1\n\ndata: real\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "real");
}

TEST(SseParser, DoneSentinel) {
    const auto events = feed_whole("data: [DONE]\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "[DONE]");
}

TEST(SseParser, EmptyDataValue) {
    // "data:\n\n" (empty value) still counts as an empty data buffer -> no event, per spec.
    const auto events = feed_whole("data:\n\ndata: x\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "x");
}

TEST(SseParser, LeadingSpaceAfterColonStripped) {
    const auto with_space = feed_whole("data: x\n\n");
    const auto without_space = feed_whole("data:x\n\n");
    ASSERT_EQ(with_space.size(), 1U);
    ASSERT_EQ(without_space.size(), 1U);
    EXPECT_EQ(with_space[0].data, "x");
    EXPECT_EQ(without_space[0].data, "x");
}

TEST(SseParser, FieldWithNoColonTreatedAsEmptyValue) {
    // A line with no ':' is a field name with an empty value, per the SSE spec - here "data"
    // alone means an empty data line, still non-dispatching, followed by a real event.
    const auto events = feed_whole("data\n\ndata: y\n\n");
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "y");
}

TEST(SseParser, MultipleEventsInOneBuffer) {
    const auto events = feed_whole("data: a\n\ndata: b\n\ndata: c\n\n");
    ASSERT_EQ(events.size(), 3U);
    EXPECT_EQ(events[0].data, "a");
    EXPECT_EQ(events[1].data, "b");
    EXPECT_EQ(events[2].data, "c");
}

TEST(SseParser, SplitAtEveryByteOffsetLfTerminated) {
    const std::string stream =
        "event: ping\ndata: hello\ndata: world\n\n: keep-alive\ndata: [DONE]\n\n";
    const auto expected = feed_whole(stream);
    ASSERT_EQ(expected.size(), 2U);
    expect_split_invariant(stream, expected);
}

TEST(SseParser, SplitAtEveryByteOffsetCrlfTerminated) {
    const std::string stream = "data: a\r\ndata: b\r\n\r\ndata: [DONE]\r\n\r\n";
    const auto expected = feed_whole(stream);
    ASSERT_EQ(expected.size(), 2U);
    EXPECT_EQ(expected[0].data, "a\nb");
    expect_split_invariant(stream, expected);
}

TEST(SseParser, LoneCrTerminatedLines) {
    const std::string stream = "data: a\rdata: b\r\r";
    const auto events = feed_whole(stream);
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "a\nb");
    expect_split_invariant(stream, events);
}

TEST(SseParser, MixedLineEndingsSplitAtEveryOffset) {
    const std::string stream = "data: a\r\ndata: b\n\r\ndata: c\rdata: d\n\n";
    const auto expected = feed_whole(stream);
    expect_split_invariant(stream, expected);
}

TEST(SseParser, ManyLinesInOneReadWithCrAndCrlfFarAhead) {
    // The parser remembers where the next '\n' and '\r' are and searches again only once it has
    // passed them: every line here must still end at its own terminator, whichever comes first.
    std::string stream;
    std::vector<std::string> expected;
    for (int i = 0; i < 1000; ++i) {
        stream += "data: x" + std::to_string(i) + "\n\n";
        expected.push_back("x" + std::to_string(i));
    }
    stream += "data: cr\r\rdata: crlf\r\n\r\n";
    expected.emplace_back("cr");
    expected.emplace_back("crlf");
    for (int i = 0; i < 1000; ++i) {
        stream += "data: y" + std::to_string(i) + "\n\n";
        expected.push_back("y" + std::to_string(i));
    }
    stream += "data: tail\rdata: more\n\n";
    expected.emplace_back("tail\nmore");

    const auto events = feed_whole(stream);
    ASSERT_EQ(events.size(), expected.size());
    for (std::size_t i = 0; i < events.size(); ++i) {
        EXPECT_EQ(events[i].data, expected[i]) << "event " << i;
    }
    // In two reads, split inside the CR lines and inside the CRLF.
    for (const std::string_view at : {"\rdata: crlf", "\n\r\ndata: y0"}) {
        const std::size_t split = stream.find(at) + 1;
        SseEventAssembler a;
        std::vector<SseEvent> split_events;
        a.feed(std::string_view(stream).substr(0, split),
               [&](const SseEvent& e) { split_events.push_back(e); });
        a.feed(std::string_view(stream).substr(split),
               [&](const SseEvent& e) { split_events.push_back(e); });
        ASSERT_EQ(split_events.size(), expected.size()) << "split at " << split;
        for (std::size_t i = 0; i < split_events.size(); ++i) {
            EXPECT_EQ(split_events[i].data, expected[i]) << "split at " << split << " event " << i;
        }
    }
}

TEST(SseParser, ResetClearsPartialState) {
    SseEventAssembler a;
    std::vector<SseEvent> events;
    a.feed("data: partial", [&](const SseEvent& e) { events.push_back(e); });
    a.reset();
    a.feed("data: full\n\n", [&](const SseEvent& e) { events.push_back(e); });
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].data, "full");
}
