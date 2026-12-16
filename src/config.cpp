#include "tokstress/config.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <string_view>
#include <variant>
#include <vector>

#include "tokstress/net/http_request.hpp"

namespace tokstress {

namespace {

/// Body fields tokstress sets itself: an `--extra-body` must not override them.
constexpr std::array<std::string_view, 6> kOwnBodyFields = {
    "model", "messages", "prompt", "stream", "stream_options", "max_tokens"};

[[nodiscard]] std::string trim(std::string_view s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) {
        ++b;
    }
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) {
        --e;
    }
    return std::string(s.substr(b, e - b));
}

/// A finite number filling all of `text` (spaces around it aside), or nullopt.
[[nodiscard]] std::optional<double> parse_number(std::string_view text) {
    const std::string s = trim(text);
    if (s.empty()) {
        return std::nullopt;
    }
    char* end = nullptr;
    const double value = std::strtod(s.c_str(), &end);
    if (end != s.c_str() + s.size() || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

/// Splits `text` at every `separator`.
[[nodiscard]] std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    std::size_t begin = 0;
    for (;;) {
        const std::size_t at = text.find(separator, begin);
        parts.push_back(text.substr(begin, at == std::string_view::npos ? at : at - begin));
        if (at == std::string_view::npos) {
            return parts;
        }
        begin = at + 1;
    }
}

using LevelsOrError = std::variant<std::vector<double>, std::string>;

[[nodiscard]] LevelsOrError too_many_levels() {
    return "more than " + std::to_string(kMaxSweepLevels) + " levels";
}

/// "1,4,16": strictly increasing, > 0, whole numbers in closed loop.
[[nodiscard]] LevelsOrError parse_level_list(std::string_view spec, bool whole) {
    std::vector<double> levels;
    for (const auto part : split(spec, ',')) {
        const auto value = parse_number(part);
        if (!value) {
            return "'" + trim(part) + "' is not a number";
        }
        if (*value <= 0.0) {
            return "levels must be > 0, not " + trim(part);
        }
        if (whole && *value != std::floor(*value)) {
            return "closed-loop levels are concurrencies, so whole numbers: not " + trim(part);
        }
        if (!levels.empty() && *value <= levels.back()) {
            return "levels must increase: " + format_level(*value) + " after " +
                   format_level(levels.back());
        }
        levels.push_back(*value);
        if (levels.size() > kMaxSweepLevels) {
            return too_many_levels();
        }
    }
    return levels;
}

/// "start:end:xF" or "start:end:+S".
[[nodiscard]] LevelsOrError parse_level_range(std::string_view spec, bool whole) {
    const std::string_view usage =
        "a range is start:end:xFACTOR or start:end:+STEP, e.g. 1:1024:x2";
    const auto parts = split(spec, ':');
    if (parts.size() != 3) {
        return std::string(usage);
    }
    const auto start = parse_number(parts[0]);
    const auto end = parse_number(parts[1]);
    const std::string step_text = trim(parts[2]);
    if (!start || !end || step_text.size() < 2 || (step_text[0] != 'x' && step_text[0] != '+')) {
        return std::string(usage);
    }
    const bool multiply = step_text[0] == 'x';
    const auto step = parse_number(std::string_view(step_text).substr(1));
    if (!step) {
        return std::string(usage);
    }
    if (*start <= 0.0) {
        return "the range must start above 0";
    }
    if (whole && *start < 1.0) {
        return "closed-loop levels are concurrencies: the range must start at 1 or more";
    }
    if (*end < *start) {
        return "the range must end at or above its start";
    }
    if (multiply ? *step <= 1.0 : *step <= 0.0) {
        return multiply ? "the factor must be > 1" : "the step must be > 0";
    }
    // Every value from start to end, computed from the index rather than accumulated, so that
    // rounding errors do not add up. In closed loop many values can round to the same level;
    // the attempts are capped so that a factor like x1.0000001 ends with an error, not a hang.
    constexpr std::size_t kMaxAttempts = 100'000;
    const double limit = *end * (1.0 + 1e-9);
    std::vector<double> levels;
    for (std::size_t i = 0;; ++i) {
        if (i == kMaxAttempts) {
            return too_many_levels();
        }
        const auto n = static_cast<double>(i);
        double value = multiply ? *start * std::pow(*step, n) : *start + n * *step;
        if (value > limit) {
            break;
        }
        if (!std::isfinite(value)) {
            // Near the top of the double range, `limit` itself overflows: no level may be infinite.
            return std::string("the range reaches a level too large to be a number");
        }
        if (whole) {
            value = std::round(value);
        } else if (const double rounded = std::round(value * 1e9) / 1e9; std::isfinite(rounded)) {
            value = rounded;  // to 9 decimals, unless the multiplication itself overflows
        }
        if (!levels.empty() && value <= levels.back()) {
            continue;
        }
        levels.push_back(value);
        if (levels.size() > kMaxSweepLevels) {
            return too_many_levels();
        }
    }
    return levels;
}

}  // namespace

