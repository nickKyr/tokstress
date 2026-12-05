#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include "tokstress/backend/openai_chat_adapter.hpp"
#include "tokstress/backend/openai_completions_adapter.hpp"

using namespace tokstress;
using namespace tokstress::backend;
using namespace tokstress::workload;

namespace {

GeneratedRequest two_turn_request() {
    GeneratedRequest req;
    req.messages.push_back({"system", "be helpful"});
    req.messages.push_back({"user", "hi"});
    req.max_output_tokens = 42;
    return req;
}

}  // namespace

TEST(OpenAiChatAdapter, BuildRequestTargetsChatCompletions) {
    OpenAiChatAdapter adapter;
    net::HttpRequest out;
    adapter.build_request(two_turn_request(), "my-model", "", true, out);
    EXPECT_EQ(out.method, "POST");
    EXPECT_EQ(out.target, "/chat/completions");

    const auto body = nlohmann::json::parse(out.body);
    EXPECT_EQ(body["model"], "my-model");
    EXPECT_EQ(body["stream"], true);
    EXPECT_EQ(body["max_tokens"], 42);
    EXPECT_EQ(body["stream_options"]["include_usage"], true);
    ASSERT_EQ(body["messages"].size(), 2U);
    EXPECT_EQ(body["messages"][0]["role"], "system");
    EXPECT_EQ(body["messages"][1]["content"], "hi");
}

TEST(OpenAiChatAdapter, OmitsStreamOptionsWhenUsageNotRequested) {
    OpenAiChatAdapter adapter;
    net::HttpRequest out;
    adapter.build_request(two_turn_request(), "m", "", false, out);
    const auto body = nlohmann::json::parse(out.body);
    EXPECT_FALSE(body.contains("stream_options"));
}

TEST(OpenAiChatAdapter, AddsAuthorizationHeaderOnlyWhenKeyNonEmpty) {
    OpenAiChatAdapter adapter;
    net::HttpRequest with_key;
    adapter.build_request(two_turn_request(), "m", "sk-secret", true, with_key);
    bool found = false;
    for (const auto& [name, value] : with_key.headers) {
        if (name == "Authorization") {
            EXPECT_EQ(value, "Bearer sk-secret");
            found = true;
        }
    }
    EXPECT_TRUE(found);

    net::HttpRequest without_key;
    adapter.build_request(two_turn_request(), "m", "", true, without_key);
    for (const auto& [name, value] : without_key.headers) {
        EXPECT_NE(name, "Authorization");
    }
}

TEST(OpenAiChatAdapter, ParsesContentDelta) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(
        R"({"choices":[{"index":0,"delta":{"content":"hel"},"finish_reason":null}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Content);
    EXPECT_EQ(ev.content, "hel");
}

TEST(OpenAiChatAdapter, ConcatenatesMultipleChoicesContent) {
    OpenAiChatAdapter adapter;
    const auto ev =
        adapter.parse_event(R"({"choices":[{"delta":{"content":"a"}},{"delta":{"content":"b"}}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Content);
    EXPECT_EQ(ev.content, "ab");
}

TEST(OpenAiChatAdapter, ParsesUsageChunkEvenWithEmptyChoices) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(
        R"({"choices":[],"usage":{"prompt_tokens":12,"completion_tokens":34}})");
    ASSERT_EQ(ev.kind, StreamEvent::Kind::Usage);
    ASSERT_TRUE(ev.usage.has_value());
    EXPECT_EQ(ev.usage->prompt_tokens, 12U);
    EXPECT_EQ(ev.usage->completion_tokens, 34U);
}

TEST(OpenAiChatAdapter, NullFinishReasonIsNotReported) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(
        R"({"choices":[{"index":0,"delta":{"content":"hel"},"finish_reason":null}]})");
    EXPECT_FALSE(ev.finish_reason.has_value());
}

