#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tokstress::workload {

struct ChatMessage {
    std::string role;  ///< "system" | "user" | "assistant"
    std::string content;
};

/// One request's payload, produced by a `WorkloadSource` and consumed by a `BackendAdapter`.
struct GeneratedRequest {
    std::vector<ChatMessage> messages;
    std::uint32_t max_output_tokens = 128;
    std::uint32_t prefix_group = 0;  ///< 0 == none; equal ids share a byte-identical system prompt
};

/// Extension point: what to send. Implementations are called from the worker thread that will
/// send the request, so each worker owns its own instance.
class WorkloadSource {
public:
    WorkloadSource() = default;
    virtual ~WorkloadSource() = default;

    [[nodiscard]] virtual GeneratedRequest next(std::uint64_t seq) = 0;

    /// True if `next()` returns the same request for the same `seq` every time (synthetic
    /// workloads with a seeded PRNG; JSONL replay indexed by `seq`). Used by the engine to decide
    /// whether a retried/duplicated seq is safe to resend verbatim; not required to be true.
    [[nodiscard]] virtual bool is_deterministic() const = 0;

protected:
    // Not through the interface (that would slice), only by a derived class (C.67).
    WorkloadSource(const WorkloadSource&) = default;
    WorkloadSource& operator=(const WorkloadSource&) = default;
    WorkloadSource(WorkloadSource&&) = default;
    WorkloadSource& operator=(WorkloadSource&&) = default;
};

}  // namespace tokstress::workload
