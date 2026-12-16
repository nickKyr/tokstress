#include "tokstress/cli.hpp"

#include <fmt/format.h>

#include <CLI/CLI.hpp>
#include <algorithm>
#include <array>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tokstress/diagnostics.hpp"

namespace tokstress {

namespace {

constexpr const char* kDescription =
    "tokstress: a streaming load tester for OpenAI-compatible LLM inference servers";

/// CLI11's TOML reader with clear errors for what a tokstress config file must not contain: the
/// API key, tables, and keys that are not flag names (CLI11 itself says only "INI was not able to
/// parse <key>").
class ConfigFile final : public CLI::ConfigTOML {
public:
    explicit ConfigFile(const CLI::App& app) : app_(app) {}

    std::vector<CLI::ConfigItem> from_config(std::istream& input) const override {
        auto parsed = CLI::ConfigTOML::from_config(input);
        for (const auto& item : parsed) {
            if (!item.parents.empty()) {
                throw CLI::ConfigError("config file: tables such as [" + item.parents.front() +
                                       "] are not supported; the keys are the flag names, e.g. "
                                       "slo-ttft = \"500ms\"");
            }
            if (item.name == "api-key" || item.name == "api_key") {
                throw CLI::ConfigError(
                    "config file: the API key is not accepted in a file; set $TOKSTRESS_API_KEY "
                    "or $OPENAI_API_KEY instead");
            }
            if (!is_setting(item.name)) {
                std::string dashed = item.name;
                std::replace(dashed.begin(), dashed.end(), '_', '-');
                throw CLI::ConfigError("config file: unknown key '" + item.name + "'" +
                                       (dashed != item.name && is_setting(dashed)
                                            ? ", did you mean '" + dashed + "'?"
                                            : ""));
            }
        }
        return parsed;
    }

private:
    [[nodiscard]] bool is_setting(const std::string& key) const {
        const CLI::Option* option = app_.get_option_no_throw("--" + key);
        return option != nullptr && option->get_configurable();
    }

