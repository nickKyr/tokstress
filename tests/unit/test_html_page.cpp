#include <gtest/gtest.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "tokstress/cli.hpp"
#include "tokstress/report/html_page.hpp"
#include "tokstress/report/report_data.hpp"

// The HTML report's page (docs/design.md 10.8, 10.9): the data block cannot be broken out of, the
// Content-Security-Policy admits exactly the page's own script and styles, and nothing can load
// from anywhere.

using namespace tokstress;
using namespace std::chrono_literals;
using nlohmann::json;

namespace {

const report::PageInfo kPage{"2026-12-13T12:00:00Z", "tokstress test", report::Platform::Linux};

/// Text that would run script, end the data block or break JavaScript strings if not escaped:
/// `</script>`, quotes, `&`, U+2028 and U+2029, and non-ASCII text.
const std::string kHostile =
    "</script><script>alert(1)</script> \"quoted\" 'single' & &amp; \xE2\x80\xA8 \xE2\x80\xA9 "
    "<!-- <img src=x onerror=alert(2)> Ünïcødé 名前";

struct Page {
    std::string html;
    json data;
};

/// A summary-only page whose model, URL, abort reason (shown in the verdict) and --extra-body
/// (in the settings) are hostile.
Page hostile_page() {
    RunConfig cfg;
    cfg.url = "http://host/" + kHostile;
    cfg.model = kHostile;
    cfg.extra_body = json{{"note", kHostile}}.dump();
    stats::RunSummary summary;
    summary.abort_reason = "server said " + kHostile;
    summary.tokstress_version = "0.5.0";
    summary.platform = kHostile;
    const std::string toml = config_file(cfg);
    auto data = report::build_run_report({cfg, summary, toml, kPage, std::nullopt, {}});
    return {report::render_html(data), data};
}

/// The text of the data block.
std::string data_block(const std::string& html) {
    const std::string open = R"(<script type="application/json" id="tokstress-data">)";
    const auto start = html.find(open);
    EXPECT_NE(start, std::string::npos);
    const auto from = start + open.size();
    return html.substr(from, html.find("</script>", from) - from);
}

/// The text of the last <script> element, the page's own script.
std::string page_script_in(const std::string& html) {
    const auto start = html.rfind("<script>") + std::string("<script>").size();
    return html.substr(start, html.find("</script>", start) - start);
}

std::string style_in(const std::string& html) {
    const auto start = html.find("<style>") + std::string("<style>").size();
    return html.substr(start, html.find("</style>", start) - start);
}

/// "sha256-<base64>", computed here independently of the code under test.
std::string sha256_source(const std::string& text) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    EVP_Digest(text.data(), text.size(), digest.data(), &length, EVP_sha256(), nullptr);
    std::array<unsigned char, 128> base64{};
    const int n = EVP_EncodeBlock(base64.data(), digest.data(), static_cast<int>(length));
    return "sha256-" +
           std::string(reinterpret_cast<const char*>(base64.data()), static_cast<std::size_t>(n));
}

std::size_t count_of(const std::string& text, const std::string& what) {
    std::size_t n = 0;
    for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) {
        ++n;
    }
    return n;
}

}  // namespace

TEST(HtmlPage, HostileTextCannotLeaveTheDataBlock) {
    const auto [html, data] = hostile_page();
    const std::string block = data_block(html);
    for (const std::string raw : {"<", ">", "&", "\xE2\x80\xA8", "\xE2\x80\xA9"}) {
        EXPECT_EQ(block.find(raw), std::string::npos) << "unescaped " << raw;
    }
    // Only the two real ends of script elements: the data block's and the page script's.
    EXPECT_EQ(count_of(html, "</script"), 2U);
    EXPECT_EQ(count_of(html, "alert(1)</script>"), 0U);
}

TEST(HtmlPage, TheDataBlockReadsBackAsTheOriginalText) {
    // What JSON.parse in the page gets: the same strings, not escaped ones.
    const auto [html, data] = hostile_page();
    const auto parsed = json::parse(data_block(html));
    EXPECT_EQ(parsed, data);
    EXPECT_EQ(parsed["run"]["model"], kHostile);
    EXPECT_EQ(parsed["run"]["url"], "http://host/" + kHostile);
    EXPECT_EQ(parsed["run"]["platform"], kHostile);
    EXPECT_NE(parsed["verdict"][0]["text"].get<std::string>().find(kHostile), std::string::npos);
    EXPECT_NE(parsed["config_toml"].get<std::string>().find("alert(1)"), std::string::npos)
        << "the --extra-body in the settings";
}

TEST(HtmlPage, EscapingCoversExactlyTheDangerousCharacters) {
    using report::escape_json_for_script;
    // Written with "\\u" rather than in raw strings, where compilers read \u003c as '<'.
    EXPECT_EQ(escape_json_for_script("{\"a\":\"</script>&x\"}"),
              "{\"a\":\"\\u003c/script\\u003e\\u0026x\"}");
    EXPECT_EQ(escape_json_for_script("\"\xE2\x80\xA8\xE2\x80\xA9\""), "\"\\u2028\\u2029\"");
    EXPECT_EQ(escape_json_for_script("\"\xE2\x80\xA7 \xE2\x82\xAC\""),
              "\"\xE2\x80\xA7 \xE2\x82\xAC\"")
        << "other characters starting with the same bytes stay";
    EXPECT_EQ(escape_json_for_script("\"\xE2\x80\""), "\"\xE2\x80\"") << "truncated: left alone";
}

