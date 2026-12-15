#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "tokstress/finish_reason.hpp"
#include "tokstress/net/http_request.hpp"
#include "tokstress/workload/workload_source.hpp"

namespace tokstress::backend {

struct TokenUsage {
    std::uint32_t prompt_tokens = 0;
    std::uint32_t completion_tokens = 0;
};

/// What one SSE data payload meant, after the adapter parsed it.
struct StreamEvent {
    enum class Kind { Content, Empty, Usage, Done, Malformed } kind = Kind::Empty;
    std::string content;              ///< set when kind == Content; reasoning text included
    std::optional<TokenUsage> usage;  ///< set when kind == Usage; may accompany Content
    /// Set whenever the payload carried a non-null `finish_reason`, independent of `kind`: servers
    /// put it on an empty-delta chunk, on the last content chunk, or next to `usage`.
    std::optional<FinishReason> finish_reason;
    /// Prompt tokens served from the server's cache: `usage.prompt_tokens_details.cached_tokens`,
    /// else llama.cpp's `timings.cache_n`.
    std::optional<std::uint32_t> cached_tokens;
    /// llama.cpp: `timings.cache_n + prompt_n`, the whole prompt.
    std::optional<std::uint32_t> timings_prompt_tokens;
};

/// Extension point: how to speak to the server at the API level - building the request body and
/// interpreting each SSE payload. `build_request` writes into a caller-owned, reused
/// `net::HttpRequest` so steady-state request construction does not allocate a new buffer per
/// request.
class BackendAdapter {
public:
    BackendAdapter() = default;
    virtual ~BackendAdapter() = default;

    virtual void build_request(const workload::GeneratedRequest& req, const std::string& model,
                               std::string_view api_key, bool request_usage,
                               net::HttpRequest& out) const = 0;

    [[nodiscard]] virtual StreamEvent parse_event(std::string_view data) const = 0;

protected:
    // Not through the interface (that would slice), only by a derived class (C.67).
    BackendAdapter(const BackendAdapter&) = default;
    BackendAdapter& operator=(const BackendAdapter&) = default;
    BackendAdapter(BackendAdapter&&) = default;
    BackendAdapter& operator=(BackendAdapter&&) = default;
};

}  // namespace tokstress::backend
