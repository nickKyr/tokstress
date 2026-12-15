#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "tokstress/backend/openai_chat_adapter.hpp"
#include "tokstress/sse/sse_event_assembler.hpp"

// A stream shaped like one from a router in front of several backends (modelled on a real capture):
// `id:` after every event, `event: done` before `data: [DONE]`, finish_reason in an earlier chunk
// than usage, and a second usage chunk from another backend with `delta: {}` and
// `finish_reason: null`. One token is multi-byte UTF-8, so byte-wise reads split a character.

using namespace tokstress;

namespace {

std::string fixture(const std::string& name) {
    std::ifstream file(std::string(TOKSTRESS_FIXTURES_DIR) + "/" + name, std::ios::binary);
    EXPECT_TRUE(file.is_open()) << name;
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

struct Event {
    std::string data;
    std::string event;
    bool operator==(const Event&) const = default;
};

/// The events of `stream`, fed in pieces that end at each of `cuts`.
std::vector<Event> events_of(std::string_view stream, const std::vector<std::size_t>& cuts = {}) {
    sse::SseEventAssembler assembler;
    std::vector<Event> out;
    const auto on_event = [&](const sse::SseEvent& e) { out.push_back({e.data, e.event}); };
    std::size_t at = 0;
    for (const std::size_t cut : cuts) {
        assembler.feed(stream.substr(at, cut - at), on_event);
        at = cut;
    }
    assembler.feed(stream.substr(at), on_event);
    return out;
}

std::string replace_all(std::string text, std::string_view from, std::string_view to) {
    for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) {
        text.replace(at, from.size(), to);
    }
    return text;
}

/// What the worker takes from a stream: mirrors its rules (first real finish_reason, last usage).
struct Totals {
    int content_events = 0;
    bool done = false;
    std::optional<FinishReason> finish;
    std::optional<backend::TokenUsage> usage;
    std::optional<std::uint32_t> cached;
    int malformed = 0;
};

Totals totals_of(const std::vector<Event>& events) {
    const backend::OpenAiChatAdapter adapter;
    Totals t;
    for (const auto& e : events) {
        const auto ev = adapter.parse_event(e.data);
        t.content_events += ev.kind == backend::StreamEvent::Kind::Content ? 1 : 0;
        t.done = t.done || ev.kind == backend::StreamEvent::Kind::Done;
        t.malformed += ev.kind == backend::StreamEvent::Kind::Malformed ? 1 : 0;
        if (ev.finish_reason && *ev.finish_reason != FinishReason::Unknown && !t.finish) {
            t.finish = ev.finish_reason;
        }
        if (ev.usage) {
            t.usage = ev.usage;
        }
        if (ev.cached_tokens) {
            t.cached = ev.cached_tokens;
        }
    }
    return t;
}

}  // namespace

TEST(RouterStreamFixture, ParsesCompletely) {
    const auto events = events_of(fixture("router_stream.txt"));
    ASSERT_EQ(events.size(), 9U);
    EXPECT_EQ(events.back().data, "[DONE]");
    EXPECT_EQ(events.back().event, "done") << "an event name does not hide [DONE]";
    const auto t = totals_of(events);
    EXPECT_EQ(t.malformed, 0);
    EXPECT_EQ(t.content_events, 4) << "the first chunk's empty content is no token";
    EXPECT_TRUE(t.done);
    EXPECT_EQ(t.finish, FinishReason::Length)
        << "kept, though a later chunk has finish_reason null";
    ASSERT_TRUE(t.usage);
    EXPECT_EQ(t.usage->prompt_tokens, 12U);
    EXPECT_EQ(t.usage->completion_tokens, 4U);
    EXPECT_EQ(t.cached, 8U);
}

TEST(RouterStreamFixture, SameEventsWhereverTheReadsEnd) {
    const std::string stream = fixture("router_stream.txt");
    const auto whole = events_of(stream);
    for (std::size_t cut = 1; cut < stream.size(); ++cut) {
        ASSERT_EQ(events_of(stream, {cut}), whole) << "split at byte " << cut;
    }
    std::vector<std::size_t> every_byte;
    for (std::size_t cut = 1; cut < stream.size(); ++cut) {
        every_byte.push_back(cut);
    }
    EXPECT_EQ(events_of(stream, every_byte), whole) << "one byte per read";
}

TEST(RouterStreamFixture, SameEventsWithCrlfOrCrLineEndings) {
    const std::string stream = fixture("router_stream.txt");
    const auto whole = events_of(stream);
    for (const std::string_view ending : {"\r\n", "\r"}) {
        const std::string converted = replace_all(stream, "\n", ending);
        EXPECT_EQ(events_of(converted), whole);
        // A CRLF split between its CR and its LF, at every place it occurs.
        if (ending == "\r\n") {
            for (auto at = converted.find('\r'); at != std::string::npos;
                 at = converted.find('\r', at + 1)) {
                ASSERT_EQ(events_of(converted, {at + 1}), whole) << "split after the CR at " << at;
            }
        }
    }
}
