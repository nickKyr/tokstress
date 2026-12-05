#include "tokstress/config.hpp"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <random>
#include <set>
#include <stdexcept>

namespace tokstress {

namespace {

/// Body fields tokstress sets itself: an `--extra-body` must not override them.
constexpr std::array<std::string_view, 6> kOwnBodyFields = {
    "model", "messages", "prompt", "stream", "stream_options", "max_tokens"};

/// A YAML value as JSON. Quoted scalars stay strings; plain ones are read as JSON where they can be
/// (numbers, true/false, null), else as strings.
[[nodiscard]] nlohmann::json yaml_to_json(const YAML::Node& node) {
    switch (node.Type()) {
        case YAML::NodeType::Map: {
            nlohmann::json out = nlohmann::json::object();
            for (const auto& item : node) {
                out[item.first.as<std::string>()] = yaml_to_json(item.second);
            }
            return out;
        }
        case YAML::NodeType::Sequence: {
            nlohmann::json out = nlohmann::json::array();
            for (const auto& item : node) {
                out.push_back(yaml_to_json(item));
            }
            return out;
        }
        case YAML::NodeType::Scalar: {
            const auto text = node.as<std::string>();
            if (node.Tag() != "!") {
                if (text == "~" || text == "null" || text == "Null" || text == "NULL") {
                    return nullptr;
                }
                if (text == "true" || text == "True" || text == "TRUE") {
                    return true;
                }
                if (text == "false" || text == "False" || text == "FALSE") {
                    return false;
                }
                const auto number = nlohmann::json::parse(text, nullptr, false);
                if (number.is_number()) {
                    return number;
                }
            }
            return text;
        }
        default:
            return nullptr;
    }
}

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

[[nodiscard]] std::optional<BackendKind> parse_backend(const std::string& s) {
    if (s == "openai_chat" || s == "openai-chat") {
        return BackendKind::OpenAiChat;
    }
    if (s == "openai_completions" || s == "openai-completions") {
        return BackendKind::OpenAiCompletions;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<LoadMode> parse_mode(const std::string& s) {
    if (s == "closed_loop" || s == "closed-loop" || s == "closed") {
        return LoadMode::ClosedLoop;
    }
    if (s == "poisson") {
        return LoadMode::Poisson;
    }
    if (s == "constant_rate" || s == "constant-rate" || s == "constant") {
        return LoadMode::ConstantRate;
    }
    return std::nullopt;
}

[[nodiscard]] std::optional<LengthDistKind> parse_dist_kind(const std::string& s) {
    if (s == "fixed") {
        return LengthDistKind::Fixed;
    }
    if (s == "uniform") {
        return LengthDistKind::Uniform;
    }
    if (s == "normal") {
        return LengthDistKind::Normal;
    }
    return std::nullopt;
}

void apply_length_dist(const YAML::Node& node, LengthDistribution& dist, std::string& err) {
    if (const auto k = node["mode"]; k) {
        const auto parsed = parse_dist_kind(k.as<std::string>());
        if (!parsed) {
            err = "unknown length distribution mode: " + k.as<std::string>();
            return;
        }
        dist.kind = *parsed;
    }
    if (const auto v = node["mean"]; v) {
        dist.mean = v.as<double>();
    }
    if (const auto v = node["spread"]; v) {
        dist.spread = v.as<double>();
    }
    if (const auto v = node["min"]; v) {
        dist.min_tokens = v.as<std::uint32_t>();
    }
    if (const auto v = node["max"]; v) {
        dist.max_tokens = v.as<std::uint32_t>();
    }
}

const std::set<std::string>& known_top_level_keys() {
    static const std::set<std::string> keys = {"url",
                                               "model",
                                               "backend",
                                               "mode",
                                               "concurrency",
                                               "rate",
                                               "duration",
                                               "warmup",
                                               "drain_timeout",
                                               "connect_timeout",
                                               "first_byte_timeout",
                                               "ttft_timeout",
                                               "request_timeout",
                                               "workers",
                                               "seed",
                                               "prewarm_connections",
                                               "precise_timers",
                                               "max_connections",
                                               "max_idle",
                                               "connect_concurrency",
                                               "pin_threads",
                                               "abort_after",
                                               "workload",
                                               "input_tokens",
                                               "output_tokens",
                                               "dataset",
                                               "prefix_groups",
                                               "prefix_tokens",
                                               "slo",
                                               "tokens_from",
                                               "output_dir",
                                               "extra_body",
                                               "dump_stream",
                                               "progress"};
    return keys;
}

}  // namespace

std::uint64_t random_seed() {
    std::random_device device;
    return (std::uint64_t{device()} << 32U) ^ std::uint64_t{device()};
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
    return std::chrono::duration_cast<Duration>(std::chrono::duration<double, std::milli>(millis));
}

std::string read_api_key_from_env() {
    if (const char* v = std::getenv("TOKSTRESS_API_KEY"); v != nullptr && *v != '\0') {
        return v;
    }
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

std::optional<std::string> load_yaml_config(const std::string& path, RunConfig& cfg) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(path);
    } catch (const YAML::Exception& e) {
        return std::string("failed to parse YAML config '") + path + "': " + e.what();
    } catch (const std::exception& e) {
        return std::string("failed to read YAML config '") + path + "': " + e.what();
    }
    if (!root.IsMap()) {
        return std::string("YAML config '") + path + "' must be a mapping at the top level";
    }
    for (const auto& kv : root) {
        const auto key = kv.first.as<std::string>();
        if (key == "api_key") {
            return std::string(
                "api_key is not accepted in the YAML config; set $TOKSTRESS_API_KEY or "
                "$OPENAI_API_KEY instead");
        }
        if (known_top_level_keys().find(key) == known_top_level_keys().end()) {
            return "unknown config key: " + key;
        }
    }

    try {
        if (const auto v = root["url"]; v) {
            cfg.url = v.as<std::string>();
        }
        if (const auto v = root["model"]; v) {
            cfg.model = v.as<std::string>();
        }
        if (const auto v = root["backend"]; v) {
            const auto parsed = parse_backend(v.as<std::string>());
            if (!parsed) {
                return "unknown backend: " + v.as<std::string>();
            }
            cfg.backend = *parsed;
        }
        if (const auto v = root["mode"]; v) {
            const auto parsed = parse_mode(v.as<std::string>());
            if (!parsed) {
                return "unknown mode: " + v.as<std::string>();
            }
            cfg.mode = *parsed;
        }
        if (const auto v = root["concurrency"]; v) {
            cfg.concurrency = v.as<unsigned>();
        }
        if (const auto v = root["rate"]; v) {
            cfg.rate_per_s = v.as<double>();
        }
        if (const auto v = root["duration"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid duration: " + v.as<std::string>();
            }
            cfg.duration = *d;
        }
        if (const auto v = root["warmup"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid warmup: " + v.as<std::string>();
            }
            cfg.warmup = *d;
        }
        if (const auto v = root["drain_timeout"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid drain_timeout: " + v.as<std::string>();
            }
            cfg.drain_timeout = *d;
        }
        if (const auto v = root["connect_timeout"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid connect_timeout: " + v.as<std::string>();
            }
            cfg.connect_timeout = *d;
        }
        if (const auto v = root["first_byte_timeout"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid first_byte_timeout: " + v.as<std::string>();
            }
            cfg.first_byte_timeout = *d;
        }
        if (const auto v = root["ttft_timeout"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid ttft_timeout: " + v.as<std::string>();
            }
            cfg.ttft_timeout = *d;
        }
        if (const auto v = root["request_timeout"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid request_timeout: " + v.as<std::string>();
            }
            cfg.request_timeout = *d;
        }
        if (const auto v = root["workers"]; v) {
            cfg.workers = v.as<unsigned>();
        }
        if (const auto v = root["seed"]; v) {
            cfg.seed = v.as<std::uint64_t>();
        }
        if (const auto v = root["prewarm_connections"]; v) {
            cfg.prewarm_connections = v.as<bool>();
        }
        if (const auto v = root["max_idle"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid max_idle: " + v.as<std::string>();
            }
            cfg.max_idle = *d;
        }
        if (const auto v = root["max_connections"]; v) {
            cfg.max_connections = v.as<unsigned>();
        }
        if (const auto v = root["connect_concurrency"]; v) {
            cfg.connect_concurrency = v.as<unsigned>();
        }
        if (const auto v = root["pin_threads"]; v) {
            cfg.pin_threads = v.as<bool>();
        }
        if (const auto v = root["precise_timers"]; v) {
            cfg.precise_timers = v.as<bool>();
        }
        if (const auto v = root["abort_after"]; v) {
            const auto d = parse_duration(v.as<std::string>());
            if (!d) {
                return "invalid abort_after: " + v.as<std::string>();
            }
            cfg.abort_after = *d;
        }
        if (const auto v = root["workload"]; v) {
            const auto s = v.as<std::string>();
            if (s == "synthetic") {
                cfg.workload = WorkloadKind::Synthetic;
            } else if (s == "jsonl") {
                cfg.workload = WorkloadKind::JsonlReplay;
            } else {
                return "unknown workload: " + s;
            }
        }
        if (const auto v = root["input_tokens"]; v) {
            std::string err;
            apply_length_dist(v, cfg.input_len, err);
            if (!err.empty()) {
                return err;
            }
        }
        if (const auto v = root["output_tokens"]; v) {
            std::string err;
            apply_length_dist(v, cfg.output_len, err);
            if (!err.empty()) {
                return err;
            }
        }
        if (const auto v = root["dataset"]; v) {
            cfg.dataset_path = v.as<std::string>();
        }
        if (const auto v = root["prefix_groups"]; v) {
            cfg.prefix_groups = v.as<std::uint32_t>();
        }
        if (const auto v = root["prefix_tokens"]; v) {
            cfg.prefix_tokens = v.as<std::uint32_t>();
        }
        if (const auto v = root["slo"]; v) {
            if (const auto t = v["ttft"]; t) {
                const auto d = parse_duration(t.as<std::string>());
                if (!d) {
                    return "invalid slo.ttft: " + t.as<std::string>();
                }
                cfg.slo.ttft = *d;
            }
            if (const auto t = v["tpot"]; t) {
                const auto d = parse_duration(t.as<std::string>());
                if (!d) {
                    return "invalid slo.tpot: " + t.as<std::string>();
                }
                cfg.slo.tpot = *d;
            }
            if (const auto t = v["e2e"]; t) {
                const auto d = parse_duration(t.as<std::string>());
                if (!d) {
                    return "invalid slo.e2e: " + t.as<std::string>();
                }
                cfg.slo.e2e = *d;
            }
        }
        if (const auto v = root["tokens_from"]; v) {
            const auto s = v.as<std::string>();
            if (s == "usage") {
                cfg.tokens_from = TokensFrom::UsageWithFallback;
            } else if (s == "usage_strict") {
                cfg.tokens_from = TokensFrom::UsageStrict;
            } else {
                return "unknown tokens_from: " + s;
            }
        }
        if (const auto v = root["extra_body"]; v) {
            // A JSON string, or a YAML mapping (JSON flow syntax is a mapping too).
            cfg.extra_body = v.IsScalar() ? v.as<std::string>() : yaml_to_json(v).dump();
        }
        if (const auto v = root["dump_stream"]; v) {
            cfg.dump_stream = v.as<std::string>();
        }
        if (const auto v = root["output_dir"]; v) {
            cfg.output_dir = v.as<std::string>();
        }
        if (const auto v = root["progress"]; v) {
            cfg.progress = v.as<bool>();
        }
    } catch (const YAML::Exception& e) {
        return std::string("failed to apply YAML config '") + path + "': " + e.what();
    }
    return std::nullopt;
}

std::vector<std::string> validate(const RunConfig& cfg) {
    std::vector<std::string> problems;

    if (cfg.url.empty()) {
        problems.emplace_back("url must not be empty");
    } else if (cfg.url.rfind("http://", 0) != 0 && cfg.url.rfind("https://", 0) != 0) {
        problems.emplace_back("url must start with http:// or https://");
    }
    if (cfg.model.empty()) {
        problems.emplace_back("model must not be empty");
    }
    if (cfg.mode == LoadMode::ClosedLoop && cfg.concurrency == 0) {
        problems.emplace_back("concurrency must be > 0 in closed-loop mode");
    }
    if ((cfg.mode == LoadMode::Poisson || cfg.mode == LoadMode::ConstantRate) &&
        cfg.rate_per_s <= 0.0) {
        problems.emplace_back("rate must be > 0 in poisson/constant-rate mode");
    }
    if (cfg.connect_concurrency == 0U) {
        problems.emplace_back("connect_concurrency must be > 0");
    }
    if (cfg.duration <= Duration::zero()) {
        problems.emplace_back("duration must be > 0");
    }
    if (cfg.warmup < Duration::zero()) {
        problems.emplace_back("warmup must be >= 0");
    }
    if (cfg.workload == WorkloadKind::JsonlReplay) {
        if (cfg.dataset_path.empty()) {
            problems.emplace_back("dataset path is required when workload is jsonl");
        } else if (!std::filesystem::exists(cfg.dataset_path)) {
            problems.emplace_back("dataset file does not exist: " + cfg.dataset_path);
        }
    }
    const std::pair<const char*, const LengthDistribution*> dists[] = {
        {"input_tokens", &cfg.input_len}, {"output_tokens", &cfg.output_len}};
    for (const auto& [name, dist] : dists) {
        if (dist->min_tokens == 0) {
            problems.emplace_back(std::string(name) + ".min must be >= 1");
        }
        if (dist->min_tokens > dist->max_tokens) {
            problems.emplace_back(std::string(name) + ".min must be <= max");
        }
    }
    if (cfg.prefix_groups > 0 && cfg.prefix_tokens == 0) {
        problems.emplace_back("prefix_tokens must be > 0 when prefix_groups is set");
    }
    if (cfg.output_dir.empty()) {
        problems.emplace_back("output_dir must not be empty");
    }
    if (!cfg.extra_body.empty()) {
        if (auto error = extra_body_error(cfg.extra_body)) {
            problems.push_back("extra_body: " + *error);
        }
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