TEST(HtmlPage, InvalidUtf8IsReplacedNotThrownOn) {
    RunConfig cfg;
    cfg.model = "bad \xC3\x28 utf-8";
    stats::RunSummary summary;
    const auto data = report::build_run_report({cfg, summary, "", kPage, std::nullopt, {}});
    std::string html;
    ASSERT_NO_THROW(html = report::render_html(data));
    json parsed;
    EXPECT_NO_THROW(parsed = json::parse(data_block(html)));
    EXPECT_TRUE(parsed.is_object());
}

TEST(HtmlPage, TheCspAdmitsExactlyThePagesScriptAndStyles) {
    const auto [html, data] = hostile_page();
    const std::string csp = report::page_csp();
    EXPECT_NE(html.find(R"(<meta http-equiv="Content-Security-Policy" content=")" + csp + "\">"),
              std::string::npos);
    EXPECT_EQ(page_script_in(html), report::page_script());
    EXPECT_EQ(style_in(html), report::page_style());
    EXPECT_NE(csp.find("script-src '" + sha256_source(page_script_in(html)) + "'"),
              std::string::npos)
        << csp;
    EXPECT_NE(csp.find("style-src '" + sha256_source(style_in(html)) + "'"), std::string::npos);
    EXPECT_EQ(csp.find("unsafe"), std::string::npos) << "no 'unsafe-inline' or 'unsafe-eval'";
    EXPECT_EQ(csp.rfind("default-src 'none';", 0), 0U) << csp;
    for (const std::string directive : {"base-uri 'none'", "form-action 'none'", "img-src data:"}) {
        EXPECT_NE(csp.find(directive), std::string::npos) << directive;
    }
}

TEST(HtmlPage, NothingCanLoadFromAnywhere) {
    const auto [html, data] = hostile_page();
    const std::string outside_data =
        html.substr(0, html.find(data_block(html))) +
        html.substr(html.find(data_block(html)) + data_block(html).size());
    // The only URL attribute is the empty data: icon, which stops a favicon request.
    EXPECT_EQ(count_of(outside_data, "src="), 0U);
    EXPECT_EQ(count_of(outside_data, "href="), 1U);
    EXPECT_NE(outside_data.find(R"(<link rel="icon" href="data:,">)"), std::string::npos);
    const std::string style(report::page_style());
    EXPECT_EQ(style.find("url("), std::string::npos);
    EXPECT_EQ(style.find("@import"), std::string::npos);
    const std::string script = report::page_script();
    for (const std::string banned :
         {"fetch(", "XMLHttpRequest", "innerHTML", "outerHTML", "insertAdjacentHTML",
          "document.write", "eval(", "Function(", "import(", "setAttribute(\"style\"", ".src ="}) {
        EXPECT_EQ(script.find(banned), std::string::npos) << banned;
    }
    EXPECT_EQ(script.find("</script"), std::string::npos) << "would end the page's script";
    EXPECT_EQ(style.find("</style"), std::string::npos);
}

TEST(HtmlPage, SameDataGivesTheSamePageAndOnlyTheTimeDiffers) {
    const auto [html, data] = hostile_page();
    EXPECT_EQ(report::render_html(data), html);
    auto later = data;
    later["generated_at"] = "2026-12-14T08:30:00Z";
    std::string expected = html;
    const auto at = expected.find(data["generated_at"].get<std::string>());
    ASSERT_NE(at, std::string::npos);
    expected.replace(at, data["generated_at"].get<std::string>().size(), "2026-12-14T08:30:00Z");
    EXPECT_EQ(report::render_html(later), expected);
}

TEST(HtmlPage, SeedsKeepAll64Bits) {
    // A JSON number would be rounded by JavaScript to 53 bits: 18446744073709551615 -> ...616.
    RunConfig cfg;
    stats::RunSummary summary;
    summary.seed = std::numeric_limits<std::uint64_t>::max();
    const auto data = report::build_run_report({cfg, summary, "", kPage, std::nullopt, {}});
    EXPECT_EQ(data["run"]["seed"], "18446744073709551615");
}

TEST(HtmlPage, TimestampIsUtcIso8601) {
    const std::string now = report::utc_timestamp_now();
    ASSERT_EQ(now.size(), 20U) << now;
    EXPECT_EQ(now[4], '-');
    EXPECT_EQ(now[10], 'T');
    EXPECT_EQ(now.back(), 'Z');
}

TEST(HtmlPage, TheFootersReadmeLinksPointToRealHeadings) {
    // GitHub's anchors: the heading in lower case, without punctuation, spaces as hyphens.
    std::ifstream readme(std::string(TOKSTRESS_SCRIPTS_DIR) + "/../README.md");
    ASSERT_TRUE(readme) << "README.md";
    std::vector<std::string> anchors;
    for (std::string line; std::getline(readme, line);) {
        if (line.rfind('#', 0) != 0) {
            continue;
        }
        std::string anchor;
        for (const char c : line.substr(line.find_first_not_of('#'))) {
            const auto u = static_cast<unsigned char>(c);
            if (std::isalnum(u) != 0 || c == '-' || c == '_') {
                anchor += static_cast<char>(std::tolower(u));
            } else if (c == ' ') {
                anchor += '-';
            }
        }
        anchors.push_back(anchor.substr(anchor.find_first_not_of('-')));
    }
    const std::string script = report::page_script();
    const std::string prefix = "https://github.com/nickKyr/tokstress#";
    std::size_t links = 0;
    for (auto at = script.find(prefix); at != std::string::npos; at = script.find(prefix, at + 1)) {
        const auto from = at + prefix.size();
        const std::string anchor = script.substr(from, script.find('"', from) - from);
        EXPECT_NE(std::find(anchors.begin(), anchors.end(), anchor), anchors.end())
            << "#" << anchor << " is not a heading in README.md";
        ++links;
    }
    EXPECT_GE(links, 2U) << "the run's and the sweep's";
}
