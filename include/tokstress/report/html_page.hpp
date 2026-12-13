#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

// The HTML report's page (docs/design.md 10.7-10.9): the embedded template, styles and script,
// and the report data (report_data.hpp) in a JSON block.

namespace tokstress::report {

/// Serialized JSON made safe inside a <script> element: `<`, `>`, `&`, U+2028 and U+2029 become
/// `<`, `>`, `&`, ` ` and ` `. They occur only inside JSON strings, where
/// these escapes mean the same characters, so `JSON.parse` returns the original strings, and no
/// `</script>` can end the block early.
[[nodiscard]] std::string escape_json_for_script(std::string_view json_text);

/// The page's Content-Security-Policy: nothing may load or be sent; only the page's own script and
/// styles (by their SHA-256) run.
[[nodiscard]] std::string page_csp();

/// The page's script and styles exactly as embedded (for tests and the policy's hashes).
[[nodiscard]] std::string page_script();
[[nodiscard]] std::string_view page_style();

/// The complete, self-contained page for `data` (`build_run_report` / `build_sweep_report`).
[[nodiscard]] std::string render_html(const nlohmann::json& data);

/// The current time in UTC, ISO 8601 to the second: "2026-12-13T10:15:00Z".
[[nodiscard]] std::string utc_timestamp_now();

}  // namespace tokstress::report
