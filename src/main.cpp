#include <CLI/CLI.hpp>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

#include "tokstress/config.hpp"
#include "tokstress/engine/engine.hpp"
#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"
#include "tokstress/report/multi_reporter.hpp"
#include "tokstress/report/progress_reporter.hpp"
#include "tokstress/report/stdout_table_reporter.hpp"

namespace {

/// Parses `--config <path>` ahead of everything else, by scanning argv directly, so a YAML
/// config can be loaded into `cfg` *before* CLI11 binds the rest of the flags onto it - that
/// ordering is what makes "YAML < CLI flags" precedence hold regardless of flag order on the
/// command line (docs/design.md 2.1).
[[nodiscard]] std::string extract_config_path(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            return argv[i + 1];
        }
        if (arg.rfind("--config=", 0) == 0) {
            return std::string(arg.substr(std::string_view("--config=").size()));
        }
    }
    return {};
}

/// Binds a duration-valued flag onto a `tokstress::Duration` field via `tokstress::parse_duration`,
/// so `--duration 30s` etc. report a clean CLI error instead of a silent default on bad input.
CLI::Option* add_duration_option(CLI::App& app, const std::string& name, tokstress::Duration& field,
                                 const std::string& description) {
    return app.add_option_function<std::string>(
        name,
        [&field, name](const std::string& text) {
            const auto parsed = tokstress::parse_duration(text);
            if (!parsed) {
                throw CLI::ValidationError(name, "invalid duration: '" + text + "'");
            }
            field = *parsed;
        },
        description);
}

void add_length_dist_options(CLI::App& app, const std::string& prefix,
                             tokstress::LengthDistribution& dist, const std::string& note = {}) {
    app.add_option_function<std::string>(
           "--" + prefix + "-dist",
           [&dist, prefix](const std::string& text) {
               if (text == "fixed") {
                   dist.kind = tokstress::LengthDistKind::Fixed;
               } else if (text == "uniform") {
                   dist.kind = tokstress::LengthDistKind::Uniform;
               } else if (text == "normal") {
                   dist.kind = tokstress::LengthDistKind::Normal;
               } else {
                   throw CLI::ValidationError("--" + prefix + "-dist",
                                              "must be fixed, uniform or normal");
               }
           },
           "length distribution shape for " + prefix + " tokens")
        ->default_val("fixed");
    app.add_option("--" + prefix + "-mean", dist.mean, prefix + " token length mean" + note);
    app.add_option("--" + prefix + "-spread", dist.spread,
                   prefix + " token length spread (uniform: half-width, normal: stddev)");
    app.add_option("--" + prefix + "-min", dist.min_tokens, "minimum " + prefix + " tokens");
    app.add_option("--" + prefix + "-max", dist.max_tokens, "maximum " + prefix + " tokens");
}

}  // namespace

