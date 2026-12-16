#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "tokstress/config.hpp"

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

/// The longest request body the run sends, in bytes: ~4 characters per token of the input's upper
/// end (within its bounds), plus the shared prefix with --prefix-groups, plus room for the JSON.
[[nodiscard]] std::uint64_t longest_body_bytes(const RunConfig& config);

/// What the prompts of `config`, run on `workers` workers, hold in memory at once. Each worker's
/// preparer keeps up to its depth of requests but stops at `RequestPreparer::kMaxBufferedBytes`
/// (always at least one), and holds the one it is preparing twice (text and body); each worker
/// keeps its own shared prefixes; each request in flight is held twice (its body, and the bytes
/// `Http1Client::send()` writes). A sweep counts its highest level. 64-bit, saturating.
[[nodiscard]] PromptMemory estimate_prompt_memory(const RunConfig& config, unsigned workers);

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

}  // namespace tokstress::engine
