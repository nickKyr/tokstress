#include "tokstress/engine/engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

#include "tokstress/arrival/closed_loop_arrival.hpp"
#include "tokstress/arrival/constant_rate_arrival.hpp"
#include "tokstress/arrival/poisson_arrival.hpp"
#include "tokstress/backend/openai_chat_adapter.hpp"
#include "tokstress/backend/openai_completions_adapter.hpp"
#include "tokstress/engine/run_control.hpp"
#include "tokstress/engine/thread_affinity.hpp"
#include "tokstress/engine/worker.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/stats/aggregator.hpp"
#include "tokstress/workload/jsonl_replay_workload.hpp"
#include "tokstress/workload/shared_prefix_workload.hpp"
#include "tokstress/workload/synthetic_workload.hpp"

namespace tokstress::engine {

namespace {

[[nodiscard]] std::unique_ptr<workload::WorkloadSource> make_base_workload(
    const RunConfig& config,
    const std::shared_ptr<const std::vector<workload::GeneratedRequest>>& jsonl_rows,
    unsigned worker_id) {
    if (config.workload == WorkloadKind::JsonlReplay) {
        return std::make_unique<workload::JsonlReplayWorkload>(jsonl_rows);
    }
    return std::make_unique<workload::SyntheticWorkload>(config.input_len, config.output_len,
                                                         config.seed + worker_id);
}

[[nodiscard]] std::unique_ptr<workload::WorkloadSource> make_workload(
    const RunConfig& config,
    const std::shared_ptr<const std::vector<workload::GeneratedRequest>>& jsonl_rows,
    unsigned worker_id) {
    auto base = make_base_workload(config, jsonl_rows, worker_id);
    if (config.prefix_groups == 0) {
        return base;
    }
    return std::make_unique<workload::SharedPrefixWorkload>(std::move(base), config.prefix_groups,
                                                            config.prefix_tokens);
}

[[nodiscard]] std::unique_ptr<arrival::ArrivalProcess> make_arrival(const RunConfig& config,
                                                                    unsigned worker_id,
                                                                    unsigned workers) {
    switch (config.mode) {
        case LoadMode::ClosedLoop:
            return std::make_unique<arrival::ClosedLoopArrival>();
        case LoadMode::Poisson:
            return std::make_unique<arrival::PoissonArrival>(config.rate_per_s / workers,
                                                             config.seed + 1000 + worker_id);
        case LoadMode::ConstantRate:
            return std::make_unique<arrival::ConstantRateArrival>(config.rate_per_s, worker_id,
                                                                  workers);
    }
    return std::make_unique<arrival::ClosedLoopArrival>();
}

/// Pre-warms every worker in parallel; throws if not one connection could be opened.
void prewarm(const std::vector<std::unique_ptr<Worker>>& workers, const std::string& url) {
    std::vector<std::thread> threads;
    threads.reserve(workers.size());
    for (const auto& worker : workers) {
        threads.emplace_back([&worker] { worker->prewarm(); });
    }
    for (auto& t : threads) {
        t.join();
    }
    ErrorKind last_error = ErrorKind::ConnectFailed;
    for (const auto& worker : workers) {
        if (worker->open_connections() > 0) {
            return;
        }
        last_error = worker->prewarm_error().value_or(last_error);
    }
    throw StartupError("cannot connect to " + url + " (" + std::string(to_string(last_error)) +
                       "): no pre-warm connection could be opened; is the server running? "
                       "(--no-prewarm skips this check)");
}

}  // namespace

Engine::Engine(RunConfig config) : config_(std::move(config)) {
    if (config_.backend == BackendKind::OpenAiCompletions) {
        backend_ = std::make_unique<backend::OpenAiCompletionsAdapter>();
    } else {
        backend_ = std::make_unique<backend::OpenAiChatAdapter>();
    }
}

std::optional<std::string> connection_split_warning(unsigned max_connections, unsigned workers) {
    if (max_connections == 0 || workers == 0) {
        return std::nullopt;
    }
    const std::string prefix = "--max-connections " + std::to_string(max_connections);
    if (max_connections < workers) {
        return prefix + " is smaller than the number of workers (" + std::to_string(workers) +
               "): only " + std::to_string(max_connections) + " workers will run";
    }
    if (max_connections % workers != 0) {
        return prefix + " is not divisible by the number of workers (" + std::to_string(workers) +
               "): some workers get " + std::to_string(max_connections / workers) +
               " connections and some " + std::to_string(max_connections / workers + 1) +
               ", so some requests wait longer than others";
    }
    return std::nullopt;
}

unsigned Engine::requested_workers() const {
    if (config_.workers != 0) {
        return config_.workers;
    }
    const unsigned hw = std::thread::hardware_concurrency();
    return std::max(1U, std::min(hw == 0 ? 8U : hw, 8U));
}

unsigned Engine::resolve_workers() const {
    const unsigned workers = requested_workers();
    // Every worker needs at least one connection of its own (0 would mean "unlimited").
    return config_.max_connections == 0 ? workers : std::min(workers, config_.max_connections);
}

stats::RunSummary Engine::run(report::Reporter& reporter) {
    const net::Endpoint endpoint = net::parse_endpoint(config_.url);
    const unsigned num_workers = resolve_workers();
    if (const auto w = connection_split_warning(config_.max_connections, requested_workers())) {
        std::fprintf(stderr, "tokstress: warning: %s\n", w->c_str());
    }

    std::shared_ptr<const std::vector<workload::GeneratedRequest>> jsonl_rows;
    if (config_.workload == WorkloadKind::JsonlReplay) {
        jsonl_rows = workload::JsonlReplayWorkload::load(config_.dataset_path).rows;
    }

    std::atomic<std::uint64_t> next_seq{0};
    RunControl control(effective_max_consecutive_errors(config_));
    const WorkerSharedState shared{&config_, backend_.get(), &next_seq, &control};

    const auto share = [num_workers](unsigned total, unsigned worker) {
        return total / num_workers + (worker < total % num_workers ? 1 : 0);
    };

    std::vector<stats::LiveCounters> live_counters(num_workers);
    std::vector<std::unique_ptr<Worker>> workers;
    workers.reserve(num_workers);
    for (unsigned i = 0; i < num_workers; ++i) {
        workers.push_back(std::make_unique<Worker>(
            static_cast<std::uint16_t>(i), shared, make_workload(config_, jsonl_rows, i),
            make_arrival(config_, i, num_workers), endpoint, 256, live_counters[i],
            share(config_.concurrency, i), share(config_.max_connections, i)));
    }

    if (config_.prewarm_connections) {
        prewarm(workers, config_.url);
    }

    reporter.on_run_start(config_);
    if (config_.pin_threads && !thread_pinning_supported()) {
        std::fprintf(stderr, "tokstress: warning: --pin-threads has no effect on this platform\n");
    }
    const bool pin = config_.pin_threads && thread_pinning_supported();
    const TimePoint t0 = tokstress::now();

    std::atomic<unsigned> remaining{num_workers};
    std::vector<std::thread> threads;
    threads.reserve(num_workers);
    for (unsigned i = 0; i < num_workers; ++i) {
        threads.emplace_back([&workers, &remaining, t0, pin, i] {
            if (pin) {
                if (const auto err = pin_current_thread(i)) {
                    std::fprintf(stderr, "tokstress: warning: cannot pin worker %u: %s\n", i,
                                 err->c_str());
                }
            }
            workers[i]->run(t0);
            remaining.fetch_sub(1, std::memory_order_release);
        });
    }

    // The progress denominator is the planned run (warm-up + duration); the drain phase is
    // shown separately, and only while it is happening, since most runs drain in well under
    // the drain timeout.
    const double planned_s =
        std::chrono::duration<double>(config_.warmup + config_.duration).count();
    const double drain_timeout_s = std::chrono::duration<double>(config_.drain_timeout).count();
    while (remaining.load(std::memory_order_acquire) > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        report::ProgressSnapshot snapshot;
        for (const auto& lc : live_counters) {
            snapshot.started += lc.started.load(std::memory_order_relaxed);
            snapshot.completed += lc.completed.load(std::memory_order_relaxed);
            snapshot.errors += lc.errors.load(std::memory_order_relaxed);
            snapshot.output_tokens += lc.output_tokens.load(std::memory_order_relaxed);
        }
        snapshot.elapsed_s = std::chrono::duration<double>(tokstress::now() - t0).count();
        snapshot.total_s = planned_s;
        snapshot.drain_timeout_s = drain_timeout_s;
        if (snapshot.elapsed_s > planned_s && !control.aborted()) {
            snapshot.draining = true;
            snapshot.drain_elapsed_s = snapshot.elapsed_s - planned_s;
        }
        reporter.on_progress(snapshot);
    }
    for (auto& t : threads) {
        t.join();
    }

    std::vector<stats::RequestRecord> all_records;
    stats::Histogram merged_itl;
    stats::Histogram merged_schedule_delay;
    for (const auto& worker : workers) {
        const auto& recorder = worker->recorder();
        for (const auto& rec : recorder.records()) {
            all_records.push_back(rec);
        }
        merged_itl.merge_from(recorder.itl_histogram());
        merged_schedule_delay.merge_from(recorder.schedule_delay_histogram());
    }

    // Aggregator excludes warm-up records itself, so `all_records` (used as-is below for the
    // raw/csv reporters too, which document warm-up rows rather than omitting them) is also the
    // right input here (docs/design.md 3.1).
    // An aborted run measured for less than `duration`, and its rates must say so.
    Duration window = config_.duration;
    if (control.aborted()) {
        window = std::clamp<Duration>(control.abort_time() - (t0 + config_.warmup),
                                      Duration::zero(), config_.duration);
    }
    stats::RunSummary summary = stats::Aggregator::aggregate(
        all_records, merged_itl, merged_schedule_delay, config_.slo, window);
    summary.precise_timers = config_.precise_timers;
    if (control.aborted()) {
        summary.abort_reason = control.abort_reason();
    }
    reporter.on_finish(summary, all_records);
    return summary;
}

}  // namespace tokstress::engine
