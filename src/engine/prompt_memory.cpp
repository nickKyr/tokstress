#include "tokstress/engine/prompt_memory.hpp"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <variant>
#include <vector>

#include "tokstress/engine/request_preparer.hpp"
#include "tokstress/engine/worker.hpp"

#ifdef __APPLE__
#include <sys/sysctl.h>
#include <sys/types.h>
#elif defined(__linux__)
#include <unistd.h>
#endif

namespace tokstress::engine {

namespace {

constexpr std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
constexpr std::uint64_t kBytesPerToken = 4;    ///< as the synthetic workload sizes prompts
constexpr std::uint64_t kJsonOverhead = 1024;  ///< the request's JSON around the prompt
constexpr std::uint64_t kCopiesInFlight = 2;   ///< the body, and the bytes send() writes
constexpr std::uint64_t kCopiesPreparing = 2;  ///< the text, and the body built from it
constexpr std::uint64_t kJsonPerMessage = 32;  ///< a dataset message's JSON around its text
constexpr std::uint64_t kBytesPerRow = 100;    ///< a loaded dataset row's vectors and strings
constexpr auto kOpenLoopInFlightCap = std::chrono::seconds(60);
/// cgroup v1 writes "no limit" as a number near 2^63; any limit this large is none.
constexpr std::uint64_t kNoCgroupLimit = std::uint64_t{1} << 60U;

[[nodiscard]] std::uint64_t add(std::uint64_t a, std::uint64_t b) noexcept {
    return a > kMax - b ? kMax : a + b;
}

[[nodiscard]] std::uint64_t mul(std::uint64_t a, std::uint64_t b) noexcept {
    return a != 0 && b > kMax / a ? kMax : a * b;
}

/// `x` as a count, rounded up and within `uint64_t` (negative and NaN are 0).
[[nodiscard]] std::uint64_t count_of(double x) noexcept {
    if (!(x > 0.0)) {
        return 0;
    }
    const double up = std::ceil(x);
    return up >= 1.8e19 ? kMax : static_cast<std::uint64_t>(up);
}

/// The load the run reaches: `--concurrency` or `--rate`, or a sweep's highest level.
[[nodiscard]] double peak_load(const RunConfig& config) {
    const bool closed = config.mode == LoadMode::ClosedLoop;
    double load = closed ? static_cast<double>(config.concurrency) : config.rate_per_s;
    if (config.sweep.enabled()) {
        const auto levels = parse_sweep_levels(config.sweep.levels, config.mode);
        if (const auto* list = std::get_if<std::vector<double>>(&levels);
            list != nullptr && !list->empty()) {
            load = *std::max_element(list->begin(), list->end());
        }
    }
    return load;
}

/// `part` as a percentage of `whole`, e.g. "57%"; "more than 99999%" for anything above that,
/// so a saturated estimate never overflows the integer conversion.
[[nodiscard]] std::string percent(std::uint64_t part, std::uint64_t whole) {
    constexpr double kMaxPercent = 99999.0;
    const double value = 100.0 * static_cast<double>(part) / static_cast<double>(whole);
    if (!(value <= kMaxPercent)) {  // also NaN, should `whole` be 0
        return "more than 99999%";
    }
    return fmt::format("{}%", std::lround(value));
}

/// What to lower, for `config`'s mode; `in_flight`: also what sets the requests in flight. Ends
/// in "lower ...", and for a dataset in ", or use a dataset with shorter prompts".
[[nodiscard]] std::string what_to_lower(const RunConfig& config, bool in_flight) {
    const bool dataset = config.workload == WorkloadKind::JsonlReplay;
    std::vector<std::string> flags;
    if (!dataset) {
        flags.emplace_back("--input-mean/--input-spread");
    }
    if (config.prefix_groups > 0) {
        flags.emplace_back("--prefix-tokens");
    }
    if (in_flight) {
        if (config.mode == LoadMode::ClosedLoop) {
            flags.emplace_back(config.sweep.enabled() ? "the highest --sweep level"
                                                      : "--concurrency");
        } else {
            flags.emplace_back(config.sweep.enabled() ? "the highest --sweep level" : "--rate");
            flags.emplace_back("--request-timeout");
        }
    }
    std::string text = "lower ";
    for (const auto& flag : flags) {
        text += flag + ", ";
    }
    if (!flags.empty()) {
        text.resize(text.size() - 2);  // the last ", "
        text += " or ";
    }
    text += "--workers";
    return dataset ? text + ", or use a dataset with shorter prompts" : text;
}

/// The longest body for `config`, given the longest prompt text in bytes.
[[nodiscard]] std::uint64_t body_bytes(const RunConfig& config, std::uint64_t prompt_bytes) {
    std::uint64_t total = prompt_bytes;
    if (config.prefix_groups > 0) {
        total = add(total, mul(config.prefix_tokens, kBytesPerToken));
    }
    return add(total, kJsonOverhead);
}

}  // namespace

std::string format_memory(std::uint64_t bytes) {
    if (bytes < 1024) {
        return fmt::format("{} bytes", bytes);
    }
    static constexpr std::array<const char*, 4> kUnits{"KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes) / 1024.0;
    std::size_t unit = 0;
    // Up a unit where one decimal would round to 1024.0: "1.0 GiB", never "1024.0 MiB".
    while (value >= 1023.95 && unit + 1 < kUnits.size()) {
        value /= 1024.0;
        ++unit;
    }
    return fmt::format("{:.1f} {}", value, kUnits.at(unit));
}

std::uint64_t PromptMemory::total() const noexcept {
    return add(certain, estimated);
}

std::uint64_t longest_body_bytes(const RunConfig& config) {
    const LengthDistribution& input = config.input_len;
    double tokens = std::min(length_upper_end(input), static_cast<double>(input.max_tokens));
    tokens = std::max(tokens, static_cast<double>(input.min_tokens));
    return body_bytes(config, mul(count_of(tokens), kBytesPerToken));
}

DatasetSize dataset_size(const std::vector<workload::GeneratedRequest>& rows) {
    DatasetSize size;
    for (const auto& row : rows) {
        std::uint64_t text = 0;
        std::uint64_t json = 0;
        for (const auto& message : row.messages) {
            text = add(text, add(message.role.size(), message.content.size()));
            json = add(json, kJsonPerMessage);
        }
        size.longest_prompt = std::max(size.longest_prompt, add(text, json));
        size.total = add(size.total, add(text, kBytesPerRow));
    }
    return size;
}

PromptMemory estimate_prompt_memory(const RunConfig& config, unsigned workers,
                                    const DatasetSize* dataset) {
    const std::uint64_t body = dataset != nullptr ? body_bytes(config, dataset->longest_prompt)
                                                  : longest_body_bytes(config);
    const std::uint64_t worker_count = std::max(1U, workers);
    const bool closed = config.mode == LoadMode::ClosedLoop;
    const double load = peak_load(config);

    // Each worker's preparer: up to its depth, stopping at the byte limit but always one; plus
    // the request it is preparing; plus its own copy of the shared prefixes.
    const std::uint64_t share = closed ? (count_of(load) + worker_count - 1) / worker_count : 0;
    const auto depth = static_cast<std::uint64_t>(prepared_ahead(
        config.mode, static_cast<unsigned>(std::min<std::uint64_t>(share, 1U << 20U))));
    const std::uint64_t queue =
        std::min(mul(depth, body), add(RequestPreparer::kMaxBufferedBytes, body));
    const std::uint64_t prefixes =
        config.prefix_groups > 0
            ? mul(config.prefix_groups, mul(config.prefix_tokens, kBytesPerToken))
            : 0;
    const std::uint64_t per_worker = add(add(queue, mul(kCopiesPreparing, body)), prefixes);

    PromptMemory memory;
    memory.certain = mul(worker_count, per_worker);
    if (dataset != nullptr) {
        memory.certain = add(memory.certain, dataset->total);  // shared by the workers
    }
    const std::uint64_t per_request = mul(kCopiesInFlight, body);
    if (closed) {
        memory.certain = add(memory.certain, mul(count_of(load), per_request));
    } else {
        const auto timeout = config.request_timeout > Duration::zero()
                                 ? std::min<Duration>(config.request_timeout, kOpenLoopInFlightCap)
                                 : Duration(kOpenLoopInFlightCap);
        const double in_flight = load * std::chrono::duration<double>(timeout).count();
        memory.estimated = mul(count_of(in_flight), per_request);
    }
    return memory;
}

std::optional<std::uint64_t> parse_cgroup_memory_limit(std::string_view text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == ' ' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    while (!text.empty() && text.front() == ' ') {
        text.remove_prefix(1);
    }
    std::uint64_t value = 0;
    const auto* const end = text.data() + text.size();
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): given the end pointer
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (text.empty() || ec != std::errc{} || ptr != end || value == 0 || value >= kNoCgroupLimit) {
        return std::nullopt;  // "max", the v1 "unlimited" value, or not a number
    }
    return value;
}

std::optional<std::uint64_t> physical_memory_bytes() {
#ifdef __APPLE__
    std::uint64_t bytes = 0;
    std::size_t size = sizeof bytes;
    if (::sysctlbyname("hw.memsize", &bytes, &size, nullptr, 0) != 0 || bytes == 0) {
        return std::nullopt;
    }
    return bytes;
#elif defined(__linux__)
    std::optional<std::uint64_t> bytes;
    const long pages = ::sysconf(_SC_PHYS_PAGES);
    const long page_size = ::sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && page_size > 0) {
        bytes = mul(static_cast<std::uint64_t>(pages), static_cast<std::uint64_t>(page_size));
    }
    // In a container, its limit is what ends the process: cgroup v2, else v1.
    for (const char* path :
         {"/sys/fs/cgroup/memory.max", "/sys/fs/cgroup/memory/memory.limit_in_bytes"}) {
        std::ifstream file(path);
        if (!file) {
            continue;
        }
        const std::string text((std::istreambuf_iterator<char>(file)),
                               std::istreambuf_iterator<char>());
        if (const auto limit = parse_cgroup_memory_limit(text)) {
            bytes = bytes ? std::min(*bytes, *limit) : *limit;
        }
        break;
    }
    return bytes;
#else
    return std::nullopt;
#endif
}

