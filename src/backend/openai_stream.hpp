#pragma once

#include <simdjson.h>

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "tokstress/backend/backend_adapter.hpp"
#include "usage_parser.hpp"

// Private to the library: what the OpenAI chat and legacy completions adapters share. Each adapter
// supplies only what differs: the input in the request (`messages` or `prompt`) and which fields of
// a choice carry tokens (`delta.content`/reasoning or `text`).

namespace tokstress::backend {

/// Writes a streaming POST to `target` with `body` (holding the adapter's input) plus the fields
/// both APIs share: model, stream, max_tokens and, if `request_usage`, stream_options.
inline void build_openai_request(std::string_view target, nlohmann::json body,
                                 const workload::GeneratedRequest& req, const std::string& model,
                                 std::string_view api_key, bool request_usage,
                                 net::HttpRequest& out) {
    out.clear();
    out.method = "POST";
    out.target = std::string(target);

    body["model"] = model;
    body["stream"] = true;
    body["max_tokens"] = req.max_output_tokens;
    if (request_usage) {
        body["stream_options"] = {{"include_usage", true}};
    }
    out.body = body.dump();

    out.headers.emplace_back("Content-Type", "application/json");
    out.headers.emplace_back("Accept", "text/event-stream");
    if (!api_key.empty()) {
        out.headers.emplace_back("Authorization", std::string("Bearer ") + std::string(api_key));
    }
}

/// Parses one SSE data payload: `[DONE]`, blank, malformed, or an object whose `choices` carry
/// tokens and `finish_reason`, and whose `usage` and `timings` carry the counts.
/// `on_choice_field(field, content)` is called for every field of a choice other than
/// `finish_reason`, and appends the tokens it finds to `content`; an empty string is no token.
template <class OnChoiceField>
[[nodiscard]] StreamEvent parse_openai_event(std::string_view data,
                                             const OnChoiceField& on_choice_field) {
    StreamEvent ev;
    if (data == "[DONE]") {
        ev.kind = StreamEvent::Kind::Done;
        return ev;
    }
    if (data.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        ev.kind = StreamEvent::Kind::Empty;
        return ev;
    }

    // Reused across calls on the same worker thread: amortizes the padding allocation that
    // simdjson On Demand requires to zero after the end of the document.
    thread_local simdjson::ondemand::parser parser;
    thread_local std::string scratch;
    scratch.assign(data);

    simdjson::ondemand::document doc;
    if (auto err = parser.iterate(scratch).get(doc); err != simdjson::SUCCESS) {
        ev.kind = StreamEvent::Kind::Malformed;
        return ev;
    }

    // On Demand's keyed lookup (`obj["key"]`) wraps around to search from the start of the
    // object when a key isn't found, which corrupts iterator depth if that key is also the last
    // one present (a real OpenAI usage chunk has empty `choices` and only `usage`, so this is not
    // a rare case here). A single linear field scan avoids keyed lookup entirely and is also the
    // fastest On Demand access pattern.
    std::string content;
    UsageFields usage;

    simdjson::ondemand::object top;
    if (doc.get_object().get(top) != simdjson::SUCCESS) {
        ev.kind = StreamEvent::Kind::Malformed;
        return ev;
    }
    for (auto field_result : top) {
        simdjson::ondemand::field field;
        if (std::move(field_result).get(field) != simdjson::SUCCESS) {
            continue;
        }
        // key() returns a raw_json_string comparable directly against a literal; it does not
        // consume the field (unlike unescaped_key()), so value() can still be read below.
        if (field.key() == "choices") {
            simdjson::ondemand::array choices;
            if (field.value().get(choices) != simdjson::SUCCESS) {
                continue;
            }
            for (auto choice_result : choices) {
                simdjson::ondemand::object choice;
                // get_object(), not get(choice): GCC 14.2 (manylinux_2_28) crashes on the latter in
                // a template (internal compiler error in maybe_instantiate_noexcept).
                if (choice_result.get_object().get(choice) != simdjson::SUCCESS) {
                    continue;
                }
                for (auto choice_field_result : choice) {
                    simdjson::ondemand::field choice_field;
                    if (std::move(choice_field_result).get(choice_field) != simdjson::SUCCESS) {
                        continue;
                    }
                    if (choice_field.key() == "finish_reason") {
                        // `null` on every chunk but the last; a null fails the string get.
                        std::string_view reason;
                        if (choice_field.value().get(reason) == simdjson::SUCCESS) {
                            ev.finish_reason = finish_reason_from_string(reason);
                        }
                        continue;
                    }
                    on_choice_field(choice_field, content);
                }
            }
        } else if (field.key() == "usage") {
            // `null` on every chunk except the final one, which counts as "no usage here".
            parse_usage(field.value(), usage);
        } else if (field.key() == "timings") {
            parse_timings(field.value(), usage);
        }
    }

    usage.apply(ev);
    if (ev.usage) {
        ev.kind = StreamEvent::Kind::Usage;
    }
    if (!content.empty()) {  // wins over Usage: servers with per-chunk usage send both in each
        ev.kind = StreamEvent::Kind::Content;
        ev.content = std::move(content);
    }
    return ev;
}

/// Appends the string `field` holds to `content`, if it is one and not empty: an empty string
/// (llama.cpp's role chunk, the final chunk of some servers) carries no token, and counting it
/// would skew TTFT and the fallback token count.
inline void append_token(simdjson::ondemand::field& field, std::string& content) {
    std::string_view piece;
    if (field.value().get(piece) == simdjson::SUCCESS && !piece.empty()) {
        content.append(piece);
    }
}

}  // namespace tokstress::backend
