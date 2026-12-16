#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace tokstress::sse {

/// Low-level, incremental Server-Sent-Events line splitter (WHATWG SSE "event stream" grammar).
///
/// `feed()` may be called with any chunk boundaries - including splitting a single UTF-8 line,
/// a "field: value" pair or a "\r\n" terminator across two calls - and must produce the same
/// field/dispatch sequence as if the whole stream had arrived in one call. The only state carried
/// between calls is the current partial line (a handful of bytes); complete lines are parsed
/// directly out of the caller's buffer with no copy.
///
/// `OnField(std::string_view field, std::string_view value)` is called once per complete
/// "field: value" line (comment lines starting with ':' are skipped, not reported).
/// `OnDispatch()` is called once per blank line (the event boundary); joining multi-line `data:`
/// fields and deciding whether an event actually fires is the caller's job (see
/// `SseEventAssembler`), because that behaviour varies by field (`data` vs `event` vs `id`).
class SseParser {
public:
    template <class OnField, class OnDispatch>
    // Called once per line, so neither can be forwarded (moved from).
    // NOLINTNEXTLINE(cppcoreguidelines-missing-std-forward)
    void feed(std::string_view bytes, OnField&& on_field, OnDispatch&& on_dispatch) {
        std::size_t pos = 0;
        if (pending_cr_) {
            pending_cr_ = false;
            if (!bytes.empty() && bytes.front() == '\n') {
                pos = 1;
            }
        }
        // The next '\n' and '\r' at or after `pos`, each searched for again only once `pos` has
        // passed it: one search per line for both would scan to the end of `bytes` for the one a
        // stream never uses, quadratic in a read of many lines. npos stays npos: none further on.
        std::size_t nl = bytes.find('\n', pos);
        std::size_t cr = bytes.find('\r', pos);
        while (pos < bytes.size()) {
            if (nl < pos) {
                nl = bytes.find('\n', pos);
            }
            if (cr < pos) {
                cr = bytes.find('\r', pos);
            }
            const std::size_t term = nl < cr ? nl : cr;
            if (term == std::string_view::npos) {
                partial_line_.append(bytes.substr(pos));
                return;
            }
            std::size_t term_len = 1;
            bool defer_cr = false;
            if (bytes[term] == '\r') {
                if (term + 1 < bytes.size()) {
                    if (bytes[term + 1] == '\n') {
                        term_len = 2;
                    }
                } else {
                    // Trailing lone '\r': could be a bare CR terminator, or the first half of a
                    // CRLF split across reads. Resolved by the next feed() via `pending_cr_`.
                    defer_cr = true;
                }
            }
            dispatch_line(bytes.substr(pos, term - pos), on_field, on_dispatch);
            if (defer_cr) {
                pending_cr_ = true;
                return;
            }
            pos = term + term_len;
        }
    }

    /// Clears carried-over partial-line state. Call between unrelated streams (e.g. a fresh
    /// connection reusing a pooled parser); does not call on_dispatch for a dangling partial line.
    void reset() {
        partial_line_.clear();
        pending_cr_ = false;
    }

private:
    template <class OnField, class OnDispatch>
    void dispatch_line(std::string_view chunk, OnField& on_field, OnDispatch& on_dispatch) {
        if (partial_line_.empty()) {
            handle_complete_line(chunk, on_field, on_dispatch);
            return;
        }
        partial_line_.append(chunk);
        // Moving out avoids holding a dangling view if on_field/on_dispatch feed() reentrantly;
        // not expected, but cheap to make safe.
        std::string line = std::move(partial_line_);
        partial_line_.clear();
        handle_complete_line(line, on_field, on_dispatch);
    }

    template <class OnField, class OnDispatch>
    static void handle_complete_line(std::string_view line, OnField& on_field,
                                     OnDispatch& on_dispatch) {
        if (line.empty()) {
            on_dispatch();
            return;
        }
        if (line.front() == ':') {
            return;  // comment / keep-alive line, per the SSE spec
        }
        const std::size_t colon = line.find(':');
        std::string_view field;
        std::string_view value;
        if (colon == std::string_view::npos) {
            field = line;
        } else {
            field = line.substr(0, colon);
            value = line.substr(colon + 1);
            if (!value.empty() && value.front() == ' ') {
                value.remove_prefix(1);  // exactly one leading space is stripped, per the spec
            }
        }
        on_field(field, value);
    }

    std::string partial_line_;
    bool pending_cr_ = false;
};

}  // namespace tokstress::sse
