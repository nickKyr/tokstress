#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <thread>

#include "tokstress/backend/openai_chat_adapter.hpp"
#include "tokstress/engine/request_preparer.hpp"

using namespace tokstress;
using namespace std::chrono_literals;
using engine::RequestPreparer;

namespace {

class FakeWorkload final : public workload::WorkloadSource {
public:
    FakeWorkload(std::atomic<int>& calls, std::size_t chars) : calls_(calls), chars_(chars) {}
    workload::GeneratedRequest next(std::uint64_t seq) override {
        ++calls_;
        if (seq == 1) {
            throw std::runtime_error("bad row");
        }
        workload::GeneratedRequest req;
        req.messages.push_back({"user", std::string(chars_, 'x')});
        req.max_output_tokens = 7;
        req.prefix_group = 3;
        return req;
    }
    [[nodiscard]] bool is_deterministic() const override { return true; }

private:
    std::atomic<int>& calls_;
    std::size_t chars_;
};

struct Fixture {
    Fixture(std::size_t depth, std::size_t chars)
        : preparer(std::make_unique<FakeWorkload>(calls, chars), backend, config, next_seq, depth) {
        config.model = "m";
    }
    std::atomic<int> calls{0};
    std::atomic<std::uint64_t> next_seq{0};
    backend::OpenAiChatAdapter backend;
    RunConfig config;
    RequestPreparer preparer;
};

}  // namespace

TEST(RequestPreparer, FillsUpToItsDepthAndRefills) {
    Fixture f(3, 10);
    f.preparer.start();
    f.preparer.wait_full();
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(f.calls, 3) << "no more than its depth";
    (void)f.preparer.pop();
    f.preparer.wait_full();
    EXPECT_EQ(f.calls, 4);
}

TEST(RequestPreparer, RequestsComeInOrderAndReadyToSend) {
    Fixture f(1, 10);
    f.preparer.start();
    for (std::uint64_t seq = 0; seq < 50; ++seq) {  // far more than its depth: pop() waits
        const auto request = f.preparer.pop();
        EXPECT_EQ(request.seq, seq);
        if (seq == 1) {
            EXPECT_EQ(request.error, "bad row") << "reported, and the others go on";
            continue;
        }
        EXPECT_TRUE(request.error.empty());
        EXPECT_EQ(request.max_output_tokens, 7U);
        EXPECT_EQ(request.prefix_group, 3U);
        EXPECT_NE(request.http.body.find("xxxxxxxxxx"), std::string::npos);
    }
}

TEST(RequestPreparer, BuffersAtMostSomeMegabytesButAlwaysOneRequest) {
    Fixture f(100, RequestPreparer::kMaxBufferedBytes);
    f.preparer.start();
    f.preparer.wait_full();
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(f.calls, 1);
    EXPECT_GE(f.preparer.pop().http.body.size(), RequestPreparer::kMaxBufferedBytes);
}

TEST(RequestPreparer, BufferIsFullAtItsDepthOrItsByteLimitButNeverEmpty) {
    constexpr auto kLimit = RequestPreparer::kMaxBufferedBytes;
    EXPECT_FALSE(RequestPreparer::buffer_full(3, 100, 4));
    EXPECT_TRUE(RequestPreparer::buffer_full(4, 100, 4)) << "at its depth";
    EXPECT_FALSE(RequestPreparer::buffer_full(3, kLimit - 1, 100));
    EXPECT_TRUE(RequestPreparer::buffer_full(3, kLimit, 100)) << "at the byte limit";
    EXPECT_TRUE(RequestPreparer::buffer_full(1, 3 * kLimit, 100)) << "one huge request";
    EXPECT_FALSE(RequestPreparer::buffer_full(0, kLimit, 100)) << "always at least one";
}

