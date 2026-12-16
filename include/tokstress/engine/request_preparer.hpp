#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "tokstress/backend/backend_adapter.hpp"
#include "tokstress/config.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/time.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::engine {

/// A request that is ready to send.
struct PreparedRequest {
    std::uint64_t seq = 0;
    std::uint32_t max_output_tokens = 0;
    std::uint32_t prefix_group = 0;
    std::uint64_t prompt_hash = 0;  ///< `workload::prompt_hash()` of its messages
    net::HttpRequest http;
    std::string error;  ///< set if preparing it failed; `http` is then unusable
    Duration waited{};  ///< how long `pop()` blocked for it; zero if it was ready
};

/// Generates requests and their bodies ahead of time on its own thread, so that long prompts cost
/// nothing on the timed path. One per worker; `pop()` is called by that
/// worker's thread only.
class RequestPreparer {
public:
    static constexpr std::size_t kMaxBufferedBytes = std::size_t{16} << 20U;

    /// Keeps up to `depth` (at least 1) requests ready, as long as their bodies are below
    /// `kMaxBufferedBytes`, but always at least one. `next_seq` is shared by all workers.
    RequestPreparer(std::unique_ptr<workload::WorkloadSource> workload,
                    const backend::BackendAdapter& backend, const RunConfig& config,
                    std::atomic<std::uint64_t>& next_seq, std::size_t depth);
    ~RequestPreparer();

    RequestPreparer(const RequestPreparer&) = delete;
    RequestPreparer& operator=(const RequestPreparer&) = delete;
    RequestPreparer(RequestPreparer&&) = delete;
    RequestPreparer& operator=(RequestPreparer&&) = delete;

    /// Whether a buffer of `queued` requests with `bytes` of bodies is full: at `depth` requests,
    /// or at `kMaxBufferedBytes` once it holds at least one (so a huge request is still prepared).
    [[nodiscard]] static constexpr bool buffer_full(std::size_t queued, std::size_t bytes,
                                                    std::size_t depth) noexcept {
        return queued >= depth || (queued > 0 && bytes >= kMaxBufferedBytes);
    }

    /// Starts the thread; call once, before the first `pop()`.
    void start();
    /// Blocks until the buffer is full.
    void wait_full();
    /// The next request; blocks while none is ready, and says for how long in `waited`.
    [[nodiscard]] PreparedRequest pop();

private:
    void run();
    [[nodiscard]] PreparedRequest prepare();
    [[nodiscard]] bool full() const;  ///< call with `mutex_` held

    std::unique_ptr<workload::WorkloadSource> workload_;  ///< used by the thread only
    const backend::BackendAdapter& backend_;
    const RunConfig& config_;
    std::atomic<std::uint64_t>& next_seq_;
    std::size_t depth_;
    std::string extra_members_;  ///< `extra_body_members()` of `--extra-body`; empty == none

    std::mutex mutex_;
    std::condition_variable not_full_;
    std::condition_variable ready_;
    std::deque<PreparedRequest> queue_;
    std::size_t buffered_bytes_ = 0;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace tokstress::engine