int main(int argc, char** argv) {
    using namespace tokstress;

    RunConfig cfg;
    cfg.api_key = read_api_key_from_env();

    const std::string config_path = extract_config_path(argc, argv);
    if (!config_path.empty()) {
        if (const auto err = load_yaml_config(config_path, cfg)) {
            std::cerr << "error: " << *err << '\n';
            return 1;
        }
    }

    CLI::App app{"tokstress: a streaming load tester for OpenAI-compatible LLM inference servers"};
    app.set_version_flag("--version", std::string("tokstress 0.1.0"));

    std::string config_path_dummy;  // documented in --help; actually consumed above
    app.add_option("--config", config_path_dummy, "YAML run configuration file");

    app.add_option("--url", cfg.url, "endpoint base URL, e.g. http://localhost:8000/v1");
    app.add_option("--model", cfg.model, "model name sent in each request");
    app.add_option("--extra-body", cfg.extra_body,
                   "JSON object whose fields are added to every request body, e.g. "
                   "'{\"chat_template_kwargs\":{\"enable_thinking\":false}}'; must not set "
                   "model, messages, prompt, stream, stream_options or max_tokens");
    app.add_option("--dump-stream", cfg.dump_stream,
                   "write the raw response bytes (status line, headers, body) of each request to "
                   "DIR/<seq>.http, for diagnosing servers")
        ->type_name("DIR");
    app.add_option_function<std::string>(
        "--backend",
        [&cfg](const std::string& v) {
            if (v == "openai_chat" || v == "openai-chat") {
                cfg.backend = BackendKind::OpenAiChat;
            } else if (v == "openai_completions" || v == "openai-completions") {
                cfg.backend = BackendKind::OpenAiCompletions;
            } else {
                throw CLI::ValidationError("--backend",
                                           "must be openai_chat or openai_completions");
            }
        },
        "backend API shape (openai_chat|openai_completions)");
    app.add_option_function<std::string>(
        "--mode",
        [&cfg](const std::string& v) {
            if (v == "closed_loop" || v == "closed-loop" || v == "closed") {
                cfg.mode = LoadMode::ClosedLoop;
            } else if (v == "poisson") {
                cfg.mode = LoadMode::Poisson;
            } else if (v == "constant_rate" || v == "constant-rate" || v == "constant") {
                cfg.mode = LoadMode::ConstantRate;
            } else {
                throw CLI::ValidationError("--mode",
                                           "must be closed_loop, poisson or constant_rate");
            }
        },
        "load mode (closed_loop|poisson|constant_rate)");
    app.add_option("--concurrency", cfg.concurrency, "closed-loop: requests kept in flight");
    app.add_option("--rate", cfg.rate_per_s, "poisson/constant-rate: target requests/second");

    add_duration_option(app, "--duration", cfg.duration, "measurement duration, e.g. 30s");
    add_duration_option(app, "--warmup", cfg.warmup, "warm-up duration, excluded from stats");
    add_duration_option(
        app, "--drain-timeout", cfg.drain_timeout,
        "max time to wait for in-flight requests after duration elapses (default 30s, 0 = no "
        "limit)");
    add_duration_option(
        app, "--connect-timeout", cfg.connect_timeout,
        "DNS lookup at startup, and each TCP connect with TLS handshake (default 10s, 0 = no "
        "limit)");
    add_duration_option(
        app, "--first-byte-timeout", cfg.first_byte_timeout,
        "max time until the first response byte, i.e. the headers (default 30s, 0 = no "
        "limit)");
    add_duration_option(
        app, "--ttft-timeout", cfg.ttft_timeout,
        "max time until the first content token, measured exactly like the TTFT "
        "metric: reasoning counts, role-only deltas do not (default 30s, 0 = no limit)");
    add_duration_option(
        app, "--request-timeout", cfg.request_timeout,
        "max time for the whole response, from sending the request (default 600s, 0 = no limit)");

    app.add_option("--workers", cfg.workers, "worker threads (0 = min(hardware_concurrency, 8))");
    app.add_option(
        "--seed", cfg.seed,
        "PRNG seed (default: random per run); the same seed sends the same prompts, which "
        "the server may still have cached");
    app.add_flag("--no-prewarm{false}", cfg.prewarm_connections,
                 "disable opening connections before the run starts");
    app.add_flag(
        "--precise-timers", cfg.precise_timers,
        "open loop: poll for the last 2 ms before each scheduled send instead of relying on "
        "OS timers (~1 ms late on macOS); costs up to one core per worker, default off");
    app.add_option("--max-connections", cfg.max_connections,
                   "open connections over all workers; further requests queue, still timed from "
                   "their planned send (0 = unlimited, the default)");
    add_duration_option(app, "--max-idle", cfg.max_idle,
                        "close connections idle for longer instead of reusing them, before the "
                        "server does (default "
                        "3s, 0 = no limit)");
    app.add_option("--connect-concurrency", cfg.connect_concurrency,
                   "connects running at once over all workers, at least 1 per worker (default "
                   "max(8, workers))");
    app.add_flag("--pin-threads", cfg.pin_threads,
                 "pin each worker thread to a CPU (Linux; a warning and no effect elsewhere)");
    add_duration_option(
        app, "--abort-after", cfg.abort_after,
        "abort when no token and no success arrived for this long and at least 3 requests failed "
        "since then (default 10s, 0 = no limit: never abort)");

    app.add_option_function<std::string>(
        "--workload",
        [&cfg](const std::string& v) {
            if (v == "synthetic") {
                cfg.workload = WorkloadKind::Synthetic;
            } else if (v == "jsonl") {
                cfg.workload = WorkloadKind::JsonlReplay;
            } else {
                throw CLI::ValidationError("--workload", "must be synthetic or jsonl");
            }
        },
        "workload source (synthetic|jsonl)");
    app.add_option("--dataset", cfg.dataset_path, "JSONL dataset path (workload=jsonl)");
    const std::string approximate =
        " (approximate: prompts are sized as 4 characters per token, see \"input mean\" in the "
        "summary)";
    add_length_dist_options(app, "input", cfg.input_len, approximate);
    add_length_dist_options(app, "output", cfg.output_len);

    app.add_option("--prefix-groups", cfg.prefix_groups,
                   "number of shared-prefix groups (0 = disabled)");
    app.add_option("--prefix-tokens", cfg.prefix_tokens,
                   "shared system-prompt length, in tokens" + approximate);

    // Bound to plain locals (not cfg.slo.* directly, since those are optional<Duration> and
    // must stay nullopt unless the flag - or the YAML config - actually sets one); copied into
    // cfg.slo after parsing, only for the flags that were actually passed.
    Duration slo_ttft{};
    Duration slo_tpot{};
    Duration slo_e2e{};
    add_duration_option(app, "--slo-ttft", slo_ttft, "TTFT SLO threshold, e.g. 500ms");
    add_duration_option(app, "--slo-tpot", slo_tpot, "TPOT SLO threshold, e.g. 50ms");
    add_duration_option(app, "--slo-e2e", slo_e2e, "end-to-end SLO threshold");

    app.add_option_function<std::string>(
        "--tokens-from",
        [&cfg](const std::string& v) {
            if (v == "usage") {
                cfg.tokens_from = TokensFrom::UsageWithFallback;
            } else if (v == "usage_strict") {
                cfg.tokens_from = TokensFrom::UsageStrict;
            } else {
                throw CLI::ValidationError("--tokens-from", "must be usage or usage_strict");
            }
        },
        "usage: fall back to counting deltas if the server omits `usage` (default); "
        "usage_strict: classify that as an error instead");

    app.add_option("--output-dir", cfg.output_dir,
                   "directory for summary.json/raw.jsonl/report.csv");
    app.add_flag("--no-progress{false}", cfg.progress, "disable the live terminal progress line");

    CLI11_PARSE(app, argc, argv);

    if (app.count("--slo-ttft") > 0) {
        cfg.slo.ttft = slo_ttft;
    }
    if (app.count("--slo-tpot") > 0) {
        cfg.slo.tpot = slo_tpot;
    }
    if (app.count("--slo-e2e") > 0) {
        cfg.slo.e2e = slo_e2e;
    }

    const auto problems = validate(cfg);
    if (!problems.empty()) {
        std::cerr << "invalid configuration:\n";
        for (const auto& p : problems) {
            std::cerr << "  - " << p << '\n';
        }
        return 1;
    }

    resolve_seed(cfg);
    std::cerr << "tokstress: " << cfg.url << " model=" << cfg.model << " seed=" << *cfg.seed
              << (cfg.seed_random ? " (random)" : "") << " api_key=" << redact_api_key(cfg.api_key)
              << '\n';
    if (!cfg.extra_body.empty()) {
        std::cerr << "tokstress: extra body: {" << extra_body_members(cfg.extra_body) << "}\n";
    }

    try {
        report::MultiReporter reporter;
        reporter.add(std::make_unique<report::ProgressReporter>());
        reporter.add(std::make_unique<report::StdoutTableReporter>());
        reporter.add(std::make_unique<report::JsonSummaryReporter>());
        reporter.add(std::make_unique<report::JsonlRawReporter>());
        reporter.add(std::make_unique<report::CsvReporter>());

        engine::Engine engine(cfg);
        const auto summary = engine.run(reporter);
        if (summary.abort_reason) {
            std::cerr << "error: run aborted: " << *summary.abort_reason << '\n';
            return 1;
        }
        return summary.error_count() == summary.total_requests && summary.total_requests > 0 ? 1
                                                                                             : 0;
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << '\n';
        return 1;
    }
}