MemoryCheck check_prompt_memory(const RunConfig& config, const PromptMemory& memory,
                                std::optional<std::uint64_t> physical) {
    if (!physical || *physical == 0) {
        return {MemoryVerdict::Note,
                "could not read the memory size of this machine; prompt memory is not checked"};
    }
    const std::uint64_t available = *physical;
    if (memory.certain > available / 2) {
        return {MemoryVerdict::Error,
                fmt::format("prompts would need at least about {} of memory, {} of the {} "
                            "available: {}",
                            format_memory(memory.certain), percent(memory.certain, available),
                            format_memory(available),
                            what_to_lower(config, config.mode == LoadMode::ClosedLoop))};
    }
    const std::uint64_t total = memory.total();
    if (total > available / 10) {
        if (memory.estimated > 0) {
            return {MemoryVerdict::Warning,
                    fmt::format("prompts may need about {} of memory, {} of the {} available "
                                "(an estimate: it counts --rate x min(--request-timeout, 60 s) "
                                "requests in flight); to reduce it, {}",
                                format_memory(total), percent(total, available),
                                format_memory(available), what_to_lower(config, true))};
        }
        return {
            MemoryVerdict::Warning,
            fmt::format("prompts will need about {} of memory, {} of the {} available",
                        format_memory(total), percent(total, available), format_memory(available))};
    }
    return {};
}

