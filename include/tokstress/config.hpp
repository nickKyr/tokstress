#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "tokstress/time.hpp"

namespace tokstress {

enum class LoadMode { ClosedLoop, Poisson, ConstantRate };
enum class BackendKind { OpenAiChat, OpenAiCompletions };
enum class WorkloadKind { Synthetic, JsonlReplay };
enum class LengthDistKind { Fixed, Uniform, Normal };
enum class TokensFrom { UsageWithFallback, UsageStrict };

/// The names the CLI and config files use for them.
[[nodiscard]] constexpr std::string_view to_string(LoadMode mode) noexcept {
    switch (mode) {
        case LoadMode::ClosedLoop:
            return "closed_loop";
        case LoadMode::Poisson:
            return "poisson";
        case LoadMode::ConstantRate:
            return "constant_rate";
    }
    return "unknown";
}

[[nodiscard]] constexpr std::string_view to_string(BackendKind backend) noexcept {
    switch (backend) {
        case BackendKind::OpenAiChat:
            return "openai_chat";
        case BackendKind::OpenAiCompletions:
            return "openai_completions";
    }
    return "unknown";
}

/// The route the backend appends to `--url`, e.g. "/chat/completions".
[[nodiscard]] constexpr std::string_view backend_route(BackendKind backend) noexcept {
    switch (backend) {
        case BackendKind::OpenAiChat:
            return "/chat/completions";
        case BackendKind::OpenAiCompletions:
            return "/completions";
    }
    return "";
}

/// A length distribution for synthetic input/output token counts.
struct LengthDistribution {
    LengthDistKind kind = LengthDistKind::Fixed;
    double mean = 128.0;  ///< also the fixed value when kind == Fixed, or the low bound mid-point
    double spread = 0.0;  ///< uniform: half-width; normal: std-dev; fixed: unused
    std::uint32_t min_tokens = 1;
    std::uint32_t max_tokens = 4096;

    bool operator==(const LengthDistribution&) const = default;
};

/// SLO thresholds; a request must meet every configured one to count toward goodput.
struct Slo {
    std::optional<Duration> ttft;
    std::optional<Duration> tpot;
    std::optional<Duration> e2e;

    [[nodiscard]] bool any() const noexcept { return ttft || tpot || e2e; }

    bool operator==(const Slo&) const = default;
};

/// `--sweep`: one run per load level, from low to high, to find the knee (`engine::SweepRunner`).
struct SweepSettings {
    /// The levels as given: a list ("1,4,16") or a range ("1:1024:x2", "2:10:+2"); empty == a
    /// single run. Kept as text so a written config file shows what the user wrote.
    std::string levels;
    /// With an SLO: a step passes if its goodput is at least this (0-1).
    double min_goodput = 0.9;
    /// Without one: a step passes if its output tok/s is at least (1 + this) times the previous
    /// step's; 0 == off (every level runs, no knee).
    double plateau = 0.05;

    [[nodiscard]] bool enabled() const noexcept { return !levels.empty(); }

    bool operator==(const SweepSettings&) const = default;
};

/// The most levels one sweep may have.
inline constexpr std::size_t kMaxSweepLevels = 100;

struct RunConfig {
    std::string url = "http://localhost:8000/v1";
    std::string model;
    /// JSON object whose members are added to every request body (`--extra-body`); empty == none.
    /// `validate()` checks it. In a config file it is a JSON string: `extra-body = '{"a":1}'`.
    std::string extra_body;
    /// `--dump-stream`: write each response's raw bytes to `<dir>/<seq>.http`; empty == off.
    std::string dump_stream;
    std::string api_key;  ///< populated from env, never from a flag; redacted in all output
    BackendKind backend = BackendKind::OpenAiChat;

    LoadMode mode = LoadMode::ClosedLoop;
    unsigned concurrency = 32;  ///< closed-loop in-flight target
    double rate_per_s = 0.0;    ///< poisson / constant-rate target

    Duration duration = std::chrono::seconds(30);
    Duration warmup = std::chrono::seconds(0);
    // 0 means "no limit" for every timeout, max_idle and abort_after.
    Duration drain_timeout = std::chrono::seconds(30);
    Duration connect_timeout = std::chrono::seconds(10);
    Duration first_byte_timeout = std::chrono::seconds(30);
    Duration ttft_timeout = std::chrono::seconds(30);
    Duration request_timeout = std::chrono::seconds(600);

    unsigned workers = 0;  ///< 0 == min(hardware_concurrency, 8), resolved by the engine
    /// Unset == a random seed per run (`resolve_seed()`), so a rerun does not replay the previous
    /// run's prompts from the server's prompt cache.
    std::optional<std::uint64_t> seed;
    bool seed_random = false;  ///< set by `resolve_seed()` when it drew `seed`
    bool prewarm_connections = true;
    /// Pooled connections idle for longer are closed instead of reused.
    Duration max_idle = std::chrono::seconds(3);
    unsigned max_connections = 0;  ///< over all workers; 0 == unlimited
    /// Connects at once, over all workers (at least 1 each); unset == max(8, workers).
    std::optional<unsigned> connect_concurrency;
    bool pin_threads = false;     ///< pin workers to CPUs (Linux only)
    bool precise_timers = false;  ///< open loop: poll before each scheduled send (costs CPU)
    /// Abort when no token and no success arrived for this long and 3 requests failed since; 0 ==
    /// never.
    Duration abort_after = std::chrono::seconds(10);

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
    bool html = true;      ///< write report.html (`--no-html`: no)

