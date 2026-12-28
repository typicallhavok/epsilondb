#pragma once

// The interactive client: `epsilondb cli`.

#include <charconv>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include "resp.hpp"

class Client {
public:
    Client(const std::string& host, std::uint16_t port) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* found = nullptr;
        if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) {
            throw std::runtime_error("Unknown host: " + host);
        }
        socket_ = ::socket(found->ai_family, found->ai_socktype, found->ai_protocol);
        const bool connected = socket_ != -1 && ::connect(socket_, found->ai_addr, found->ai_addrlen) == 0;
        ::freeaddrinfo(found);
        if (!connected) {
            if (socket_ != -1) ::close(socket_);
            throw std::runtime_error("Could not connect to " + host + ":" + std::to_string(port));
        }
    }

    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    ~Client() {
        ::close(socket_);
    }

    // Sends one command and returns the reply formatted for a person.
    std::string call(const std::vector<std::string>& args) {
        const std::string request = resp::request(args);
        std::size_t done = 0;
        while (done < request.size()) {
            const ssize_t count = ::send(socket_, request.data() + done, request.size() - done, MSG_NOSIGNAL);
            if (count <= 0) throw std::runtime_error("Connection lost");
            done += count;
        }
        std::string command = args.empty() ? "" : args[0];
        for (char& c : command) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        plain_ = command == "INFO";
        return read_reply("");
    }

private:
    std::string read_reply(const std::string& indent) {
        const std::string line = read_line();
        if (line.empty()) throw std::runtime_error("Bad reply");
        const std::string rest = line.substr(1);
        switch (line[0]) {
            case '+': return rest;
            case '-': return "(error) " + rest;
            case ':': return "(integer) " + rest;
            case '$': {
                if (rest == "-1") return "(nil)";
                const std::string bytes = read_exactly(number(rest) + 2);
                const std::string value = bytes.substr(0, bytes.size() - 2);
                return plain_ ? value : quoted(value);
            }
            case '*': {
                const std::size_t count = number(rest);
                if (count == 0) return "(empty array)";
                std::string out;
                for (std::size_t i = 0; i < count; i++) {
                    const std::string label = std::to_string(i + 1) + ") ";
                    if (i > 0) out += "\n" + indent;
                    out += label + read_reply(indent + std::string(label.size(), ' '));
                }
                return out;
            }
            default: throw std::runtime_error("Bad reply");
        }
    }

    static std::size_t number(const std::string& text) {
        std::size_t value = 0;
        const auto [stop, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{}) throw std::runtime_error("Bad reply");
        return value;
    }

    // Stored bytes are escaped, so that they cannot drive the terminal.
    static std::string quoted(const std::string& bytes) {
        std::string out = "\"";
        constexpr char HEX[] = "0123456789abcdef";
        for (const unsigned char c : bytes) {
            if (c == '"' || c == '\\') out += {'\\', static_cast<char>(c)};
            else if (c >= 0x20 && c != 0x7F) out += static_cast<char>(c);
            else out += {'\\', 'x', HEX[c >> 4], HEX[c & 15]};
        }
        return out + "\"";
    }

    void fill() {
        char chunk[4096];
        const ssize_t count = ::recv(socket_, chunk, sizeof(chunk), 0);
        if (count <= 0) throw std::runtime_error("Connection closed by the server");
        buffer_.append(chunk, static_cast<std::size_t>(count));
    }

    std::string read_line() {
        std::size_t end;
        while ((end = buffer_.find("\r\n")) == std::string::npos) fill();
        std::string line = buffer_.substr(0, end);
        buffer_.erase(0, end + 2);
        return line;
    }

    std::string read_exactly(std::size_t count) {
        while (buffer_.size() < count) fill();
        std::string bytes = buffer_.substr(0, count);
        buffer_.erase(0, count);
        return bytes;
    }

    int socket_ = -1;
    bool plain_ = false;
    std::string buffer_;
};

// Splits a typed line into words. Quotes keep spaces; \" and \\ work inside them.
inline std::vector<std::string> split_words(const std::string& line) {
    std::vector<std::string> words;
    std::string word;
    char quote = 0;
    bool started = false;
    for (std::size_t i = 0; i < line.size(); i++) {
        const char c = line[i];
        if (quote != 0) {
            if (c == '\\' && i + 1 < line.size()) word += line[++i];
            else if (c == quote) quote = 0;
            else word += c;
        } else if (c == '"' || c == '\'') {
            quote = c;
            started = true;
        } else if (c == ' ' || c == '\t') {
            if (started) words.push_back(word);
            word.clear();
            started = false;
        } else {
            word += c;
            started = true;
        }
    }
    if (quote != 0) throw std::invalid_argument("unbalanced quotes");
    if (started) words.push_back(word);
    return words;
}