TEST(OpenAiChatAdapter, ParsesFinishReasonOnEmptyDeltaChunk) {
    OpenAiChatAdapter adapter;
    const auto length =
        adapter.parse_event(R"({"choices":[{"index":0,"delta":{},"finish_reason":"length"}]})");
    EXPECT_EQ(length.kind, StreamEvent::Kind::Empty);
    ASSERT_TRUE(length.finish_reason.has_value());
    EXPECT_EQ(*length.finish_reason, FinishReason::Length);

    const auto stop =
        adapter.parse_event(R"({"choices":[{"finish_reason":"stop","index":0,"delta":{}}]})");
    ASSERT_TRUE(stop.finish_reason.has_value());
    EXPECT_EQ(*stop.finish_reason, FinishReason::Stop);
}

TEST(OpenAiChatAdapter, FinishReasonAlongsideContentAndUsage) {
    OpenAiChatAdapter adapter;
    const auto with_content =
        adapter.parse_event(R"({"choices":[{"delta":{"content":"x"},"finish_reason":"stop"}]})");
    EXPECT_EQ(with_content.kind, StreamEvent::Kind::Content);
    ASSERT_TRUE(with_content.finish_reason.has_value());
    EXPECT_EQ(*with_content.finish_reason, FinishReason::Stop);

    // llama.cpp's final chunk: finish_reason plus usage in one payload.
    const auto with_usage =
        adapter.parse_event(R"({"choices":[{"delta":{},"finish_reason":"length"}],)"
                            R"("usage":{"prompt_tokens":5,"completion_tokens":7}})");
    EXPECT_EQ(with_usage.kind, StreamEvent::Kind::Usage);
    ASSERT_TRUE(with_usage.finish_reason.has_value());
    EXPECT_EQ(*with_usage.finish_reason, FinishReason::Length);
}

TEST(OpenAiChatAdapter, EmptyContentStringIsNotAToken) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(
        R"({"choices":[{"delta":{"role":"assistant","content":""},"finish_reason":null}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Empty);
}

TEST(OpenAiChatAdapter, DoneSentinel) {
    OpenAiChatAdapter adapter;
    EXPECT_EQ(adapter.parse_event("[DONE]").kind, StreamEvent::Kind::Done);
}

TEST(OpenAiChatAdapter, EmptyPayload) {
    OpenAiChatAdapter adapter;
    EXPECT_EQ(adapter.parse_event("").kind, StreamEvent::Kind::Empty);
    EXPECT_EQ(adapter.parse_event("   ").kind, StreamEvent::Kind::Empty);
}

TEST(OpenAiChatAdapter, DeltaWithNoContentFieldIsEmptyNotMalformed) {
    OpenAiChatAdapter adapter;
    const auto ev =
        adapter.parse_event(R"({"choices":[{"delta":{"role":"assistant"},"finish_reason":null}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Empty);
}

TEST(OpenAiChatAdapter, MalformedJsonClassifiedNotThrown) {
    OpenAiChatAdapter adapter;
    EXPECT_NO_THROW({
        const auto ev = adapter.parse_event("{not valid json");
        EXPECT_EQ(ev.kind, StreamEvent::Kind::Malformed);
    });
}

TEST(OpenAiChatAdapter, TrailingGarbageAfterJsonIsMalformed) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(R"({"choices":[]} trailing garbage)");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Malformed);
}

TEST(OpenAiCompletionsAdapter, BuildRequestTargetsLegacyCompletions) {
    OpenAiCompletionsAdapter adapter;
    net::HttpRequest out;
    adapter.build_request(two_turn_request(), "m", "", true, out);
    EXPECT_EQ(out.target, "/completions");
    const auto body = nlohmann::json::parse(out.body);
    EXPECT_TRUE(body["prompt"].get<std::string>().find("hi") != std::string::npos);
}

