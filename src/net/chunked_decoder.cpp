#include "tokstress/net/chunked_decoder.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <system_error>

#include "tokstress/net/http_limits.hpp"

namespace tokstress::net {

namespace {

[[nodiscard]] std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) {
        s.remove_suffix(1);
    }
    return s;
}

/// `line` without a trailing '\r': the line ending was CRLF.
[[nodiscard]] std::string_view without_cr(std::string_view line) {
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}

}  // namespace

void ChunkedDecoder::on_size_line() {
    std::string_view size = without_cr(line_);
    size = trim(size.substr(0, size.find(';')));  // chunk extensions are ignored
    std::uint64_t value = 0;
    const auto* const end = size.data() + size.size();
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): given the end pointer
    const auto [ptr, ec] = std::from_chars(size.data(), end, value, 16);
    if (size.empty() || size.size() > kMaxSizeDigits || ec != std::errc{} || ptr != end) {
        status_ = Status::Malformed;
        return;
    }
    line_.clear();
    remaining_ = value;
    state_ = value == 0 ? State::Trailer : State::Data;
}

ChunkedDecoder::Status ChunkedDecoder::feed(std::string_view bytes,
                                            const std::function<void(std::string_view)>& on_data) {
    while (!bytes.empty() && status_ == Status::NeedMore) {
        switch (state_) {
            case State::SizeLine:
            case State::Trailer: {
                const auto newline = bytes.find('\n');
                const auto piece = bytes.substr(0, newline);
                if (line_.size() + piece.size() > kMaxLineBytes) {
                    status_ = Status::Malformed;  // a line that does not end: never held whole
                    break;
                }
                line_.append(piece);
                if (newline == std::string_view::npos) {
                    return status_;  // the line goes on in the next piece
                }
                bytes.remove_prefix(newline + 1);
                if (state_ == State::SizeLine) {
                    on_size_line();
                } else if (without_cr(line_).empty()) {
                    status_ = Status::Done;  // the blank line after the trailers
                } else {
                    line_.clear();  // a trailer: ignored
                }
                break;
            }
            case State::Data: {
                const auto take =
                    static_cast<std::size_t>(std::min<std::uint64_t>(remaining_, bytes.size()));
                on_data(bytes.substr(0, take));
                bytes.remove_prefix(take);
                remaining_ -= take;
                if (remaining_ == 0) {
                    state_ = State::DataCr;
                }
                break;
            }
            case State::DataCr:
                // The data ends in CRLF or a bare LF.
                if (bytes.front() == '\r') {
                    state_ = State::DataLf;
                    bytes.remove_prefix(1);
                } else if (bytes.front() == '\n') {
                    state_ = State::SizeLine;
                    bytes.remove_prefix(1);
                } else {
                    status_ = Status::Malformed;
                }
                break;
            case State::DataLf:
                if (bytes.front() != '\n') {
                    status_ = Status::Malformed;
                    break;
                }
                state_ = State::SizeLine;
                bytes.remove_prefix(1);
                break;
        }
    }
    return status_;
}

}  // namespace tokstress::net
