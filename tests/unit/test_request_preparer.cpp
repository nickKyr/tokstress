#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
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

TEST(RequestPreparer, CanBeDestroyedWithoutEverStarting) {
    const Fixture f(2, 10);
}