TEST(OpenAiCompletionsAdapter, ParsesTextDelta) {
    OpenAiCompletionsAdapter adapter;
    const auto ev = adapter.parse_event(R"({"choices":[{"index":0,"text":"tok"}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Content);
    EXPECT_EQ(ev.content, "tok");
}

TEST(OpenAiCompletionsAdapter, DoneAndMalformed) {
    OpenAiCompletionsAdapter adapter;
    EXPECT_EQ(adapter.parse_event("[DONE]").kind, StreamEvent::Kind::Done);
    EXPECT_EQ(adapter.parse_event("{broken").kind, StreamEvent::Kind::Malformed);
}

TEST(OpenAiCompletionsAdapter, FinalEmptyTextChunkCarriesFinishReasonNotAToken) {
    OpenAiCompletionsAdapter adapter;
    const auto ev =
        adapter.parse_event(R"({"choices":[{"index":0,"text":"","finish_reason":"length"}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Empty);
    ASSERT_TRUE(ev.finish_reason.has_value());
    EXPECT_EQ(*ev.finish_reason, FinishReason::Length);
}

TEST(FinishReasonFromString, MapsKnownAndUnknownValues) {
    EXPECT_EQ(finish_reason_from_string(""), FinishReason::Unknown);
    EXPECT_EQ(finish_reason_from_string("stop"), FinishReason::Stop);
    EXPECT_EQ(finish_reason_from_string("eos"), FinishReason::Stop);
    EXPECT_EQ(finish_reason_from_string("length"), FinishReason::Length);
    EXPECT_EQ(finish_reason_from_string("content_filter"), FinishReason::Other);
    EXPECT_EQ(to_string(FinishReason::Length), "length");
    EXPECT_EQ(to_string(FinishReason::Unknown), "unknown");
}

TEST(OpenAiChatAdapter, ReasoningDeltasAreContentTokens) {
    OpenAiChatAdapter adapter;
    for (const char* field : {"reasoning_content", "reasoning"}) {
        const std::string prefix = std::string(R"({"choices":[{"delta":{"content":null,")") + field;
        const auto token = adapter.parse_event(prefix + R"(":"hm"}}]})");
        EXPECT_EQ(token.kind, StreamEvent::Kind::Content) << field;
        EXPECT_EQ(token.content, "hm");
        EXPECT_EQ(adapter.parse_event(prefix + R"(":""}}]})").kind, StreamEvent::Kind::Empty);
        EXPECT_EQ(adapter.parse_event(prefix + R"(":null}}]})").kind, StreamEvent::Kind::Empty);
    }
}

TEST(BackendAdapters, ContentAlongsideUsageIsNotDropped) {
    const OpenAiChatAdapter chat;
    const OpenAiCompletionsAdapter completions;
    const std::string usage = R"(,"usage":{"prompt_tokens":5,"completion_tokens":1}})";
    for (const auto& ev : {chat.parse_event(R"({"choices":[{"delta":{"content":"x"}}])" + usage),
                           completions.parse_event(R"({"choices":[{"text":"x"}])" + usage)}) {
        EXPECT_EQ(ev.kind, StreamEvent::Kind::Content);
        EXPECT_EQ(ev.content, "x");
        ASSERT_TRUE(ev.usage.has_value());
        EXPECT_EQ(ev.usage->completion_tokens, 1U);
    }
}

