#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tokstress/backend/backend_adapter.hpp"
#include "tokstress/config.hpp"
#include "tokstress/engine/prompt_limit.hpp"
#include "tokstress/report/reporter.hpp"
#include "tokstress/stats/summary.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::engine {

/// The run never started: an invalid `extra_body`, the host could not be resolved, or pre-warm
/// could not open a single connection.
class StartupError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// A warning if `max_connections` (0 == unlimited) does not split evenly over `workers`, nullopt
/// otherwise. Each worker owns its share, so an uneven split means uneven capacity.
[[nodiscard]] std::optional<std::string> connection_split_warning(unsigned max_connections,
                                                                  unsigned workers);

/// `--connect-concurrency`, or its default: 8, but at least one per worker.
[[nodiscard]] unsigned resolve_connect_concurrency(std::optional<unsigned> configured,
                                                   unsigned workers);

/// A warning if the user set `configured` below the worker count, nullopt otherwise.
[[nodiscard]] std::optional<std::string> connect_concurrency_warning(
    std::optional<unsigned> configured, unsigned workers);

/// The longest output `config` can ask for; `rows` are the JSONL rows, if any.
[[nodiscard]] std::uint32_t longest_output(const RunConfig& config,
                                           const std::vector<workload::GeneratedRequest>* rows);

/// A warning if `max_tokens` at 10 tokens/s would exceed `request_timeout` (0 == no limit).
[[nodiscard]] std::optional<std::string> request_timeout_warning(std::uint32_t max_tokens,
                                                                 Duration request_timeout);

/// The worker threads asked for: `--workers`, or min(hardware threads, 8).
[[nodiscard]] unsigned requested_worker_count(const RunConfig& config);
/// The worker threads that run: `requested_worker_count()`, at most `--max-connections` (each
/// worker needs a connection of its own).
[[nodiscard]] unsigned resolve_worker_count(const RunConfig& config);

/// Orchestrates one run: resolves the worker count, builds each worker's `WorkloadSource` and
/// `ArrivalProcess`, runs them on their own threads, ticks the progress reporter, then merges
/// results and reports them. Assumes `config` has already passed
/// `tokstress::validate()`.
class Engine {
public:
    /// Makes worker `worker_id`'s workload, in place of the one `config` describes.
    using WorkloadFactory =
        std::function<std::unique_ptr<workload::WorkloadSource>(unsigned worker_id)>;

    explicit Engine(RunConfig config);
    /// For tests: every worker's workload comes from `workload` (an empty one means the config's).
    Engine(RunConfig config, WorkloadFactory workload);

    /// The limit on the prompts of the requests in flight (`make_prompt_limit()`); none if not set.
    void set_prompt_limit(PromptLimit limit) { prompt_limit_ = std::move(limit); }

    /// The `--dataset` rows, already loaded; if not set, `run()` loads them itself.
    void set_dataset(std::shared_ptr<const std::vector<workload::GeneratedRequest>> rows) {
        dataset_ = std::move(rows);
    }

    /// Throws `StartupError` if the host cannot be resolved, or if pre-warm is enabled and opens no
    /// connection on any worker. A run cut short by `abort_after` or by the prompt limit still
    /// returns (and reports) its partial results, with `RunSummary::abort_reason` set.
    [[nodiscard]] stats::RunSummary run(report::Reporter& reporter);

private:
    RunConfig config_;
    WorkloadFactory workload_;  ///< empty: the workload `config_` describes
    PromptLimit prompt_limit_;
    std::shared_ptr<const std::vector<workload::GeneratedRequest>> dataset_;
    std::unique_ptr<backend::BackendAdapter> backend_;
};

}  // namespace tokstress::engine
