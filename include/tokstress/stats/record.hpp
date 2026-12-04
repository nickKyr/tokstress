#pragma once

#include <cstdint>
#include <optional>

#include "tokstress/error.hpp"
#include "tokstress/finish_reason.hpp"
#include "tokstress/time.hpp"

namespace tokstress::stats {

/// One request's full timing/outcome record. Trivially copyable, no heap members, reserved in
/// bulk up front by `WorkerRecorder` - the hot path only ever writes into an already-allocated
/// slot (see docs/design.md 2.7).
struct RequestRecord {
    std::uint64_t seq = 0;
    std::uint16_t worker = 0;
    bool warmup = false;
    bool truncated = false;         ///< still in flight when the drain deadline expired
    bool tokens_estimated = false;  ///< output_tokens came from counting deltas, not `usage`
    ErrorKind error = ErrorKind::None;
    FinishReason finish_reason = FinishReason::Unknown;  ///< as reported by the server, if at all
    std::uint16_t http_status = 0;
    std::uint8_t retries = 0;  ///< resends after a stale keep-alive connection (0 or 1)

    TimePoint scheduled{};    ///< t_start: scheduled arrival (open loop) or send time (closed loop)
    TimePoint sent{};         ///< when the request was actually written to the socket
    TimePoint first_byte{};   ///< first byte of the HTTP response (any kind)
    TimePoint first_token{};  ///< first *content* token (reasoning included)
    Duration connection_wait{};    ///< queued for a connection, or for a turn to connect
    Duration connect_turn_wait{};  ///< the second part of it (--connect-concurrency)
    TimePoint completed{};  ///< stream end ([DONE] or connection close after a full response)

    std::uint32_t prompt_tokens = 0;
    std::uint32_t output_tokens = 0;
    std::optional<std::uint32_t> cached_prompt_tokens;  ///< unset if the server did not say
    std::uint32_t content_events = 0;     ///< number of content-bearing SSE events seen
    std::uint32_t prefix_group = 0;       ///< 0 == no shared-prefix group
    std::uint64_t prompt_hash = 0;        ///< `workload::prompt_hash()` of the messages sent
    std::uint32_t max_output_tokens = 0;  ///< the `max_tokens` cap sent; 0 == unknown

    /// The reported finish reason or, when the server sent none, one inferred from authoritative
    /// `usage` counts: `output_tokens >= max_output_tokens` means the cap was hit. Never inferred
    /// from delta-counted (estimated) tokens, where one event may carry several tokens.
    [[nodiscard]] FinishReason effective_finish_reason() const noexcept {
        if (!succeeded()) {
            return FinishReason::Unknown;
        }
        if (finish_reason != FinishReason::Unknown) {
            return finish_reason;
        }
        if (tokens_estimated || max_output_tokens == 0 || output_tokens == 0) {
            return FinishReason::Unknown;
        }
        return output_tokens >= max_output_tokens ? FinishReason::Length : FinishReason::Stop;
    }

    [[nodiscard]] bool succeeded() const noexcept { return error == ErrorKind::None && !truncated; }

    [[nodiscard]] bool has_first_token() const noexcept { return content_events > 0; }

    /// Time to first content token, measured from `scheduled` (not `sent`) so that open-loop
    /// client-side queueing is included rather than hidden - see docs/design.md 3.2.
    [[nodiscard]] std::optional<Duration> ttft() const noexcept {
        if (!succeeded() || !has_first_token()) {
            return std::nullopt;
        }
        return first_token - scheduled;
    }

    /// Mean time per output token after the first: (completion - first_token) / (n_out - 1).
    /// Undefined (nullopt) for single-token outputs, where there is no "per subsequent token".
    [[nodiscard]] std::optional<Duration> tpot() const noexcept {
        if (!succeeded() || output_tokens < 2 || !has_first_token()) {
            return std::nullopt;
        }
        const auto span = completed - first_token;
        return span / static_cast<std::int64_t>(output_tokens - 1);
    }

    [[nodiscard]] std::optional<Duration> e2e() const noexcept {
        if (!succeeded()) {
            return std::nullopt;
        }
        return completed - scheduled;
    }

    /// How late the client itself was: `sent - scheduled` without `connection_wait`, which is a
    /// configured limit rather than a slow client. ~0 in closed loop, and the health signal that
    /// exposes client saturation in open loop (see docs/design.md 3.2). Zero if never sent.
    [[nodiscard]] Duration schedule_delay() const noexcept {
        return sent == TimePoint{} ? Duration::zero() : sent - scheduled - connection_wait;
    }
};

}  // namespace tokstress::stats