std::string format_level(double level) {
    std::array<char, 32> text{};
    std::snprintf(text.data(), text.size(), "%.10g", level);
    return text.data();
}

std::variant<std::vector<double>, std::string> parse_sweep_levels(std::string_view spec,
                                                                  LoadMode mode) {
    const std::string text = trim(spec);
    if (text.empty()) {
        return std::string("no levels");
    }
    const bool whole = mode == LoadMode::ClosedLoop;
    return text.find(':') != std::string::npos ? parse_level_range(text, whole)
                                               : parse_level_list(text, whole);
}

std::uint64_t random_seed() {
    // 53 random bits, drawn again in the rare case they reach the limit: uniform, unlike `%`.
    std::random_device device;
    std::uint64_t seed = 0;
    do {
        seed = ((std::uint64_t{device()} << 32U) ^ std::uint64_t{device()}) & (kExactSeedLimit - 1);
    } while (seed >= kRandomSeedLimit);
    return seed;
}

std::optional<std::string> seed_warning(const RunConfig& cfg) {
    if (!cfg.seed || cfg.seed_random) {
        return std::nullopt;
    }
    const std::uint64_t seed = *cfg.seed;
    std::uint64_t levels = 1;
    if (cfg.sweep.enabled()) {
        const auto parsed = parse_sweep_levels(cfg.sweep.levels, cfg.mode);
        if (const auto* list = std::get_if<std::vector<double>>(&parsed)) {
            levels = std::max<std::uint64_t>(1, list->size());
        }
    }
    // The highest seed used, without overflowing: seed + levels - 1 >= limit.
    if (seed < kExactSeedLimit && levels - 1 < kExactSeedLimit - seed) {
        return std::nullopt;
    }
    const std::string which =
        seed >= kExactSeedLimit
            ? fmt::format("--seed {} is", seed)
            : fmt::format("--seed {} gives the sweep's last level the seed {}, which is", seed,
                          seed + (levels - 1));
    return fmt::format(
        "{} 2^53 ({}) or more: tokstress reads it back exactly, but JavaScript (JSON.parse) and jq "
        "round it in summary.json and sweep.json{}. A seed below 2^53 avoids this.",
        which, kExactSeedLimit,
        seed + (levels - 1) >= (std::uint64_t{1} << 63U) || seed >= (std::uint64_t{1} << 63U)
            ? ", and config.toml with it is not valid TOML for strict parsers (TOML integers are "
              "signed 64-bit; Python's tomllib still reads it)"
            : "");
}

void resolve_seed(RunConfig& cfg) {
    if (!cfg.seed) {
        cfg.seed = random_seed();
        cfg.seed_random = true;
    }
}

