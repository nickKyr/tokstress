#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tokstress/config.hpp"
#include "tokstress/engine/prompt_limit.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::engine {

/// What a run's prompts hold in memory at once, in bytes, split by how sure the number is.
struct PromptMemory {
    /// Known from the settings alone: the preparers' queues and the request each is preparing,
    /// the shared prefixes, and, in closed loop, the requests in flight.
    std::uint64_t certain = 0;
    /// Open loop only: the requests in flight, counted as --rate x min(--request-timeout, 60 s),
    /// because how long a request takes is not known before the run.
    std::uint64_t estimated = 0;

    [[nodiscard]] std::uint64_t total() const noexcept;
};

/// `bytes` for a message, in the largest unit that keeps it at 1 or more, with one decimal:
/// "512 bytes", "4.0 KiB", "195.3 MiB", "7.6 GiB". Never "0.0 GiB" for a small limit.
[[nodiscard]] std::string format_memory(std::uint64_t bytes);

/// The longest request body the run sends, in bytes: ~4 characters per token of the input's upper
/// end (within its bounds), plus the shared prefix with --prefix-groups, plus room for the JSON.
[[nodiscard]] std::uint64_t longest_body_bytes(const RunConfig& config);

/// A loaded dataset's size, in bytes, for the estimate.
struct DatasetSize {
    /// The longest row's prompt: its messages' text plus their JSON, without the request's.
    std::uint64_t longest_prompt = 0;
    /// All rows as loaded: their text, plus the vectors and strings that hold it.
    std::uint64_t total = 0;
};

/// One pass over `rows`.
[[nodiscard]] DatasetSize dataset_size(const std::vector<workload::GeneratedRequest>& rows);

/// What the prompts of `config`, run on `workers` workers, hold in memory at once. Each worker's
/// preparer keeps up to its depth of requests but stops at `RequestPreparer::kMaxBufferedBytes`
/// (always at least one), and holds the one it is preparing twice (text and body); each worker
/// keeps its own shared prefixes; each request in flight is held twice (its body, and the bytes
/// `Http1Client::send()` writes). A sweep counts its highest level. With `dataset`, its longest
/// row sets the body, and the dataset itself, held once, is certain. 64-bit, saturating.
[[nodiscard]] PromptMemory estimate_prompt_memory(const RunConfig& config, unsigned workers,
                                                  const DatasetSize* dataset = nullptr);

/// A cgroup memory limit as its file holds it: a number of bytes; nullopt for none (`max`, cgroup
/// v1's "unlimited" value of about 2^63) or for anything unreadable.
[[nodiscard]] std::optional<std::uint64_t> parse_cgroup_memory_limit(std::string_view text);

/// The memory this process can use: the machine's physical memory (macOS: `hw.memsize`; Linux:
/// physical pages x page size), or on Linux the container's cgroup limit if that is lower.
/// nullopt where neither can be read.
[[nodiscard]] std::optional<std::uint64_t> physical_memory_bytes();

enum class MemoryVerdict {
    Fine,     ///< nothing to say
    Note,     ///< the memory size could not be read: not checked
    Warning,  ///< above a tenth of memory, or open loop above half: the run goes on
    Error,    ///< what is certain is above half of memory: a usage error
};

struct MemoryCheck {
    MemoryVerdict verdict = MemoryVerdict::Fine;
    std::string message;  ///< without the "tokstress: <level>: " prefix; empty when Fine
};

/// Judges `memory` against `physical` (nullopt: unknown). An error only from the certain part, so
/// the open-loop estimate can at most warn, and the warning then says it is an estimate. The
/// messages name the flags that lower the number for `config`'s mode.
[[nodiscard]] MemoryCheck check_prompt_memory(const RunConfig& config, const PromptMemory& memory,
                                              std::optional<std::uint64_t> physical);

/// The dataset file before it is loaded: an error if its `bytes` are above half of `physical`,
/// as the loaded rows take about as much; Fine when the memory size is unknown.
[[nodiscard]] MemoryCheck check_dataset_file(std::string_view path, std::uint64_t bytes,
                                             std::optional<std::uint64_t> physical);

/// The run-time limit for `config` (open loop): half of `physical`, less `memory.certain`, and at
/// least 1 byte. No limit (0) in closed loop or when the memory size is unknown.
[[nodiscard]] PromptLimit make_prompt_limit(const RunConfig& config, const PromptMemory& memory,
                                            std::optional<std::uint64_t> physical);

}  // namespace tokstress::engine
