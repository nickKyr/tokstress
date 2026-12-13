#include "tokstress/engine/request_preparer.hpp"

#include <algorithm>
#include <exception>
#include <utility>

#include "tokstress/workload/prompt_hash.hpp"

namespace tokstress::engine {

RequestPreparer::RequestPreparer(std::unique_ptr<workload::WorkloadSource> workload,
                                 const backend::BackendAdapter& backend, const RunConfig& config,
                                 std::atomic<std::uint64_t>& next_seq, std::size_t depth)
    : workload_(std::move(workload)),
      backend_(backend),
      config_(config),
      next_seq_(next_seq),
      depth_(std::max<std::size_t>(1, depth)),
      extra_members_(config.extra_body.empty() ? std::string{}
                                               : extra_body_members(config.extra_body)) {}

RequestPreparer::~RequestPreparer() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    not_full_.notify_one();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void RequestPreparer::start() {
    thread_ = std::thread([this] { run(); });
}

void RequestPreparer::wait_full() {
    std::unique_lock<std::mutex> lock(mutex_);
    ready_.wait(lock, [this] { return full(); });
}

PreparedRequest RequestPreparer::pop() {
    std::unique_lock<std::mutex> lock(mutex_);
    Duration waited{};
    if (queue_.empty()) {  // the clock is read only then
        const TimePoint since = tokstress::now();
        ready_.wait(lock, [this] { return !queue_.empty(); });
        waited = tokstress::now() - since;
    }
    PreparedRequest request = std::move(queue_.front());
    request.waited = waited;
    queue_.pop_front();
    buffered_bytes_ -= request.http.body.size();
    lock.unlock();
    not_full_.notify_one();
    return request;
}

bool RequestPreparer::full() const {
    return queue_.size() >= depth_ || (!queue_.empty() && buffered_bytes_ >= kMaxBufferedBytes);
}

void RequestPreparer::run() {
    while (true) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            not_full_.wait(lock, [this] { return stop_ || !full(); });
            if (stop_) {
                return;
            }
        }
        PreparedRequest request = prepare();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            buffered_bytes_ += request.http.body.size();
            queue_.push_back(std::move(request));
        }
        ready_.notify_one();
    }
}

PreparedRequest RequestPreparer::prepare() {
    PreparedRequest out;
    out.seq = next_seq_.fetch_add(1, std::memory_order_relaxed);
    try {
        const workload::GeneratedRequest req = workload_->next(out.seq);
        out.max_output_tokens = req.max_output_tokens;
        out.prefix_group = req.prefix_group;
        out.prompt_hash = workload::prompt_hash(req);
        const bool request_usage = true;  // always requested; strict/fallback differ in how a miss
                                          // is handled, not in whether we ask
        backend_.build_request(req, config_.model, config_.api_key, request_usage, out.http);
        if (!extra_members_.empty()) {
            // No key in common (validate()), so merging is adding the members before the '}'.
            std::string& body = out.http.body;
            body.pop_back();
            body += ',';
            body += extra_members_;
            body += '}';
        }
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}

}  // namespace tokstress::engine
