#pragma once

#include <string_view>
#include <utility>

#include "tokstress/sse/sse_event.hpp"
#include "tokstress/sse/sse_parser.hpp"

namespace tokstress::sse {

/// Joins the low-level field/dispatch stream from `SseParser` into complete `SseEvent`s,
/// following the WHATWG dispatch rule: an event fires only if its data buffer is non-empty,
/// so a blank line after only comments/keep-alives (or after an `id:`/`event:` with no `data:`)
/// produces no callback. This is what makes "comments and keep-alives are handled" testable as
/// "they never produce a spurious event", and what makes multi-line `data:` joining a single
/// property of this class rather than something every call site has to reimplement.
class SseEventAssembler {
public:
    template <class OnEvent>
    // Called once per event, so it cannot be forwarded (moved from).
    // NOLINTNEXTLINE(cppcoreguidelines-missing-std-forward)
    void feed(std::string_view bytes, OnEvent&& on_event) {
        parser_.feed(
            bytes,
            [this](std::string_view field, std::string_view value) { on_field(field, value); },
            [this, &on_event] {
                if (!current_.data.empty()) {
                    on_event(current_);
                }
                current_ = SseEvent{};
            });
    }

    void reset() {
        parser_.reset();
        current_ = SseEvent{};
    }

private:
    void on_field(std::string_view field, std::string_view value) {
        if (field == "data") {
            if (!current_.data.empty()) {
                current_.data.push_back('\n');
            }
            current_.data.append(value);
        } else if (field == "event") {
            current_.event.assign(value);
        } else if (field == "id") {
            current_.id.assign(value);
        }
        // "retry" and any other field name are valid SSE but unused by tokstress v1; ignored.
    }

    SseParser parser_;
    SseEvent current_;
};

}  // namespace tokstress::sse
