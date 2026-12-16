#include "tokstress/engine/engine.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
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
#include "tokstress/report/platform.hpp"
#include "tokstress/stats/aggregator.hpp"
#include "tokstress/workload/jsonl_replay_workload.hpp"
#include "tokstress/workload/random_text.hpp"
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
    // The seed is set by resolve_seed() before a run starts.
    // NOLINTBEGIN(bugprone-unchecked-optional-access)
    return std::make_unique<workload::SyntheticWorkload>(
        config.input_len, config.output_len, workload::mix_seed(*config.seed, worker_id));
    // NOLINTEND(bugprone-unchecked-optional-access)
}

[[nodiscard]] std::unique_ptr<workload::WorkloadSource> make_workload(
    const RunConfig& config,
    const std::shared_ptr<const std::vector<workload::GeneratedRequest>>& jsonl_rows,
    unsigned worker_id) {
    auto base = make_base_workload(config, jsonl_rows, worker_id);
    if (config.prefix_groups == 0) {
        return base;
    }
    // The seed is set by resolve_seed() before a run starts.
    // NOLINTBEGIN(bugprone-unchecked-optional-access)
    return std::make_unique<workload::SharedPrefixWorkload>(std::move(base), config.prefix_groups,
                                                            config.prefix_tokens, *config.seed);
    // NOLINTEND(bugprone-unchecked-optional-access)
}

[[nodiscard]] std::unique_ptr<arrival::ArrivalProcess> make_arrival(const RunConfig& config,
                                                                    unsigned worker_id,
                                                                    unsigned workers) {
    switch (config.mode) {
        case LoadMode::ClosedLoop:
            return std::make_unique<arrival::ClosedLoopArrival>();
        case LoadMode::Poisson:
            // The seed is set by resolve_seed() before a run starts.
            // NOLINTBEGIN(bugprone-unchecked-optional-access)
            return std::make_unique<arrival::PoissonArrival>(config.rate_per_s / workers,
                                                             *config.seed + 1000 + worker_id);
            // NOLINTEND(bugprone-unchecked-optional-access)
        case LoadMode::ConstantRate:
            return std::make_unique<arrival::ConstantRateArrival>(config.rate_per_s, worker_id,
                                                                  workers);
    }
    return std::make_unique<arrival::ClosedLoopArrival>();
}

/// Pre-warms every worker in parallel; throws if not one connection could be opened.
void prewarm(const std::vector<std::unique_ptr<Worker>>& workers, const std::string& url) {
    std::atomic<std::size_t> opened_so_far{0};
    std::vector<std::thread> threads;
    threads.reserve(workers.size());
    for (const auto& worker : workers) {
        threads.emplace_back([&worker, &opened_so_far] { worker->prewarm(opened_so_far); });
    }
    for (auto& t : threads) {
        t.join();
    }
    ErrorKind last_error = ErrorKind::ConnectFailed;
    std::size_t opened = 0;
    std::size_t wanted = 0;
    for (const auto& worker : workers) {
        opened += worker->open_connections();
        wanted += worker->prewarm_target();
        last_error = worker->prewarm_error().value_or(last_error);
    }
    if (opened == wanted) {
        return;
    }
    if (opened > 0) {
        std::fprintf(
            stderr, "tokstress: warning: pre-warm opened %zu of %zu connections (last error: %s)\n",
            opened, wanted, std::string(to_string(last_error)).c_str());
        return;
    }
    throw StartupError("cannot connect to " + url + " (" + std::string(to_string(last_error)) +
                       "): no pre-warm connection could be opened; is the server running? "
                       "(--no-prewarm skips this check)");
}

}  // namespace

Engine::Engine(RunConfig config, WorkloadFactory workload) : Engine(std::move(config)) {
    workload_ = std::move(workload);
}