TEST(RequestPreparer, LargeRequestsStopAtTheByteLimitAndRefillBelowIt) {
    // Each body is just over a third of the limit: three fill the buffer, two do not.
    class LargeWorkload final : public workload::WorkloadSource {
    public:
        explicit LargeWorkload(std::atomic<int>& calls) : calls_(calls) {}
        workload::GeneratedRequest next(std::uint64_t /*seq*/) override {
            ++calls_;
            workload::GeneratedRequest req;
            req.messages.push_back(
                {"user", std::string(RequestPreparer::kMaxBufferedBytes / 3, 'x')});
            return req;
        }
        [[nodiscard]] bool is_deterministic() const override { return true; }

    private:
        std::atomic<int>& calls_;
    };
    std::atomic<int> calls{0};
    std::atomic<std::uint64_t> next_seq{0};
    const backend::OpenAiChatAdapter backend;
    const RunConfig config;
    RequestPreparer preparer(std::make_unique<LargeWorkload>(calls), backend, config, next_seq,
                             100);
    preparer.start();
    // Full only once the third is in; it prepares the next only once it is no longer full.
    preparer.wait_full();
    EXPECT_EQ(calls, 3);
    (void)preparer.pop();
    preparer.wait_full();
    EXPECT_EQ(calls, 4);
}

TEST(RequestPreparer, SaysHowLongPopWaitedAndZeroIfARequestWasReady) {
    class SlowWorkload final : public workload::WorkloadSource {
    public:
        workload::GeneratedRequest next(std::uint64_t /*seq*/) override {
            std::this_thread::sleep_for(100ms);
            return {};
        }
        [[nodiscard]] bool is_deterministic() const override { return true; }
    };
    std::atomic<std::uint64_t> next_seq{0};
    const backend::OpenAiChatAdapter backend;
    const RunConfig config;
    RequestPreparer preparer(std::make_unique<SlowWorkload>(), backend, config, next_seq, 1);
    preparer.start();
    preparer.wait_full();
    EXPECT_EQ(preparer.pop().waited, Duration::zero()) << "it was ready";
    const TimePoint before = tokstress::now();
    const Duration waited = preparer.pop().waited;  // the next one has only just been started
    EXPECT_GT(waited, Duration(10ms));
    EXPECT_LE(waited, tokstress::now() - before);
}

TEST(RequestPreparer, CanBeDestroyedWithoutEverStarting) {
    const Fixture f(2, 10);
}

TEST(RequestPreparer, AddsTheExtraBodyToEveryRequest) {
    std::atomic<int> calls{0};
    std::atomic<std::uint64_t> next_seq{0};
    backend::OpenAiChatAdapter backend;
    RunConfig config;
    config.model = "m";
    config.extra_body = R"({ "chat_template_kwargs": {"enable_thinking": false}, "top_k": 20 })";
    RequestPreparer preparer(std::make_unique<FakeWorkload>(calls, 10), backend, config, next_seq,
                             2);
    preparer.start();
    const auto request = preparer.pop();
    ASSERT_TRUE(request.error.empty());
    const auto body = nlohmann::json::parse(request.http.body);
    EXPECT_EQ(body["chat_template_kwargs"], nlohmann::json({{"enable_thinking", false}}));
    EXPECT_EQ(body["top_k"], 20);
    EXPECT_EQ(body["model"], "m") << "the adapter's fields are kept";
    EXPECT_EQ(body["stream"], true);
    EXPECT_EQ(body["max_tokens"], 7);
    EXPECT_EQ(body["messages"][0]["content"], "xxxxxxxxxx");
    EXPECT_EQ(request.http.body.find(' '), std::string::npos) << "compact";
}

TEST(RequestPreparer, AnEmptyExtraObjectLeavesTheBodyAlone) {
    std::atomic<int> calls{0};
    std::atomic<std::uint64_t> next_seq{0};
    backend::OpenAiChatAdapter backend;
    RunConfig config;
    config.model = "m";
    config.extra_body = "{}";
    RequestPreparer preparer(std::make_unique<FakeWorkload>(calls, 10), backend, config, next_seq,
                             1);
    preparer.start();
    const auto request = preparer.pop();
    net::HttpRequest plain;
    workload::GeneratedRequest req;
    req.messages.push_back({"user", std::string(10, 'x')});
    req.max_output_tokens = 7;
    backend.build_request(req, "m", "", true, plain);
    EXPECT_EQ(request.http.body, plain.body);
}