std::optional<Duration> parse_duration(std::string_view text) {
    const std::string s = trim(text);
    if (s.empty()) {
        return std::nullopt;
    }
    std::size_t split = 0;
    while (split < s.size() &&
           (std::isdigit(static_cast<unsigned char>(s[split])) != 0 || s[split] == '.')) {
        ++split;
    }
    if (split == 0) {
        return std::nullopt;
    }
    double value = 0.0;
    try {
        value = std::stod(s.substr(0, split));
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (value < 0.0) {
        return std::nullopt;
    }
    std::string unit = trim(s.substr(split));
    for (auto& c : unit) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    double millis = 0.0;
    if (unit.empty() || unit == "s") {
        millis = value * 1000.0;
    } else if (unit == "ms") {
        millis = value;
    } else if (unit == "m") {
        millis = value * 60'000.0;
    } else if (unit == "h") {
        millis = value * 3'600'000.0;
    } else {
        return std::nullopt;
    }
    // Rounded, not truncated: "1.000001ms" is 1.0000009999... ms in binary, which truncation would
    // read as 1 ms, so a written config would not repeat the run.
    return std::chrono::round<Duration>(std::chrono::duration<double, std::milli>(millis));
}

std::string format_duration(Duration d) {
    using std::chrono::milliseconds;
    using std::chrono::seconds;
    if (d % seconds(1) == Duration::zero()) {
        return std::to_string(std::chrono::duration_cast<seconds>(d).count()) + "s";
    }
    const auto per_ms = Duration(milliseconds(1)).count();
    std::string text = std::to_string(d.count() / per_ms);
    if (const auto fraction = d.count() % per_ms; fraction != 0) {
        std::string digits = std::to_string(fraction);
        digits.insert(0, 6 - digits.size(), '0');  // nanoseconds: six digits after the point
        digits.erase(digits.find_last_not_of('0') + 1);
        text += "." + digits;
    }
    return text + "ms";
}

std::string read_api_key_from_env() {
    // Read once at startup, before any thread exists.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (const char* v = std::getenv("TOKSTRESS_API_KEY"); v != nullptr && *v != '\0') {
        return v;
    }
    // Read once at startup, before any thread exists.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (const char* v = std::getenv("OPENAI_API_KEY"); v != nullptr && *v != '\0') {
        return v;
    }
    return {};
}

std::string redact_api_key(const std::string& key) {
    if (key.empty()) {
        return "(none)";
    }
    if (key.size() <= 4) {
        return "****";
    }
    return key.substr(0, 2) + std::string(key.size() - 4, '*') + key.substr(key.size() - 2);
}

namespace {

/// A length for a message: whole numbers in full ("100000000", not "1e+08"), others as `{}`.
[[nodiscard]] std::string format_tokens(double tokens) {
    if (std::isfinite(tokens) && tokens == std::floor(tokens) && std::fabs(tokens) < 1e15) {
        return fmt::format("{:.0f}", tokens);
    }
    return fmt::format("{}", tokens);
}

}  // namespace

double length_upper_end(const LengthDistribution& dist) {
    const double spread = std::max(dist.spread, 0.0);
    double upper = dist.mean;
    if (dist.kind == LengthDistKind::Uniform) {
        upper += spread;
    } else if (dist.kind == LengthDistKind::Normal) {
        upper += 3.0 * spread;
    }
    return std::ceil(upper);
}

std::vector<std::string> fit_length_bounds(RunConfig& cfg, LengthBoundsGiven given) {
    std::vector<std::string> notes;
    const auto fit = [&notes](LengthDistribution& dist, bool max_given, const std::string& name) {
        const double upper = length_upper_end(dist);
        if (max_given || !(upper > static_cast<double>(dist.max_tokens))) {
            return;
        }
        const double cap = kMaxTokens;
        const auto raised = static_cast<std::uint32_t>(std::min(upper, cap));
        const bool spread_used = dist.kind != LengthDistKind::Fixed && dist.spread > 0.0;
        notes.push_back(fmt::format("--{0}-max raised from {1} to {2} to fit --{0}-mean{3}", name,
                                    dist.max_tokens, raised,
                                    spread_used ? "/--" + name + "-spread" : std::string()));
        dist.max_tokens = raised;
    };
    fit(cfg.input_len, given.input_max, "input");
    fit(cfg.output_len, given.output_max, "output");
    return notes;
}