MemoryCheck check_dataset_file(std::string_view path, std::uint64_t bytes,
                               std::optional<std::uint64_t> physical) {
    if (!physical || *physical == 0 || bytes <= *physical / 2) {
        return {};
    }
    return {
        MemoryVerdict::Error,
        fmt::format("--dataset {} is {}, more than half of the {} available: use a smaller file",
                    path, format_memory(bytes), format_memory(*physical))};
}

PromptLimit make_prompt_limit(const RunConfig& config, const PromptMemory& memory,
                              std::optional<std::uint64_t> physical) {
    PromptLimit limit;
    if (config.mode == LoadMode::ClosedLoop || !physical || *physical == 0) {
        return limit;  // closed loop: what is in flight was checked before the run
    }
    const std::uint64_t half = *physical / 2;
    // The check before the run refused `certain > half`; at least 1 byte, as 0 means no limit.
    limit.bytes = memory.certain < half ? half - memory.certain : 1;
    limit.available = *physical;
    limit.certain = memory.certain;
    limit.load = "--rate " + format_level(config.rate_per_s);
    const bool dataset = config.workload == WorkloadKind::JsonlReplay;
    limit.lower = "lower --rate";
    if (!dataset) {
        limit.lower += ", --input-mean/--input-spread";
    }
    if (config.prefix_groups > 0) {
        limit.lower += ", --prefix-tokens";
    }
    limit.lower += " or --request-timeout (which ends slow requests sooner)";
    if (dataset) {
        limit.lower += ", or use a dataset with shorter prompts";
    }
    return limit;
}

std::string prompt_limit_reason(const PromptLimit& limit, std::uint64_t requests,
                                std::uint64_t bytes) {
    return fmt::format(
        "{} requests in flight held {} of prompts, above the {} limit (half of the {} available, "
        "less {} for the prompts the run holds anyway): the server fell behind {}; {}",
        requests, format_memory(bytes), format_memory(limit.bytes), format_memory(limit.available),
        format_memory(limit.certain), limit.load, limit.lower);
}

}  // namespace tokstress::engine