    const CLI::App& app_;
};

template <typename Enum>
using Choices = std::vector<std::pair<std::string, Enum>>;

/// An option that takes one of `choices`' names. The first name of each value is its canonical
/// one, listed in --help and written to config files; later ones are accepted aliases.
template <typename Enum>
CLI::Option* add_choice(CLI::App& app, const std::string& flag, Enum& field,
                        const Choices<Enum>& choices, const std::string& description) {
    std::vector<Enum> listed;
    std::string names;
    std::string current;
    for (const auto& [name, value] : choices) {
        if (std::find(listed.begin(), listed.end(), value) == listed.end()) {
            listed.push_back(value);
            names += (names.empty() ? "" : "|") + name;
            if (value == field) {
                current = name;
            }
        }
    }
    return app
        .add_option_function<std::string>(
            flag,
            // Throws on purpose: CLI11 catches it and reports a usage error.
            // NOLINTNEXTLINE(bugprone-exception-escape)
            [&field, choices, flag, names](const std::string& text) {
                for (const auto& [name, value] : choices) {
                    if (name == text) {
                        field = value;
                        return;
                    }
                }
                throw CLI::ValidationError(flag, "'" + text + "' is not one of " + names);
            },
            description + " (" + names + ")")
        ->type_name("NAME")
        ->default_str(current);
}

[[nodiscard]] Duration duration_or_throw(const std::string& flag, const std::string& text) {
    const auto parsed = parse_duration(text);
    if (!parsed) {
        throw CLI::ValidationError(flag,
                                   "'" + text + "' is not a duration such as 500ms, 30s or 2m");
    }
    return *parsed;
}

CLI::Option* add_duration(CLI::App& app, const std::string& flag, Duration& field,
                          const std::string& description) {
    return app
        .add_option_function<std::string>(
            flag,
            // Throws on purpose: CLI11 catches it and reports a usage error.
            // NOLINTNEXTLINE(bugprone-exception-escape)
            [&field, flag](const std::string& text) { field = duration_or_throw(flag, text); },
            description)
        ->type_name("DUR")
        ->default_str(format_duration(field));
}

/// Unset unless given; `""` (how a written config file shows an unset one) leaves it unset.
CLI::Option* add_optional_duration(CLI::App& app, const std::string& flag,
                                   std::optional<Duration>& field, const std::string& description) {
    return app
        .add_option_function<std::string>(
            flag,
            // Throws on purpose: CLI11 catches it and reports a usage error.
            // NOLINTNEXTLINE(bugprone-exception-escape)
            [&field, flag](const std::string& text) {
                if (text.empty()) {
                    field.reset();
                } else {
                    field = duration_or_throw(flag, text);
                }
            },
            description)
        ->type_name("DUR")
        ->default_str(field ? format_duration(*field) : "");
}

/// A boolean flag. CLI11 does not capture a flag's default, and would write one that is not given
/// as false in a config file.
CLI::Option* add_switch(CLI::App& app, const std::string& names, bool& field,
                        const std::string& description) {
    return app.add_flag(names, field, description)->default_str(field ? "true" : "false");
}

/// A floating-point setting. CLI11 would write it to a config file with 6 significant digits
/// (`1234567` as `1.23457e+06`, `1/3` as `0.333333`), so the file would not repeat the run; this
/// writes the shortest form that reads back to exactly the same value.
CLI::Option* add_real(CLI::App& app, const std::string& flag, double& field,
                      const std::string& description) {
    return app.add_option(flag, field, description)->default_str(fmt::format("{}", field));
}

/// An optional number. CLI11 does not capture an optional's value as the default, which a config
/// file is written from.
template <typename Number>
CLI::Option* add_optional(CLI::App& app, const std::string& flag, std::optional<Number>& field,
                          const std::string& description) {
    return app.add_option(flag, field, description)
        ->default_str(field ? std::to_string(*field) : "");
}

void add_length_options(CLI::App& app, const std::string& prefix, LengthDistribution& dist,
                        const std::string& note) {
    add_choice<LengthDistKind>(app, "--" + prefix + "-dist", dist.kind,
                               {{"fixed", LengthDistKind::Fixed},
                                {"uniform", LengthDistKind::Uniform},
                                {"normal", LengthDistKind::Normal}},
                               prefix + " length distribution");
    add_real(app, "--" + prefix + "-mean", dist.mean,
             prefix + " length mean in tokens; the fixed length for fixed" + note);
    add_real(app, "--" + prefix + "-spread", dist.spread,
             prefix + " length spread: half-width for uniform, standard deviation for normal");
    app.add_option("--" + prefix + "-min", dist.min_tokens, "shortest " + prefix + ", in tokens");
    app.add_option("--" + prefix + "-max", dist.max_tokens,
                   "longest " + prefix +
                       ", in tokens; if not given, raised to fit the mean and "
                       "spread");
}

/// Every setting, in groups as in the README's CLI reference.
void add_settings(CLI::App& app, RunConfig& cfg) {
    // Captured now, before parsing: the defaults in --help and in written config files.
    app.option_defaults()->always_capture_default();
    const std::string approximate =
        " (approximate: prompts are sized at 4 characters per token, see \"input mean\" in the "
        "summary)";

    app.option_defaults()->group("Server");
    app.add_option("--url", cfg.url, "endpoint base URL, e.g. http://localhost:8000/v1");
    app.add_option("--model", cfg.model, "model name sent in each request (required)");
    add_choice<BackendKind>(app, "--backend", cfg.backend,
                            {{"openai_chat", BackendKind::OpenAiChat},
                             {"openai_completions", BackendKind::OpenAiCompletions},
                             {"openai-chat", BackendKind::OpenAiChat},
                             {"openai-completions", BackendKind::OpenAiCompletions}},
                            "backend API shape");
    app.add_option("--extra-body", cfg.extra_body,
                   "JSON object whose fields are added to every request body, e.g. "
                   "'{\"chat_template_kwargs\":{\"enable_thinking\":false}}'; must not set "
                   "model, messages, prompt, stream, stream_options or max_tokens")
        ->type_name("JSON");
    app.add_option("--dump-stream", cfg.dump_stream,
                   "write the raw response bytes (status line, headers, body) of each request to "
                   "DIR/<seq>.http, for diagnosing servers")
        ->type_name("DIR");

    app.option_defaults()->group("Load");
    add_choice<LoadMode>(app, "--mode", cfg.mode,
                         {{"closed_loop", LoadMode::ClosedLoop},
                          {"poisson", LoadMode::Poisson},
                          {"constant_rate", LoadMode::ConstantRate},
                          {"closed-loop", LoadMode::ClosedLoop},
                          {"closed", LoadMode::ClosedLoop},
                          {"constant-rate", LoadMode::ConstantRate},
                          {"constant", LoadMode::ConstantRate}},
                         "load mode");
    app.add_option("--concurrency", cfg.concurrency, "closed loop: requests kept in flight");
    add_real(app, "--rate", cfg.rate_per_s, "poisson and constant_rate: target requests/second");
    add_duration(app, "--duration", cfg.duration, "measurement duration, e.g. 30s");
    add_duration(app, "--warmup", cfg.warmup, "warm-up before it, excluded from the statistics");
    add_switch(app, "--precise-timers", cfg.precise_timers,
               "open loop: poll for the last 2 ms before each scheduled send instead of relying "
               "on OS timers (~1 ms late on macOS); costs up to one core per worker");
    app.add_option("--workers", cfg.workers, "worker threads (0 = min(hardware_concurrency, 8))");
    app.add_option("--max-connections", cfg.max_connections,
                   "open connections over all workers; further requests queue, still timed from "
                   "their planned send (0 = unlimited)");
    add_optional(app, "--connect-concurrency", cfg.connect_concurrency,
                 "connects running at once over all workers, at least 1 per worker (default "
                 "max(8, workers))");
    add_duration(app, "--max-idle", cfg.max_idle,
                 "close connections idle for longer instead of reusing them, before the server "
                 "does (0 = no limit)");
    add_switch(app, "--pin-threads", cfg.pin_threads,
               "pin each worker thread to a CPU (Linux; a warning and no effect elsewhere)");
    add_optional(app, "--seed", cfg.seed,
                 "PRNG seed (default: random per run); the same seed sends the same prompts, "
                 "which the server may still have cached");

    app.option_defaults()->group("Sweep");
    app.add_option("--sweep", cfg.sweep.levels,
                   "one run per load level, low to high, stopping at the knee: --concurrency in "
                   "closed loop, --rate in open loop; a list (1,4,16) or a range (1:1024:x2 "
                   "doubles, 2:10:+2 adds)")
        ->type_name("LEVELS");
    add_real(app, "--sweep-min-goodput", cfg.sweep.min_goodput,
             "with an SLO: a level passes if its goodput is at least this (0-1)");
    add_real(app, "--sweep-plateau", cfg.sweep.plateau,
             "without an SLO: a level passes if it raises output tok/s by at least this "
             "share over the previous one (0 = off: every level runs, no knee)");

    app.option_defaults()->group("Workload");
    add_choice<WorkloadKind>(
        app, "--workload", cfg.workload,
        {{"synthetic", WorkloadKind::Synthetic}, {"jsonl", WorkloadKind::JsonlReplay}},
        "workload source");
    app.add_option("--dataset", cfg.dataset_path, "JSONL dataset, for --workload jsonl")
        ->type_name("PATH");
    add_length_options(app, "input", cfg.input_len, approximate);
    add_length_options(app, "output", cfg.output_len, "");
    app.add_option("--prefix-groups", cfg.prefix_groups,
                   "number of shared-prefix groups (0 = disabled)");
    app.add_option("--prefix-tokens", cfg.prefix_tokens,
                   "shared system-prompt length, in tokens" + approximate);

    app.option_defaults()->group("SLOs and output");
    add_optional_duration(app, "--slo-ttft", cfg.slo.ttft, "TTFT SLO threshold, e.g. 500ms");
    add_optional_duration(app, "--slo-tpot", cfg.slo.tpot, "TPOT SLO threshold, e.g. 50ms");
    add_optional_duration(app, "--slo-e2e", cfg.slo.e2e, "end-to-end SLO threshold");
    add_choice<TokensFrom>(
        app, "--tokens-from", cfg.tokens_from,
        {{"usage", TokensFrom::UsageWithFallback}, {"usage_strict", TokensFrom::UsageStrict}},
        "usage: count deltas if the server omits `usage`; usage_strict: "
        "classify that as an error");
    app.add_option("--output-dir", cfg.output_dir,
                   "directory for the results: summary.json, raw.jsonl, report.csv, config.toml "
                   "and report.html")
        ->type_name("DIR");
    add_switch(app, "--progress,!--no-progress", cfg.progress,
               "live terminal progress line (off anyway when stdout is not a terminal)");
    add_switch(app, "--html,!--no-html", cfg.html,
               "write report.html, a self-contained page of the results, next to summary.json "
               "(and for a sweep, its own page and one per level)");

    app.option_defaults()->group("Timeouts and failure handling (0 = no limit)");
    add_duration(app, "--abort-after", cfg.abort_after,
                 "abort when no token and no success arrived for this long and at least 3 "
                 "requests failed since then");
    add_switch(app, "--prewarm,!--no-prewarm", cfg.prewarm_connections,
               "open connections before the run starts, and fail it if none can be opened");
    add_duration(app, "--connect-timeout", cfg.connect_timeout,
                 "DNS lookup at startup, and each TCP connect with TLS handshake");
    add_duration(app, "--first-byte-timeout", cfg.first_byte_timeout,
                 "max time until the first response byte, i.e. the headers");
    add_duration(app, "--ttft-timeout", cfg.ttft_timeout,
                 "max time until the first content token, measured exactly like the TTFT "
                 "metric: reasoning counts, role-only deltas do not");
    add_duration(app, "--request-timeout", cfg.request_timeout,
                 "max time for the whole response, from sending the request");
    add_duration(app, "--drain-timeout", cfg.drain_timeout,
                 "max time to wait for in-flight requests after the duration elapses");
}

}  // namespace

std::variant<CommandLine, CommandLineExit> parse_command_line(int argc, const char* const* argv) {
    CommandLine result;
    CLI::App app{kDescription, "tokstress"};
    app.failure_message(
        [](const CLI::App*, const CLI::Error& e) { return usage_error_message(e.what()); });
    app.set_version_flag("--version", std::string("tokstress ") + TOKSTRESS_VERSION)
        ->configurable(false);
    app.get_help_ptr()->configurable(false);
    app.set_config("--config", "",
                   "TOML-style file of settings, keys named as the flags: concurrency = 64; flags "
                   "given here win over it")
        ->type_name("FILE");
    app.config_formatter(std::make_shared<ConfigFile>(app));
    app.allow_config_extras(CLI::config_extras_mode::error);
    app.add_option("--write-config", result.write_config,
                   "write the settings, from the flags, the --config file and the defaults, to "
                   "FILE as a config file, and exit without running")
        ->type_name("FILE")
        ->configurable(false);

    add_settings(app, result.config);

    try {
        app.parse(argc, argv);
    } catch (const CLI::ParseError& e) {
        std::ostringstream out;
        const bool success = app.exit(e, out, out) == 0;  // --help, --version
        return CommandLineExit{success ? exit_code::kSuccess : exit_code::kUsage, out.str()};
    }
    // A config-file key counts as given too: CLI11 adds its value to the option's results.
    const auto given = [&app](const char* flag) { return app.get_option(flag)->count() > 0; };
    result.given = {.input_max = given("--input-max"), .output_max = given("--output-max")};
    result.notes = fit_length_bounds(result.config, result.given);
    return result;
}

std::variant<RunConfig, std::string> read_config_file(const std::string& path) {
    RunConfig config;
    CLI::App app{kDescription, "tokstress"};
    app.set_config("--config");
    app.config_formatter(std::make_shared<ConfigFile>(app));
    app.allow_config_extras(CLI::config_extras_mode::ignore);
    add_settings(app, config);
    const std::array<const char*, 3> argv{"tokstress", "--config", path.c_str()};
    try {
        app.parse(static_cast<int>(argv.size()), argv.data());
    } catch (const CLI::ParseError& e) {
        return std::string(e.what());
    }
    return config;
}

std::string config_file(const RunConfig& config) {
    // Options defined on a copy capture its values as their defaults, and with nothing parsed
    // CLI11 writes the defaults: the file is written from `config` alone.
    RunConfig copy = config;
    CLI::App app{kDescription, "tokstress"};
    add_settings(app, copy);
    return "# tokstress " + std::string(TOKSTRESS_VERSION) +
           " configuration: use with --config FILE. The API key is never in a file: set\n"
           "# $TOKSTRESS_API_KEY or $OPENAI_API_KEY. A key set to \"\" is unset.\n" +
           app.config_to_str(true, true);
}

std::string config_template(const RunConfig& config, LengthBoundsGiven given) {
    std::string text = config_file(config);
    const auto comment_out = [&text](const std::string& name, std::uint32_t value) {
        const std::string line = "\n" + name + "-max=" + std::to_string(value) + "\n";
        const auto at = text.find(line);
        if (at == std::string::npos) {
            throw std::logic_error("config_file() wrote no " + name + "-max line");
        }
        text.replace(at, line.size(),
                     "\n# " + name + "-max=" + std::to_string(value) +
                         " (leave out: raised to fit " + name + "-mean/spread; set: a hard cap)\n");
    };
    if (!given.input_max) {
        comment_out("input", config.input_len.max_tokens);
    }
    if (!given.output_max) {
        comment_out("output", config.output_len.max_tokens);
    }
    return text;
}

}  // namespace tokstress