    SweepSettings sweep;  ///< ignored by the engine: `SweepRunner` runs it once per level

    bool operator==(const RunConfig&) const = default;
};

/// Parses a duration like "30s", "500ms", "2m", "1h"; bare integers are seconds.
[[nodiscard]] std::optional<Duration> parse_duration(std::string_view text);

/// Writes a duration so that `parse_duration` reads it back exactly: "30s", "500ms", "0.25ms".
[[nodiscard]] std::string format_duration(Duration d);

/// The levels of a `--sweep` spec for `mode`, or why it cannot be used. A list ("1,4,16") must be
/// strictly increasing and > 0, and whole numbers in closed loop. A range "start:end:xF" multiplies
/// by F > 1, "start:end:+S" adds S > 0, from `start` up to at most `end`; in closed loop its values
/// are rounded to whole numbers and duplicates dropped, for rates to 9 decimals. At most
/// `kMaxSweepLevels` levels.
[[nodiscard]] std::variant<std::vector<double>, std::string> parse_sweep_levels(
    std::string_view spec, LoadMode mode);

/// A level as text, without trailing zeros: "16", "2.5", "0.1". For messages and directory names.
[[nodiscard]] std::string format_level(double level);

/// Reads the API key from $TOKSTRESS_API_KEY, falling back to $OPENAI_API_KEY. Empty if neither
/// is set - that is not itself a validation error (some mock/local servers need no key).
[[nodiscard]] std::string read_api_key_from_env();

/// Returns every problem found with `cfg` (empty == valid). Collects all problems instead of
/// stopping at the first, so the CLI can report everything in one pass.
[[nodiscard]] std::vector<std::string> validate(const RunConfig& cfg);

/// The longest length, in tokens, that any setting may ask for: input and output means, their upper
/// ends, min and max, and `--prefix-tokens`. About 16 times the largest context window of any model
/// today, so no real run is affected, while one prompt stays below 64 MiB of text; exact in
/// `double` and within `uint32_t`, so no comparison or cast loses or wraps anything.
inline constexpr std::uint32_t kMaxTokens = std::uint32_t{1} << 24U;

/// The longest length `dist` asks for, before its bounds: the mean (fixed), mean + spread
/// (uniform) or mean + 3 x spread (normal, so the cap cuts ~0.1 % of the samples), rounded up.
[[nodiscard]] double length_upper_end(const LengthDistribution& dist);

/// Which length maxima the user gave, by a flag or by a config-file key.
struct LengthBoundsGiven {
    bool input_max = false;
    bool output_max = false;
};

/// Raises each length max the user did not give to the distribution's `length_upper_end()` when
/// that is above it, so the lengths asked for are not cut at the default 4096. Returns one note
/// per raise, for the startup line ("--input-max raised from 4096 to 16384 to fit --input-mean").
/// A max that was given is left alone: `validate()` reports it if it is below the mean. A max is
/// raised no further than `kMaxTokens`: `validate()` reports a longer length as above the limit.
[[nodiscard]] std::vector<std::string> fit_length_bounds(RunConfig& cfg, LengthBoundsGiven given);

/// Why `json` cannot be `--extra-body`: not JSON, not an object, or it sets a field tokstress sets
/// itself. nullopt if it can.
[[nodiscard]] std::optional<std::string> extra_body_error(std::string_view json);

/// The members of the valid `--extra-body` object `json`, compact and without the braces
/// (`"a":1,"b":{}`), ready to append to a request body; empty for `{}`.
[[nodiscard]] std::string extra_body_members(std::string_view json);

/// Seeds below this are read back exactly by every JSON and TOML reader: a JavaScript number (and
/// jq's double) holds integers exactly up to 2^53, and TOML integers are signed 64-bit. tokstress
/// itself reads any 64-bit seed back exactly.
inline constexpr std::uint64_t kExactSeedLimit = std::uint64_t{1} << 53U;

/// Random seeds are drawn below this, so that a sweep's seeds (its seed plus the level index, at
/// most `kMaxSweepLevels` - 1) stay below `kExactSeedLimit` too.
inline constexpr std::uint64_t kRandomSeedLimit = kExactSeedLimit - kMaxSweepLevels;

/// A seed from `std::random_device`, uniform in [0, `kRandomSeedLimit`).
[[nodiscard]] std::uint64_t random_seed();

/// A warning for a `--seed` whose run uses a seed of `kExactSeedLimit` or more (a sweep: its seed
/// plus the last level's index), naming the tools that cannot read such a seed back exactly;
/// nullopt otherwise, and for random seeds.
[[nodiscard]] std::optional<std::string> seed_warning(const RunConfig& cfg);

/// Gives an unset `cfg.seed` a `random_seed()` and sets `cfg.seed_random`; leaves a set one alone.
void resolve_seed(RunConfig& cfg);

/// Redacts the API key for logs/CLI diagnostics: keeps first/last 2 chars, masks the rest.
[[nodiscard]] std::string redact_api_key(const std::string& key);

}  // namespace tokstress
