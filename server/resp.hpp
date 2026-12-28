#pragma once

// The Redis serialization protocol (RESP2): parsing requests and building replies.

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace resp {

// The request cannot be understood; the connection has to be closed.
struct ProtocolError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

constexpr std::size_t MAX_ARGUMENTS = 1 << 16;
constexpr std::size_t MAX_BULK_BYTES = 1 << 20;
constexpr std::size_t MAX_REQUEST_BYTES = 16 << 20;
constexpr std::size_t MAX_INLINE_BYTES = 1 << 16;

// Reads a "<number>\r\n" line at `at` and moves past it. False if it has not all arrived.
inline bool read_line_number(std::string_view in, std::size_t& at, std::size_t& number) {
    const std::size_t end = in.find("\r\n", at);
    if (end == std::string_view::npos) {
        if (in.size() - at > 32) throw ProtocolError("expected a length");
        return false;
    }
    const auto [stop, error] = std::from_chars(in.data() + at, in.data() + end, number);
    if (error != std::errc{} || stop != in.data() + end) throw ProtocolError("expected a length");
    at = end + 2;
    return true;
}

// Reads requests out of the bytes as they arrive. What has been understood is kept
// between calls, so no byte is read twice however a request is split up.
class Parser {
public:
    // Takes from `in`, starting at `at`, and moves `at` past what it took. True when
    // a whole request is in args() (empty for a blank line). False when the rest has
    // to arrive first: keep the bytes from `at` on and call again with more.
    bool next(std::string_view in, std::size_t& at) {
        if (expected_ == 0) {
            args_.clear();
            held_ = 0;
            if (at >= in.size()) return false;
            if (in[at] != '*') return next_inline(in, at);

            std::size_t header = at + 1;
            std::size_t count = 0;
            if (!read_line_number(in, header, count)) return false;
            if (count > MAX_ARGUMENTS) throw ProtocolError("too many arguments");
            at = header;
            if (count == 0) return true;
            expected_ = count;
        }

        while (args_.size() < expected_) {
            if (at >= in.size()) return false;
            if (in[at] != '$') throw ProtocolError("expected a bulk string");
            std::size_t body = at + 1;
            std::size_t length = 0;
            if (!read_line_number(in, body, length)) return false;
            if (length > MAX_BULK_BYTES) throw ProtocolError("argument is too large");
            if (in.size() - body < length + 2) return false;
            if (in.substr(body + length, 2) != "\r\n") throw ProtocolError("bad bulk string");
            args_.emplace_back(in.substr(body, length));
            held_ += length + sizeof(std::string); // empty arguments take room too
            at = body + length + 2;
        }
        expected_ = 0;
        return true;
    }

    std::vector<std::string>& args() { return args_; }

    // Bytes of arguments held for a request that is not complete yet.
    std::size_t held() const { return expected_ == 0 ? 0 : held_; }

private:
    // An inline command: words on one line, as typed into telnet.
    bool next_inline(std::string_view in, std::size_t& at) {
        const std::size_t end = in.find('\n', at);
        if (end == std::string_view::npos) {
            if (in.size() - at > MAX_INLINE_BYTES) throw ProtocolError("line is too long");
            return false;
        }
        std::string_view line = in.substr(at, end - at);
        if (line.ends_with('\r')) line.remove_suffix(1);
        std::size_t start = line.find_first_not_of(' ');
        while (start != std::string_view::npos) {
            const std::size_t stop = line.find(' ', start);
            args_.emplace_back(line.substr(start, stop - start));
            start = line.find_first_not_of(' ', stop);
        }
        at = end + 1;
        return true;
    }

    std::vector<std::string> args_;
    std::size_t expected_ = 0; // arguments of the array request being read; 0 between requests
    std::size_t held_ = 0;
};

inline void simple(std::string& out, std::string_view text) {
    out.append("+").append(text).append("\r\n");
}

// `text` must not contain line breaks.
inline void error(std::string& out, std::string_view text) {
    out.append("-ERR ").append(text).append("\r\n");
}

inline void integer(std::string& out, std::int64_t value) {
    out.append(":").append(std::to_string(value)).append("\r\n");
}

inline void bulk(std::string& out, std::string_view bytes) {
    out.append("$").append(std::to_string(bytes.size())).append("\r\n").append(bytes).append("\r\n");
}

inline void null(std::string& out) {
    out.append("$-1\r\n");
}

inline void array(std::string& out, std::size_t count) {
    out.append("*").append(std::to_string(count)).append("\r\n");
}

// Encodes a request, for clients.
inline std::string request(const std::vector<std::string>& args) {
    std::string out;
    array(out, args.size());
    for (const std::string& arg : args) bulk(out, arg);
    return out;
}

} // namespace resp