Engine::Engine(RunConfig config) : config_(std::move(config)) {
    resolve_seed(config_);
    if (!config_.extra_body.empty()) {
        if (auto error = extra_body_error(config_.extra_body)) {
            throw StartupError("--extra-body: " + *error);
        }
    }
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

unsigned resolve_connect_concurrency(std::optional<unsigned> configured, unsigned workers) {
    return configured.value_or(std::max(8U, workers));
}

std::optional<std::string> connect_concurrency_warning(std::optional<unsigned> configured,
                                                       unsigned workers) {
    if (!configured || *configured >= workers) {
        return std::nullopt;
    }
    return "--connect-concurrency " + std::to_string(*configured) +
           " is smaller than the number of workers: one connect per worker (" +
           std::to_string(workers) + ") can run at once";
}

std::uint32_t longest_output(const RunConfig& config,
                             const std::vector<workload::GeneratedRequest>* rows) {
    if (rows != nullptr) {
        std::uint32_t longest = 0;
        for (const auto& row : *rows) {
            longest = std::max(longest, row.max_output_tokens);
        }
        return longest;
    }
    const LengthDistribution& dist = config.output_len;
    double longest = dist.mean;
    if (dist.kind == LengthDistKind::Uniform) {
        longest += dist.spread;
    } else if (dist.kind == LengthDistKind::Normal && dist.spread > 0.0) {
        longest = dist.max_tokens;
    }
    return static_cast<std::uint32_t>(
        std::clamp<double>(longest, dist.min_tokens, dist.max_tokens));
}

std::optional<std::string> request_timeout_warning(std::uint32_t max_tokens,
                                                   Duration request_timeout) {
    constexpr std::uint32_t kSlowTokensPerSecond = 10;
    const Duration needed = Duration(std::chrono::seconds(max_tokens)) / kSlowTokensPerSecond;
    if (request_timeout <= Duration::zero() || needed <= request_timeout) {
        return std::nullopt;
    }
    return "outputs of up to " + std::to_string(max_tokens) + " tokens need about " +
           std::to_string(std::chrono::duration_cast<std::chrono::seconds>(needed).count()) +
           " s at 10 tokens/s, longer than --request-timeout; such requests would fail";
}

unsigned requested_worker_count(const RunConfig& config) {
    if (config.workers != 0) {
        return config.workers;
    }
    const unsigned hw = std::thread::hardware_concurrency();
    return std::max(1U, std::min(hw == 0 ? 8U : hw, 8U));
}

unsigned resolve_worker_count(const RunConfig& config) {
    const unsigned workers = requested_worker_count(config);
    // Every worker needs at least one connection of its own (0 would mean "unlimited").
    return config.max_connections == 0 ? workers : std::min(workers, config.max_connections);
}

stats::RunSummary Engine::run(report::Reporter& reporter) {
    const net::Endpoint endpoint = net::parse_endpoint(config_.url);
    const unsigned num_workers = resolve_worker_count(config_);
    if (const auto w =
            connection_split_warning(config_.max_connections, requested_worker_count(config_))) {
        std::fprintf(stderr, "tokstress: warning: %s\n", w->c_str());
    }

    if (const auto w = connect_concurrency_warning(config_.connect_concurrency, num_workers)) {
        std::fprintf(stderr, "tokstress: warning: %s\n", w->c_str());
    }

    std::shared_ptr<const std::vector<workload::GeneratedRequest>> jsonl_rows = dataset_;
    if (config_.workload == WorkloadKind::JsonlReplay && !jsonl_rows) {
        jsonl_rows = workload::JsonlReplayWorkload::load(config_.dataset_path).rows;
    }

    if (const auto w = request_timeout_warning(longest_output(config_, jsonl_rows.get()),
                                               config_.request_timeout)) {
        std::fprintf(stderr, "tokstress: warning: %s\n", w->c_str());
    }

    const auto addresses = std::make_shared<net::AddressBook>(endpoint);
    if (!addresses->resolve(config_.connect_timeout)) {
        throw StartupError("cannot resolve host '" + endpoint.host +
                           "' (failed, or took longer than --connect-timeout)");
    }

    // Declared before the workers, so it outlives them and writes everything they submitted.
    std::unique_ptr<StreamDumper> dumper;
    if (!config_.dump_stream.empty()) {
        try {
            dumper = std::make_unique<StreamDumper>(config_.dump_stream);
        } catch (const std::filesystem::filesystem_error& e) {
            throw StartupError("--dump-stream: cannot create " + config_.dump_stream + ": " +
                               e.code().message());
        }
    }

    std::atomic<std::uint64_t> next_seq{0};
    RunControl control(config_.abort_after, prompt_limit_);
    const WorkerSharedState shared{&config_, backend_.get(), &next_seq, &control, dumper.get()};

    const auto share = [num_workers](unsigned total, unsigned worker) {
        return total / num_workers + (worker < total % num_workers ? 1 : 0);
    };

    const unsigned connect_concurrency =
        resolve_connect_concurrency(config_.connect_concurrency, num_workers);
    std::vector<stats::LiveCounters> live_counters(num_workers);
    std::vector<std::unique_ptr<Worker>> workers;
    workers.reserve(num_workers);
    for (unsigned i = 0; i < num_workers; ++i) {
        workers.push_back(std::make_unique<Worker>(
            static_cast<std::uint16_t>(i), shared,
            workload_ ? workload_(i) : make_workload(config_, jsonl_rows, i),
            make_arrival(config_, i, num_workers), endpoint, 256, live_counters[i],
            share(config_.concurrency, i), share(config_.max_connections, i),
            net::ConnectLimiter::share(connect_concurrency, i, num_workers), addresses));
    }

    for (const auto& worker : workers) {
        worker->start_preparing();
    }
    for (const auto& worker : workers) {
        worker->wait_prepared();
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
    control.start(t0, t0 + config_.warmup + config_.duration);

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
    std::vector<stats::PrepareWaits> prepare_waits;
    for (const auto& worker : workers) {
        const auto& recorder = worker->recorder();
        for (const auto& rec : recorder.records()) {
            all_records.push_back(rec);
        }
        merged_itl.merge_from(recorder.itl_histogram());
        merged_schedule_delay.merge_from(recorder.schedule_delay_histogram());
        prepare_waits.push_back(recorder.prepare_waits());
    }

    // Aggregator excludes warm-up records itself, so `all_records` (used as-is below for the
    // raw/csv reporters too, which document warm-up rows rather than omitting them) is also the
    // right input here.
    // An aborted run measured for less than `duration`, and its rates must say so.
    Duration window = config_.duration;
    if (control.aborted()) {
        window = std::clamp<Duration>(control.abort_time() - (t0 + config_.warmup),
                                      Duration::zero(), config_.duration);
    }
    stats::RunSummary summary = stats::Aggregator::aggregate(
        all_records, merged_itl, merged_schedule_delay, config_.slo, window);
    stats::Aggregator::add_prepare_waits(summary, prepare_waits, window);
    summary.window_start = t0 + config_.warmup;
    summary.window = window;
    summary.tokstress_version = TOKSTRESS_VERSION;
    summary.platform = report::kPlatformName;
    summary.precise_timers = config_.precise_timers;
    // The seed is set by resolve_seed() before a run starts.
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access)
    summary.seed = *config_.seed;
    summary.seed_random = config_.seed_random;
    summary.shared_prefix = config_.prefix_groups > 0;
    if (control.aborted()) {
        summary.abort_reason = control.abort_reason();
    }
    for (const auto& worker : workers) {
        if (const auto& location = worker->recorder().redirect_location()) {
            summary.redirect_location = location;
            break;
        }
    }
    reporter.on_finish(summary, all_records);
    return summary;
}

}  // namespace tokstress::engine
