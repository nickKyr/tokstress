#include "tokstress/report/report_command.hpp"

#include <fmt/format.h>

#include <CLI/CLI.hpp>
#include <array>
#include <cmath>
#include <fstream>
#include <ostream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "summary_json.hpp"
#include "tokstress/cli.hpp"
#include "tokstress/diagnostics.hpp"
#include "tokstress/net/http_client.hpp"
#include "tokstress/report/html_page.hpp"
#include "tokstress/report/html_reporter.hpp"

namespace tokstress::report {

namespace {

namespace fs = std::filesystem;
using nlohmann::json;

[[nodiscard]] std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot read " + path.string());
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

[[nodiscard]] json read_json(const fs::path& path) {
    try {
        return json::parse(read_text(path));
    } catch (const json::exception& e) {
        throw std::runtime_error(path.string() + " is not valid JSON: " + e.what());
    }
}

/// Every name of an enum with `to_string`, mapped back to its value.
template <class Enum, std::size_t N>
[[nodiscard]] Enum from_name(std::string_view name, const std::array<Enum, N>& values,
                             Enum unknown) {
    for (const Enum v : values) {
        if (to_string(v) == name) {
            return v;
        }
    }
    return unknown;
}

constexpr std::array kErrorKinds{ErrorKind::None,
                                 ErrorKind::ConnectRefused,
                                 ErrorKind::ConnectReset,
                                 ErrorKind::ConnectFailed,
                                 ErrorKind::ConnectTimeout,
                                 ErrorKind::ConnectionWaitTimeout,
                                 ErrorKind::FirstByteTimeout,
                                 ErrorKind::TtftTimeout,
                                 ErrorKind::RequestTimeout,
                                 ErrorKind::HttpError,
                                 ErrorKind::NoResponse,
                                 ErrorKind::MidStreamDisconnect,
                                 ErrorKind::IncompleteStream,
                                 ErrorKind::EmptyResponse,
                                 ErrorKind::UnsupportedEncoding,
                                 ErrorKind::MalformedResponse,
                                 ErrorKind::MissingUsage,
                                 ErrorKind::Cancelled};

/// An error kind by name; one this version does not know (renamed since) counts as malformed.
[[nodiscard]] ErrorKind error_kind(std::string_view name) {
    return from_name(name, kErrorKinds, ErrorKind::MalformedResponse);
}

[[nodiscard]] Duration from_ms(double ms) {
    return Duration(static_cast<Duration::rep>(std::llround(ms * 1e6)));
}

[[nodiscard]] stats::Percentiles percentiles(const json& p) {
    stats::Percentiles out;
    if (!p.is_object() || p.value("count", 0) == 0) {
        return out;
    }
    out.count = p.at("count").get<std::int64_t>();
    const auto ms = [&p](const char* key) {
        return p.contains(key) && p.at(key).is_number() ? from_ms(p.at(key).get<double>())
                                                        : Duration{};
    };
    out.mean = ms("mean_ms");
    out.p50 = ms("p50_ms");
    out.p90 = ms("p90_ms");
    out.p99 = ms("p99_ms");
    out.max = ms("max_ms");
    return out;
}

[[nodiscard]] std::optional<double> optional_number(const json& doc, const char* key) {
    if (doc.contains(key) && doc.at(key).is_number()) {
        return doc.at(key).get<double>();
    }
    return std::nullopt;
}

/// The tokstress version on a config file's first line ("# tokstress 0.4.0 configuration ..."),
/// for results older than summary.json's `tokstress_version`.
[[nodiscard]] std::string version_from_config(const std::string& toml) {
    static const std::regex kFirstLine(R"(^# tokstress (\S+) configuration)");
    std::smatch m;
    return std::regex_search(toml, m, kFirstLine) ? m[1].str() : std::string();
}

/// Shown for the server and model when there is no config.toml to read them from.
constexpr std::string_view kNotRecorded = "not recorded (no config.toml)";

/// What a run's directory holds, read and checked before any page is built.
struct RunFiles {
    fs::path dir;
    RunConfig config;
    std::string config_toml;  ///< empty if there is no config.toml
    stats::RunSummary summary;
    bool has_records = false;
};

[[nodiscard]] RunFiles read_run(const fs::path& dir, const json* embedded_summary = nullptr) {
    RunFiles run;
    run.dir = dir;
    const auto config_path = dir / "config.toml";
    if (fs::exists(config_path)) {
        run.config_toml = read_text(config_path);
        auto parsed = read_config_file(config_path.string());
        if (auto* error = std::get_if<std::string>(&parsed)) {
            throw std::runtime_error("cannot read " + config_path.string() + ": " + *error);
        }
        run.config = std::get<RunConfig>(std::move(parsed));
    } else {
        // Not the defaults, which would pass for the run's own settings.
        run.config.url = run.config.model = std::string(kNotRecorded);
    }
    const auto summary_path = dir / "summary.json";
    try {
        run.summary = summary_from_json(embedded_summary != nullptr ? *embedded_summary
                                                                    : read_json(summary_path));
    } catch (const std::runtime_error& e) {
        throw std::runtime_error(summary_path.string() + ": " + e.what());
    }
    if (run.summary.tokstress_version.empty()) {
        run.summary.tokstress_version = version_from_config(run.config_toml);
    }
    run.has_records = fs::exists(dir / "raw.jsonl");
    return run;
}

[[nodiscard]] std::string run_page(const RunFiles& run, const PageInfo& page,
                                   std::optional<SweepStepLink> step) {
    RecordVisitor records;
    if (run.has_records) {
        records = visit_raw_jsonl(run.dir / "raw.jsonl");
    }
    return render_html(build_run_report(
        {run.config, run.summary, run.config_toml, page, std::move(step), std::move(records)}));
}

constexpr std::array kStops{engine::SweepStop::Completed,    engine::SweepStop::BelowGoodput,
                            engine::SweepStop::Plateau,      engine::SweepStop::ClientSaturated,
                            engine::SweepStop::AllFailed,    engine::SweepStop::Aborted,
                            engine::SweepStop::StartupFailed};

[[nodiscard]] std::optional<std::size_t> step_index(const json& ref) {
    if (!ref.is_object() || !ref.contains("step")) {
        return std::nullopt;
    }
    return ref.at("step").get<std::size_t>() - 1;
}

struct Page {
    fs::path path;
    std::string html;
};

/// Every page of a results directory, built in memory: nothing is written unless all of them can
/// be built.
[[nodiscard]] std::vector<Page> build_pages(const fs::path& dir, const PageInfo& page) {
    std::vector<Page> pages;
    const auto sweep_path = dir / "sweep.json";
    if (!fs::exists(sweep_path)) {
        if (!fs::exists(dir / "summary.json")) {
            throw std::runtime_error(dir.string() +
                                     " has neither summary.json nor sweep.json: not the results of "
                                     "a tokstress run or sweep");
        }
        pages.push_back({dir / "report.html", run_page(read_run(dir), page, std::nullopt)});
        return pages;
    }

    const json sweep = read_json(sweep_path);
    const int schema = sweep.value("schema_version", 1);
    if (schema > kSweepSchemaVersion) {
        throw std::runtime_error(fmt::format(
            "{} has schema_version {}, newer than this tokstress reads ({}): use a newer tokstress",
            sweep_path.string(), schema, kSweepSchemaVersion));
    }
    engine::SweepResult result;
    result.levels = sweep.at("levels").get<std::vector<double>>();
    const auto& basis = sweep.at("knee_basis");
    result.basis = [&basis] {
        if (basis.is_null()) {
            return engine::KneeBasis::None;
        }
        return basis.get<std::string>() == "slo" ? engine::KneeBasis::Slo
                                                 : engine::KneeBasis::Throughput;
    }();
    result.stop =
        from_name(sweep.at("stop_reason").get<std::string>(), kStops, engine::SweepStop::Completed);
    if (sweep.contains("stop_detail") && sweep.at("stop_detail").is_string()) {
        result.stop_detail = sweep.at("stop_detail").get<std::string>();
    }
    result.knee = step_index(sweep.value("knee", json()));
    result.peak_throughput = step_index(sweep.value("peak_throughput", json()));
    result.all_passed = sweep.value("all_passed", false);

    // The levels: their directories are found by name next to sweep.json, wherever it now is.
    std::vector<RunFiles> levels;
    for (const auto& step : sweep.at("steps")) {
        const auto level_dir = dir / fs::path(step.at("output_dir").get<std::string>()).filename();
        auto level = read_run(level_dir, &step.at("summary"));
        result.steps.push_back({step.at("level").get<double>(), level_dir.string(), level.summary,
                                step.at("passed").get<bool>()});
        levels.push_back(std::move(level));
    }
    for (std::size_t i = 0; i < levels.size(); ++i) {
        if (fs::exists(levels[i].dir)) {
            pages.push_back(
                {levels[i].dir / "report.html",
                 run_page(levels[i], page,
                          SweepStepLink{i + 1, result.steps[i].level, "../report.html"})});
        }
    }
    RunConfig base;
    std::string base_toml;
    if (fs::exists(dir / "config.toml")) {
        base_toml = read_text(dir / "config.toml");
        auto parsed = read_config_file((dir / "config.toml").string());
        if (auto* error = std::get_if<std::string>(&parsed)) {
            throw std::runtime_error("cannot read " + (dir / "config.toml").string() + ": " +
                                     *error);
        }
        base = std::get<RunConfig>(std::move(parsed));
    } else {
        base.url = base.model = std::string(kNotRecorded);
    }
    pages.push_back({dir / "report.html",
                     render_html(build_sweep_report(result, base, base_toml, page, true))});
    return pages;
}

}  // namespace

stats::RunSummary summary_from_json(const nlohmann::json& doc) {
    if (!doc.is_object()) {
        throw std::runtime_error("not a JSON object");
    }
    const int schema = doc.value("schema_version", 1);
    if (schema > kSummarySchemaVersion) {
        throw std::runtime_error(fmt::format(
            "schema_version {}, newer than this tokstress reads ({}): use a newer tokstress",
            schema, kSummarySchemaVersion));
    }
    try {
        stats::RunSummary s;
        s.total_requests = doc.at("total_requests").get<std::uint64_t>();
        s.succeeded = doc.at("succeeded").get<std::uint64_t>();
        s.truncated = doc.value("truncated", std::uint64_t{0});
        const json errors = doc.value("errors_by_kind", json::object());
        for (const auto& [name, count] : errors.items()) {
            s.errors_by_kind[error_kind(name)] += count.get<std::uint64_t>();
        }
        const json statuses = doc.value("http_errors_by_status", json::object());
        for (const auto& [status, count] : statuses.items()) {
            s.http_errors_by_status[static_cast<std::uint16_t>(std::stoi(status))] =
                count.get<std::uint64_t>();
        }
        s.retries = doc.value("retries", std::uint64_t{0});
        s.precise_timers = doc.value("precise_timers", false);
        s.seed = doc.value("seed", std::uint64_t{0});
        s.seed_random = doc.value("seed_random", false);
        if (doc.contains("abort_reason") && doc.at("abort_reason").is_string()) {
            s.abort_reason = doc.at("abort_reason").get<std::string>();
        }
        // Schema 8. Made printable again: the file may not come from this tokstress.
        if (doc.contains("redirect_location") && doc.at("redirect_location").is_string()) {
            s.redirect_location = printable_text(doc.at("redirect_location").get<std::string>(),
                                                 net::kMaxLocationChars);
        }
        s.requests_per_s = doc.value("successful_requests_per_s", 0.0);
        s.attempted_per_s = doc.value("attempted_requests_per_s", 0.0);
        s.output_tokens_per_s = doc.value("output_tokens_per_s", 0.0);
        s.output_tokens_total = doc.value("output_tokens_total", std::uint64_t{0});
        s.prompt_tokens_total = doc.value("prompt_tokens_total", std::uint64_t{0});
        s.tokens_estimated = doc.value("tokens_estimated", false);
        s.mean_prompt_tokens = optional_number(doc, "mean_prompt_tokens");
        s.cache_reported = doc.value("cache_reported", std::uint64_t{0});
        s.mean_cached_prompt_tokens = optional_number(doc, "mean_cached_prompt_tokens");
        s.cached_prompt_share = optional_number(doc, "cached_prompt_share");
        // Not written: whether --prefix-groups was on. The cache warning was written, so this
        // gives it back: a high cached share without the warning means shared prefixes.
        s.shared_prefix = s.cached_prompt_share &&
                          *s.cached_prompt_share >= stats::RunSummary::kSeenBeforeShare &&
                          !doc.value("prompts_seen_before", false);
        s.mean_output_tokens = doc.value("mean_output_tokens", 0.0);
        s.mean_max_output_tokens = optional_number(doc, "mean_max_output_tokens");
        const auto finish = doc.value("finish_reasons", json::object());
        s.finished_stop = finish.value("stop", std::uint64_t{0});
        s.finished_length = finish.value("length", std::uint64_t{0});
        s.finished_other = finish.value("other", std::uint64_t{0});
        s.finished_unknown = finish.value("unknown", std::uint64_t{0});
        s.goodput = optional_number(doc, "goodput");
        s.ttft = percentiles(doc.value("ttft", json()));
        s.tpot = percentiles(doc.value("tpot", json()));
        s.itl = percentiles(doc.value("itl", json()));
        s.e2e = percentiles(doc.value("e2e", json()));
        s.schedule_delay = percentiles(doc.value("schedule_delay", json()));
        s.connection_wait = percentiles(doc.value("connection_wait", json()));
        s.connection_waits = doc.value("connection_waits", std::uint64_t{0});
        s.pool_wait = percentiles(doc.value("pool_wait", json()));
        s.connect_turn_wait = percentiles(doc.value("connect_turn_wait", json()));
        const json itl_bins = doc.value("itl_bins", json::array());
        for (const auto& bin : itl_bins) {
            s.itl_bins.push_back(
                {bin.at(0).get<double>(), bin.at(1).get<double>(), bin.at(2).get<std::uint64_t>()});
        }
        const auto waits = doc.value("prepare_waits", json::object());
        s.prepare_waits.count = waits.value("count", std::uint64_t{0});
        s.prepare_waits.total = from_ms(waits.value("total_ms", 0.0));
        s.prepare_waits.longest = from_ms(waits.value("longest_ms", 0.0));
        s.worst_worker_blocked_share = waits.value("worst_worker_blocked_share", 0.0);
        s.tokstress_version = doc.value("tokstress_version", std::string());
        s.platform = doc.value("platform", std::string());
        s.window = from_ms(doc.value("measured_s", 0.0) * 1000.0);
        return s;
    } catch (const json::exception& e) {
        throw std::runtime_error(std::string("unexpected content: ") + e.what());
    }
}

RecordVisitor visit_raw_jsonl(const std::filesystem::path& path) {
    // Throws on purpose: report_command() catches it and prints the error.
    // NOLINTNEXTLINE(bugprone-exception-escape)
    return [path](const std::function<void(const ReportRecord&)>& fn) {
        std::ifstream file(path);
        if (!file) {
            throw std::runtime_error("cannot read " + path.string());
        }
        std::size_t line_number = 0;
        for (std::string line; std::getline(file, line);) {
            ++line_number;
            if (line.empty()) {
                continue;
            }
            json row;
            try {
                row = json::parse(line);
            } catch (const json::exception& e) {
                throw std::runtime_error(
                    fmt::format("{} line {}: {}", path.string(), line_number, e.what()));
            }
            const auto number = [&row](const char* key) -> std::optional<double> {
                const auto it = row.find(key);
                return it != row.end() && it->is_number() ? std::optional(it->get<double>())
                                                          : std::nullopt;
            };
            ReportRecord r;
            r.t_ms = number("t_ms");
            r.end_ms = number("end_ms");
            r.schedule_delay_ms = number("schedule_delay_ms").value_or(0.0);
            r.connection_wait_ms = number("connection_wait_ms").value_or(0.0);
            r.warmup = row.value("warmup", false);
            r.truncated = row.value("truncated", false);
            r.error = error_kind(row.value("error", std::string("none")));
            r.ttft_ms = number("ttft_ms");
            r.tpot_ms = number("tpot_ms");
            r.e2e_ms = number("e2e_ms");
            r.output_tokens = row.value("output_tokens", std::uint64_t{0});
            fn(r);
        }
    };
}

int report_command(int argc, const char* const* argv, std::ostream& out, std::ostream& err) {
    CLI::App app{
        "Builds report.html again from the files of a tokstress run or sweep (results "
        "of older versions too).",
        "tokstress report"};
    app.failure_message(
        [](const CLI::App*, const CLI::Error& e) { return usage_error_message(e.what()); });
    std::string dir;
    app.add_option("results-dir", dir, "the --output-dir of a run or a sweep")->required();
    try {
        app.parse(argc, argv);
    } catch (const CLI::ParseError& e) {
        std::ostringstream text;
        const bool help = app.exit(e, text, text) == 0;
        (help ? out : err) << text.str();
        return help ? 0 : 2;
    }
    try {
        if (!fs::is_directory(dir)) {
            throw std::runtime_error(dir + " is not a directory");
        }
        const PageInfo page{utc_timestamp_now(), std::string("tokstress ") + TOKSTRESS_VERSION};
        // Everything is read and built first: a directory that cannot be read gets no page at all.
        const auto pages = build_pages(dir, page);
        for (const auto& p : pages) {
            write_file_atomically(p.path, p.html);
            out << "report: " << p.path.string() << '\n';
        }
        return 0;
    } catch (const std::exception& e) {
        err << kErrorPrefix << e.what() << '\n';
        return 1;
    }
}

}  // namespace tokstress::report
