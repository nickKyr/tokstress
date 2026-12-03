#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "tokstress/time.hpp"

namespace tokstress {

enum class LoadMode { ClosedLoop, Poisson, ConstantRate };
enum class BackendKind { OpenAiChat, OpenAiCompletions };
enum class WorkloadKind { Synthetic, JsonlReplay };
enum class LengthDistKind { Fixed, Uniform, Normal };
enum class TokensFrom { UsageWithFallback, UsageStrict };

/// A length distribution for synthetic input/output token counts (see docs/design.md 2.2).
struct LengthDistribution {
    LengthDistKind kind = LengthDistKind::Fixed;
    double mean = 128.0;  ///< also the fixed value when kind == Fixed, or the low bound mid-point
    double spread = 0.0;  ///< uniform: half-width; normal: std-dev; fixed: unused
    std::uint32_t min_tokens = 1;
    std::uint32_t max_tokens = 4096;
};

/// SLO thresholds; a request must meet every configured one to count toward goodput.
struct Slo {
    std::optional<Duration> ttft;
    std::optional<Duration> tpot;
    std::optional<Duration> e2e;

    [[nodiscard]] bool any() const noexcept { return ttft || tpot || e2e; }
};

struct RunConfig {
    std::string url = "http://localhost:8000/v1";
    std::string model;
    std::string api_key;  ///< populated from env, never from a flag; redacted in all output
    BackendKind backend = BackendKind::OpenAiChat;

    LoadMode mode = LoadMode::ClosedLoop;
    unsigned concurrency = 32;  ///< closed-loop in-flight target
    double rate_per_s = 0.0;    ///< poisson / constant-rate target

    Duration duration = std::chrono::seconds(30);
    Duration warmup = std::chrono::seconds(0);
    Duration drain_timeout = std::chrono::seconds(30);
    Duration connect_timeout = std::chrono::seconds(10);
    Duration first_byte_timeout = std::chrono::seconds(30);
    Duration ttft_timeout = std::chrono::seconds(30);
    Duration request_timeout = std::chrono::seconds(120);

    unsigned workers = 0;  ///< 0 == min(hardware_concurrency, 8), resolved by the engine
    std::uint64_t seed = 42;
    bool prewarm_connections = true;
    unsigned max_connections = 0;  ///< over all workers; 0 == unlimited
    bool pin_threads = false;      ///< pin workers to CPUs (Linux only)
    bool precise_timers = false;   ///< open loop: poll before each scheduled send (costs CPU)
    /// Abort the run at this many errors in a row; 0 == never, unset == automatic (see
    /// `effective_max_consecutive_errors`).
    std::optional<std::uint64_t> max_consecutive_errors;

    WorkloadKind workload = WorkloadKind::Synthetic;
    LengthDistribution input_len;
    LengthDistribution output_len;
    std::string dataset_path;         ///< JSONL path, when workload == JsonlReplay
    std::uint32_t prefix_groups = 0;  ///< 0 == disabled
    std::uint32_t prefix_tokens = 512;

    Slo slo;
    TokensFrom tokens_from = TokensFrom::UsageWithFallback;

    std::string output_dir = "results";
    bool progress = true;  ///< live terminal progress; auto-disabled when stdout is not a TTY
};

/// Parses a duration like "30s", "500ms", "2m", "1h"; bare integers are seconds.
[[nodiscard]] std::optional<Duration> parse_duration(std::string_view text);

/// Loads a YAML run configuration file into `cfg`, overwriting only the keys present in the
/// file. Returns an error message on failure (bad path, bad YAML, unknown key), empty on success.
[[nodiscard]] std::optional<std::string> load_yaml_config(const std::string& path, RunConfig& cfg);

/// Reads the API key from $TOKSTRESS_API_KEY, falling back to $OPENAI_API_KEY. Empty if neither
/// is set - that is not itself a validation error (some mock/local servers need no key).
[[nodiscard]] std::string read_api_key_from_env();

/// The configured limit or, if unset, 100 - raised to twice the concurrency in closed loop, so that
/// a single burst of refused connections at high concurrency cannot abort a healthy run.
[[nodiscard]] std::uint64_t effective_max_consecutive_errors(const RunConfig& cfg);

/// Returns every problem found with `cfg` (empty == valid). Collects all problems instead of
/// stopping at the first, so the CLI can report everything in one pass.
[[nodiscard]] std::vector<std::string> validate(const RunConfig& cfg);

/// Redacts the API key for logs/CLI diagnostics: keeps first/last 2 chars, masks the rest.
[[nodiscard]] std::string redact_api_key(const std::string& key);

}  // namespace tokstress
