#include "tokstress/report/html_page.hpp"

#include <fmt/chrono.h>
#include <fmt/format.h>
#include <openssl/evp.h>

#include <array>
#include <chrono>
#include <stdexcept>
#include <vector>

#include "tokstress/html_assets.hpp"

namespace tokstress::report {

namespace {

[[nodiscard]] std::string_view asset(const unsigned char* bytes, std::size_t size) {
    return {reinterpret_cast<const char*>(bytes), size};  // NOLINT: embedded bytes as text
}

[[nodiscard]] std::string_view template_html() {
    return asset(html_assets::template_html, html_assets::template_html_size);
}

/// "sha256-<base64>": a CSP source for exactly this text.
[[nodiscard]] std::string csp_hash(std::string_view text) {
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (EVP_Digest(text.data(), text.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("SHA-256 failed");
    }
    std::array<unsigned char, 4 * ((EVP_MAX_MD_SIZE + 2) / 3) + 1> base64{};
    const int written = EVP_EncodeBlock(base64.data(), digest.data(), static_cast<int>(length));
    return "sha256-" + std::string(reinterpret_cast<const char*>(base64.data()),  // NOLINT
                                   static_cast<std::size_t>(written));
}

/// Splits the template at its markers, which must each occur exactly once, in this order.
constexpr std::array<std::string_view, 4> kMarkers{"<!--tokstress:csp-->", "<!--tokstress:style-->",
                                                   "<!--tokstress:data-->",
                                                   "<!--tokstress:script-->"};

}  // namespace

std::string escape_json_for_script(std::string_view json_text) {
    std::string out;
    out.reserve(json_text.size() + json_text.size() / 16);
    for (std::size_t i = 0; i < json_text.size(); ++i) {
        const char c = json_text[i];
        if (c == '<') {
            out += "\\u003c";
        } else if (c == '>') {
            out += "\\u003e";
        } else if (c == '&') {
            out += "\\u0026";
        } else if (c == '\xE2' && i + 2 < json_text.size() && json_text[i + 1] == '\x80' &&
                   (json_text[i + 2] == '\xA8' || json_text[i + 2] == '\xA9')) {
            // U+2028 LINE SEPARATOR and U+2029 PARAGRAPH SEPARATOR, in UTF-8.
            out += json_text[i + 2] == '\xA8' ? "\\u2028" : "\\u2029";
            i += 2;
        } else {
            out += c;
        }
    }
    return out;
}

std::string page_script() {
    std::string script(asset(html_assets::charts_js, html_assets::charts_js_size));
    script += '\n';
    script += asset(html_assets::report_js, html_assets::report_js_size);
    return script;
}

std::string_view page_style() {
    return asset(html_assets::report_css, html_assets::report_css_size);
}

std::string page_csp() {
    return fmt::format(
        "default-src 'none'; script-src '{}'; style-src '{}'; img-src data:; base-uri 'none'; "
        "form-action 'none'",
        csp_hash(page_script()), csp_hash(page_style()));
}

std::string render_html(const nlohmann::json& data) {
    // Invalid UTF-8 (from a server or a file) is replaced, not thrown on.
    const std::string data_text =
        escape_json_for_script(data.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    const std::string script = page_script();
    const std::string csp = page_csp();
    const std::array<std::string_view, 4> parts{csp, page_style(), data_text, script};

    const std::string_view page = template_html();
    std::string out;
    out.reserve(page.size() + data_text.size() + script.size() + page_style().size() + 256);
    std::size_t from = 0;
    for (std::size_t i = 0; i < kMarkers.size(); ++i) {
        const auto at = page.find(kMarkers[i], from);
        if (at == std::string_view::npos) {
            throw std::logic_error(fmt::format("the page template has no {}", kMarkers[i]));
        }
        out += page.substr(from, at - from);
        out += parts[i];
        from = at + kMarkers[i].size();
    }
    out += page.substr(from);
    return out;
}

std::string utc_timestamp_now() {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return fmt::format("{:%Y-%m-%dT%H:%M:%SZ}", now);
}

}  // namespace tokstress::report
