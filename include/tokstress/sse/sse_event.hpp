#pragma once

#include <string>

namespace tokstress::sse {

/// One fully-assembled SSE event: the fields accumulated since the last dispatch, per the
/// WHATWG SSE processing model (multi-line `data:` fields are already joined with '\n').
struct SseEvent {
    std::string event;  ///< empty if the stream never sent an `event:` field for this event
    std::string data;   ///< joined `data:` lines; "[DONE]" for the OpenAI sentinel
    std::string id;     ///< empty if the stream never sent an `id:` field for this event
};

}  // namespace tokstress::sse