TEST(BackendAdapters, CachedPromptTokens) {
    const OpenAiChatAdapter chat;
    const OpenAiCompletionsAdapter completions;
    const auto parse_both = [&](const std::string& fields) {
        const std::string payload = R"({"choices":[],)" + fields + "}";
        const auto a = chat.parse_event(payload);
        const auto b = completions.parse_event(payload);
        EXPECT_EQ(a.kind, b.kind);
        EXPECT_EQ(a.cached_tokens, b.cached_tokens);
        EXPECT_EQ(a.timings_prompt_tokens, b.timings_prompt_tokens);
        return a;
    };
    const std::string usage =
        R"("usage":{"prompt_tokens":90,"prompt_tokens_details":{"audio_tokens":1,)"
        R"("cached_tokens":64},"completion_tokens":7})";
    const std::string timings = R"("timings":{"cache_n":60,"prompt_n":30,"prompt_ms":1.5})";

    const auto from_usage = parse_both(usage);
    EXPECT_EQ(from_usage.kind, StreamEvent::Kind::Usage);
    EXPECT_EQ(from_usage.cached_tokens, 64U);
    EXPECT_EQ(from_usage.usage->completion_tokens, 7U) << "fields after the nested object";
    EXPECT_FALSE(from_usage.timings_prompt_tokens.has_value());

    const auto from_timings = parse_both(timings);
    EXPECT_EQ(from_timings.kind, StreamEvent::Kind::Empty);
    EXPECT_EQ(from_timings.cached_tokens, 60U);
    EXPECT_EQ(from_timings.timings_prompt_tokens, 90U);

    EXPECT_EQ(parse_both(timings + "," + usage).cached_tokens, 64U) << "usage wins, in any order";
    EXPECT_EQ(parse_both(usage + "," + timings).cached_tokens, 64U);

    for (const char* absent :
         {R"("usage":{"prompt_tokens":9,"prompt_tokens_details":null,"completion_tokens":7})",
          R"("usage":{"prompt_tokens":9,"prompt_tokens_details":{"cached_tokens":null},)"
          R"("completion_tokens":7})",
          R"("usage":{"prompt_tokens":9,"completion_tokens":7},"timings":{"prompt_n":9})",
          R"("usage":{"prompt_tokens":9,"completion_tokens":7},"timings":null)"}) {
        const auto ev = parse_both(absent);
        EXPECT_FALSE(ev.cached_tokens.has_value()) << absent;
        ASSERT_TRUE(ev.usage.has_value()) << absent;
        EXPECT_EQ(ev.usage->completion_tokens, 7U) << absent;
    }
}

TEST(OpenAiChatAdapter, UsageNextToAnEmptyDeltaAndANullFinishReason) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(
        R"({"choices":[{"index":0,"delta":{},"finish_reason":null}],)"
        R"("usage":{"prompt_tokens":19,"completion_tokens":128,"total_tokens":147,"cost":0.1}})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Usage);
    ASSERT_TRUE(ev.usage);
    EXPECT_EQ(ev.usage->prompt_tokens, 19U);
    EXPECT_EQ(ev.usage->completion_tokens, 128U);
    EXPECT_FALSE(ev.finish_reason) << "null says nothing";
}

TEST(OpenAiChatAdapter, UsageWithoutTokenCountsIsNoUsage) {
    OpenAiChatAdapter adapter;
    for (const char* payload :
         {R"({"choices":[],"usage":null})", R"({"choices":[],"usage":{}})",
          R"({"choices":[],"usage":{"input_tokens":5,"output_tokens":7}})",
          R"({"choices":[],"usage":{"prompt_tokens":null,"completion_tokens":"x"}})"}) {
        const auto ev = adapter.parse_event(payload);
        EXPECT_FALSE(ev.usage) << payload << ": would overwrite a real usage with zeros";
        EXPECT_NE(ev.kind, StreamEvent::Kind::Usage) << payload;
    }
    const auto partial = adapter.parse_event(R"({"choices":[],"usage":{"completion_tokens":3}})");
    ASSERT_TRUE(partial.usage) << "one count is enough";
    EXPECT_EQ(partial.usage->completion_tokens, 3U);
}

TEST(OpenAiChatAdapter, NullReasoningContentNextToContentIsFine) {
    OpenAiChatAdapter adapter;
    const auto ev = adapter.parse_event(
        R"({"choices":[{"index":0,"delta":{"reasoning_content":null,"content":"The"},)"
        R"("logprobs":null,"finish_reason":null,"matched_stop":null}]})");
    EXPECT_EQ(ev.kind, StreamEvent::Kind::Content);
    EXPECT_EQ(ev.content, "The");
}

TEST(OpenAiCompletionsAdapter, UsageWithoutTokenCountsIsNoUsage) {
    OpenAiCompletionsAdapter adapter;
    EXPECT_FALSE(adapter.parse_event(R"({"choices":[],"usage":{"input_tokens":5}})").usage);
    const auto ev = adapter.parse_event(
        R"({"choices":[{"text":"","finish_reason":null}],"usage":{"prompt_tokens":4,"completion_tokens":2}})");
    ASSERT_TRUE(ev.usage);
    EXPECT_EQ(ev.usage->prompt_tokens, 4U);
}