std::vector<std::string> validate(const RunConfig& cfg) {
    std::vector<std::string> problems;

    if (cfg.url.empty()) {
        problems.emplace_back("--url must not be empty");
    } else if (!cfg.url.starts_with("http://") && !cfg.url.starts_with("https://")) {
        problems.emplace_back("--url must start with http:// or https://");
    } else {
        try {
            (void)net::parse_endpoint(cfg.url);
        } catch (const std::invalid_argument& e) {
            problems.emplace_back(std::string("--url: ") + e.what());
        }
    }
    if (cfg.model.empty()) {
        problems.emplace_back("--model must not be empty");
    }
    // With --sweep, each level sets --concurrency or --rate.
    if (!cfg.sweep.enabled() && cfg.mode == LoadMode::ClosedLoop && cfg.concurrency == 0) {
        problems.emplace_back("--concurrency must be > 0 in closed_loop mode");
    }
    if (!cfg.sweep.enabled() &&
        (cfg.mode == LoadMode::Poisson || cfg.mode == LoadMode::ConstantRate) &&
        (!std::isfinite(cfg.rate_per_s) || cfg.rate_per_s <= 0.0)) {  // isfinite: NaN fails
        problems.emplace_back(
            "--rate must be a finite number > 0 in poisson and constant_rate mode");
    }
    if (cfg.connect_concurrency == 0U) {
        problems.emplace_back("--connect-concurrency must be > 0");
    }
    if (cfg.duration <= Duration::zero()) {
        problems.emplace_back("--duration must be > 0");
    }
    if (cfg.warmup < Duration::zero()) {
        problems.emplace_back("--warmup must be >= 0");
    }
    if (cfg.workload == WorkloadKind::JsonlReplay) {
        if (cfg.dataset_path.empty()) {
            problems.emplace_back("--dataset is required with --workload jsonl");
        } else if (!std::filesystem::exists(cfg.dataset_path)) {
            problems.emplace_back("--dataset file does not exist: " + cfg.dataset_path);
        }
    }
    const std::array<std::pair<const char*, const LengthDistribution*>, 2> dists{
        {{"input", &cfg.input_len}, {"output", &cfg.output_len}}};
    for (const auto& [name, dist] : dists) {
        // The ceiling first, in the negated form so that NaN and infinity fail too.
        const double limit = kMaxTokens;
        bool mean_usable = false;
        if (!std::isfinite(dist->mean)) {
            problems.push_back(fmt::format("--{}-mean must be a finite number of tokens", name));
        } else if (!(dist->mean <= limit)) {
            problems.push_back(
                fmt::format("--{0}-mean ({1}) is above the {2}-token limit: lower --{0}-mean", name,
                            format_tokens(dist->mean), kMaxTokens));
        } else if (!std::isfinite(dist->spread)) {
            problems.push_back(fmt::format("--{}-spread must be a finite number of tokens", name));
        } else if (dist->spread < 0.0) {
            problems.push_back(fmt::format("--{0}-spread must be >= 0, not {1}", name,
                                           format_tokens(dist->spread)));
        } else if (const double upper = length_upper_end(*dist); !(upper <= limit)) {
            problems.push_back(fmt::format(
                "the upper end of --{0}-mean/--{0}-spread ({1} = {2}) is above the {3}-token "
                "limit: lower --{0}-spread or --{0}-mean",
                name, dist->kind == LengthDistKind::Normal ? "mean + 3 x spread" : "mean + spread",
                format_tokens(upper), kMaxTokens));
        } else {
            mean_usable = true;
        }
        for (const auto& [bound, value] :
             {std::pair{"min", dist->min_tokens}, std::pair{"max", dist->max_tokens}}) {
            if (value > kMaxTokens) {
                problems.push_back(
                    fmt::format("--{0}-{1} ({2}) is above the {3}-token limit: lower --{0}-{1}",
                                name, bound, value, kMaxTokens));
            }
        }
        if (dist->min_tokens == 0) {
            problems.emplace_back("--" + std::string(name) + "-min must be >= 1");
        }
        if (dist->min_tokens > dist->max_tokens) {
            problems.emplace_back("--" + std::string(name) + "-min must be <= --" + name + "-max");
        } else if (!mean_usable) {
            // Reported above; comparing it with the bounds would only repeat it.
        } else if (dist->mean > static_cast<double>(dist->max_tokens)) {
            // Only a max the user gave: fit_length_bounds() raised any other.
            problems.push_back(fmt::format(
                "--{0}-mean ({1}) is above --{0}-max ({2}): raise --{0}-max or lower --{0}-mean",
                name, dist->mean, dist->max_tokens));
        } else if (dist->mean < static_cast<double>(dist->min_tokens)) {
            problems.push_back(fmt::format(
                "--{0}-mean ({1}) is below --{0}-min ({2}): lower --{0}-min or raise --{0}-mean",
                name, dist->mean, dist->min_tokens));
        }
    }
    if (cfg.prefix_tokens > kMaxTokens) {
        problems.push_back(
            fmt::format("--prefix-tokens ({}) is above the {}-token limit: lower --prefix-tokens",
                        cfg.prefix_tokens, kMaxTokens));
    }
    if (cfg.prefix_groups > 0 && cfg.prefix_tokens == 0) {
        problems.emplace_back("--prefix-tokens must be > 0 with --prefix-groups");
    }
    if (cfg.output_dir.empty()) {
        problems.emplace_back("--output-dir must not be empty");
    }
    if (!cfg.extra_body.empty()) {
        if (auto error = extra_body_error(cfg.extra_body)) {
            problems.push_back("--extra-body: " + *error);
        }
    }
    if (cfg.sweep.enabled()) {
        const auto levels = parse_sweep_levels(cfg.sweep.levels, cfg.mode);
        if (const auto* error = std::get_if<std::string>(&levels)) {
            problems.push_back("--sweep: " + *error);
        }
    }
    // Negated on purpose, so that NaN fails too: De Morgan's form would let it through.
    // NOLINTNEXTLINE(readability-simplify-boolean-expr)
    if (!(cfg.sweep.min_goodput > 0.0 && cfg.sweep.min_goodput <= 1.0)) {
        problems.emplace_back("--sweep-min-goodput must be > 0 and <= 1");
    }
    if (!std::isfinite(cfg.sweep.plateau) || cfg.sweep.plateau < 0.0) {  // isfinite: NaN fails
        problems.emplace_back("--sweep-plateau must be a finite number >= 0");
    }
    return problems;
}

std::optional<std::string> extra_body_error(std::string_view json) {
    nlohmann::json parsed;
    try {
        parsed = nlohmann::json::parse(json);
    } catch (const nlohmann::json::parse_error& e) {
        // e.what() reads "[json.exception.parse_error.101] parse error at line 1, column 5: ..."
        const std::string what = e.what();
        const auto start = what.find("] ");
        return "not valid JSON (" + what.substr(start == std::string::npos ? 0 : start + 2) + ")";
    }
    if (!parsed.is_object()) {
        return std::string("must be a JSON object, like {\"chat_template_kwargs\":{...}}, not ") +
               parsed.type_name();
    }
    std::string own;
    for (const auto field : kOwnBodyFields) {
        if (parsed.contains(field)) {
            own += own.empty() ? "" : ", ";
            own += field;
        }
    }
    if (!own.empty()) {
        return "sets " + own +
               ", which tokstress sets itself (use --model, the workload options or "
               "--tokens-from instead)";
    }
    return std::nullopt;
}

std::string extra_body_members(std::string_view json) {
    std::string dumped = nlohmann::json::parse(json).dump();
    return dumped.substr(1, dumped.size() - 2);  // without the braces
}

}  // namespace tokstress
