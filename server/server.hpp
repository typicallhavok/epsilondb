#pragma once

// A TCP server that speaks RESP, so redis-cli and Redis client libraries work with
// EpsilonDB. One thread per connection; group commit lets their writes share syncs.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../db/db.hpp"
#include "resp.hpp"

constexpr const char* EPSILONDB_VERSION = "1.0.0";

struct ServerConfig {
    std::string host = "127.0.0.1"; // use 0.0.0.0 to accept other machines
    std::uint16_t port = 7379;      // 0 picks a free port
    std::string password;           // empty: no AUTH needed
    std::size_t max_clients = 1000;
};

class Server {
public:
    // Binds and listens, so port() is known before run() is called.
    Server(DB& db, ServerConfig config) : db_(db), config_(std::move(config)) {
        if (::pipe(wake_) != 0) fail("pipe");
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* found = nullptr;
        if (::getaddrinfo(config_.host.c_str(), nullptr, &hints, &found) != 0) {
            throw std::runtime_error("Unknown host: " + config_.host);
        }
        sockaddr_in address = *reinterpret_cast<sockaddr_in*>(found->ai_addr);
        ::freeaddrinfo(found);
        address.sin_port = htons(config_.port);

        listener_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listener_ == -1) fail("socket");
        const int yes = 1;
        ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (::bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) fail("bind");
        if (::listen(listener_, 512) != 0) fail("listen");

        socklen_t size = sizeof(address);
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
        port_ = ntohs(address.sin_port);
    }

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    ~Server() {
        ::close(listener_);
        ::close(wake_[0]);
        ::close(wake_[1]);
    }

    std::uint16_t port() const { return port_; }

    // Serves clients until stop() is called, then closes them all.
    void run() {
        while (true) {
            pollfd waiting[2] = {{listener_, POLLIN, 0}, {wake_[0], POLLIN, 0}};
            if (::poll(waiting, 2, 500) < 0 && errno != EINTR) fail("poll");
            if (waiting[1].revents != 0) break;
            reap(false);
            if ((waiting[0].revents & POLLIN) == 0) continue;

            const int client = ::accept4(listener_, nullptr, nullptr, SOCK_CLOEXEC);
            if (client == -1) {
                // Out of file descriptors and the like: wait rather than spin.
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            if (clients_.size() >= config_.max_clients) {
                std::string reply;
                resp::error(reply, "max number of clients reached");
                send_all(client, reply);
                ::close(client);
                continue;
            }
            const int yes = 1;
            ::setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));

            auto connection = std::make_unique<Connection>();
            connection->socket = client;
            Connection* raw = connection.get();
            try {
                connection->thread = std::thread([this, raw] { serve(*raw); });
            } catch (const std::system_error& error) {
                std::cerr << "[Error] Cannot serve another client: " << error.what() << "\n";
                ::close(client);
                continue;
            }
            clients_.push_back(std::move(connection));
        }
        reap(true);
    }

    // Safe to call from a signal handler or another thread.
    void stop() {
        const char byte = 0;
        [[maybe_unused]] const ssize_t written = ::write(wake_[1], &byte, 1);
    }

private:
    struct Connection {
        int socket = -1;
        std::thread thread;
        std::atomic<bool> done{false};
    };

    struct Session {
        int socket = -1;
        bool failed = false; // the client can no longer be answered
        bool authenticated = false;
        bool quit = false;
        std::uint64_t last_lsn = 0; // newest write whose reply has not been sent
    };

    // Replies held back at most, so a client that never stops sending still hears back.
    static constexpr std::size_t OUTPUT_LIMIT = 64 << 10;
    // Largest request before and after AUTH, and the most pairs one RANGE returns:
    // together they bound what one client can make the server hold.
    static constexpr std::size_t UNAUTHENTICATED_REQUEST_BYTES = 64 << 10;
    static constexpr std::size_t MAX_RANGE_LIMIT = 10'000;

    [[noreturn]] static void fail(const char* what) {
        throw std::system_error(errno, std::generic_category(), what);
    }

    // Joins finished connections, or every connection when shutting down.
    void reap(bool all) {
        if (all) {
            for (const auto& client : clients_) ::shutdown(client->socket, SHUT_RDWR);
        }
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (!all && !(*it)->done) {
                ++it;
                continue;
            }
            (*it)->thread.join();
            ::close((*it)->socket);
            it = clients_.erase(it);
        }
    }

    static bool send_all(int socket, const std::string& data) {
        std::size_t done = 0;
        while (done < data.size()) {
            const ssize_t count = ::send(socket, data.data() + done, data.size() - done, MSG_NOSIGNAL);
            if (count == -1 && errno == EINTR) continue;
            if (count <= 0) return false;
            done += count;
        }
        return true;
    }

    // Replies are sent only after the writes they acknowledge are durable. All the
    // commands a client pipelined together are covered by one wait.
    bool flush(Session& session, std::string& out) {
        db_.wait_durable(session.last_lsn);
        session.last_lsn = 0;
        if (!session.failed) session.failed = !send_all(session.socket, out);
        out.clear();
        return !session.failed;
    }

    void serve(Connection& connection) {
        connected_++;
        Session session;
        session.socket = connection.socket;
        session.authenticated = config_.password.empty();
        resp::Parser parser;
        std::string in;
        std::string out;
        char chunk[16 * 1024];

        try {
            while (!session.quit && !session.failed) {
                // Replies wait while more requests are already here, so that a whole
                // pipeline shares one sync. With none waiting, block for the next.
                const bool pending = !out.empty();
                const ssize_t count = ::recv(connection.socket, chunk, sizeof(chunk), pending ? MSG_DONTWAIT : 0);
                if (count == -1 && errno == EINTR) continue;
                if (count <= 0) {
                    const bool idle = count == -1 && (errno == EAGAIN || errno == EWOULDBLOCK);
                    if (pending && !flush(session, out)) break;
                    if (idle) continue;
                    break;
                }
                in.append(chunk, static_cast<std::size_t>(count));

                std::size_t at = 0;
                try {
                    while (!session.quit && !session.failed && parser.next(in, at)) {
                        if (!parser.args().empty()) execute(parser.args(), session, out);
                        if (out.size() > OUTPUT_LIMIT) flush(session, out);
                    }
                    const std::size_t largest = session.authenticated ? resp::MAX_REQUEST_BYTES
                                                                      : UNAUTHENTICATED_REQUEST_BYTES;
                    if (parser.held() + (in.size() - at) > largest) throw resp::ProtocolError("request is too large");
                } catch (const resp::ProtocolError& error) {
                    resp::error(out, std::string("Protocol error: ") + error.what());
                    session.quit = true;
                }
                in.erase(0, at);
                if (session.quit) flush(session, out);
            }
        } catch (const std::exception& error) {
            // The writes could not be made durable, so their replies must not be sent.
            std::cerr << "[Error] Connection dropped: " << error.what() << "\n";
        }
        ::shutdown(connection.socket, SHUT_RDWR);
        connected_--;
        connection.done = true;
    }

    void execute(std::vector<std::string>& args, Session& session, std::string& out) {
        std::string command = args[0];
        std::ranges::transform(command, command.begin(), [](unsigned char c) { return std::toupper(c); });
        const std::size_t count = args.size();
        const auto arity = [&](bool correct) {
            if (!correct) resp::error(out, "wrong number of arguments for '" + command + "'");
            return correct;
        };

        if (command == "QUIT") {
            resp::simple(out, "OK");
            session.quit = true;
            return;
        }
        if (command == "AUTH") {
            if (!arity(count == 2 || count == 3)) return;
            session.authenticated = config_.password.empty() || args.back() == config_.password;
            if (session.authenticated) resp::simple(out, "OK");
            else out += "-WRONGPASS invalid password\r\n";
            return;
        }
        if (!session.authenticated) {
            out += "-NOAUTH Authentication required.\r\n";
            return;
        }
        commands_++;

        try {
            if (command == "GET") {
                if (!arity(count == 2)) return;
                reply_value(out, db_.get(to_bytes(args[1])));
            } else if (command == "SET") {
                if (!arity(count == 3)) return;
                session.last_lsn = db_.put_async(to_bytes(args[1]), to_bytes(args[2]));
                resp::simple(out, "OK");
            } else if (command == "DEL") {
                if (!arity(count >= 2)) return;
                for (std::size_t i = 1; i < count; i++) check_sizes(args[i], {});
                std::int64_t removed = 0;
                for (std::size_t i = 1; i < count; i++) {
                    const DB::DeleteResult result = db_.del_async(to_bytes(args[i]));
                    if (!result.existed) continue;
                    removed++;
                    session.last_lsn = result.lsn;
                }
                resp::integer(out, removed);
            } else if (command == "EXISTS") {
                if (!arity(count >= 2)) return;
                std::int64_t found = 0;
                for (std::size_t i = 1; i < count; i++) found += db_.get(to_bytes(args[i])).has_value();
                resp::integer(out, found);
            } else if (command == "MSET") {
                if (!arity(count >= 3 && count % 2 == 1)) return;
                // All sizes first, so that a bad pair does not leave half of them stored.
                for (std::size_t i = 1; i < count; i += 2) check_sizes(args[i], args[i + 1]);
                for (std::size_t i = 1; i < count; i += 2) {
                    session.last_lsn = db_.put_async(to_bytes(args[i]), to_bytes(args[i + 1]));
                }
                resp::simple(out, "OK");
            } else if (command == "MGET") {
                if (!arity(count >= 2)) return;
                resp::array(out, count - 1);
                for (std::size_t i = 1; i < count && !session.failed; i++) {
                    reply_value(out, db_.get(to_bytes(args[i])));
                    if (out.size() > OUTPUT_LIMIT) flush(session, out);
                }
            } else if (command == "RANGE") {
                range(args, session, out);
            } else if (command == "PING") {
                if (!arity(count <= 2)) return;
                if (count == 2) resp::bulk(out, args[1]);
                else resp::simple(out, "PONG");
            } else if (command == "ECHO") {
                if (arity(count == 2)) resp::bulk(out, args[1]);
            } else if (command == "SAVE") {
                db_.checkpoint();
                resp::simple(out, "OK");
            } else if (command == "INFO") {
                resp::bulk(out, info());
            } else if (command == "SELECT") {
                if (!arity(count == 2)) return;
                if (args[1] == "0") resp::simple(out, "OK");
                else resp::error(out, "only database 0 exists");
            } else if (command == "CLIENT") {
                resp::simple(out, "OK"); // libraries announce themselves on connect
            } else if (command == "COMMAND" || command == "CONFIG") {
                resp::array(out, 0); // redis-cli and redis-benchmark ask on start
            } else {
                resp::error(out, "unknown command");
            }
        } catch (const std::invalid_argument& error) {
            resp::error(out, error.what());
        } catch (const std::exception& error) {
            std::cerr << "[Error] " << command << " failed: " << error.what() << "\n";
            resp::error(out, error.what());
        }
    }

    void check_sizes(const std::string& key, const std::string& value) const {
        if (key.size() > db_.options().max_key_size() || value.size() > db_.options().max_value_size()) {
            throw std::invalid_argument("a key or value is too large");
        }
    }

    static void reply_value(std::string& out, const std::optional<Bytes>& value) {
        if (value) resp::bulk(out, to_view(*value));
        else resp::null(out);
    }

    // RANGE start end [LIMIT n]: keys and values alternating, start included, end not.
    // "-" and "+" stand for the smallest and the largest possible key.
    void range(const std::vector<std::string>& args, Session& session, std::string& out) {
        std::size_t limit = 1000;
        const bool has_limit = args.size() == 5;
        if (has_limit) {
            std::string word = args[3];
            std::ranges::transform(word, word.begin(), [](unsigned char c) { return std::toupper(c); });
            const auto [stop, error] = std::from_chars(args[4].data(), args[4].data() + args[4].size(), limit);
            if (word != "LIMIT" || error != std::errc{} || stop != args[4].data() + args[4].size()) {
                resp::error(out, "syntax: RANGE start end [LIMIT n]");
                return;
            }
        } else if (args.size() != 3) {
            resp::error(out, "syntax: RANGE start end [LIMIT n]");
            return;
        }
        if (limit > MAX_RANGE_LIMIT) {
            resp::error(out, "LIMIT is at most " + std::to_string(MAX_RANGE_LIMIT) +
                                 "; continue from the last key for more");
            return;
        }

        const Bytes start = args[1] == "-" ? Bytes{} : to_bytes(args[1]);
        const Bytes end = args[2] == "+" ? Bytes(db_.options().max_key_size() + 1, std::byte{0xFF}) : to_bytes(args[2]);
        const auto pairs = db_.range_scan(start, end, limit);
        resp::array(out, pairs.size() * 2);
        for (const auto& [key, value] : pairs) {
            resp::bulk(out, to_view(key));
            resp::bulk(out, to_view(value));
            if (out.size() > OUTPUT_LIMIT) flush(session, out);
        }
    }

    std::string info() {
        const NodeStore::Stats stats = db_.stats();
        const Options& options = db_.options();
        const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_);
        std::string text;
        const auto line = [&](std::string_view name, const auto& value) {
            text.append(name).append(":").append(std::to_string(value)).append("\r\n");
        };
        text += "# Server\r\nepsilondb_version:";
        text += EPSILONDB_VERSION;
        text += "\r\n";
        line("uptime_in_seconds", uptime.count());
        line("connected_clients", connected_.load());
        line("total_commands_processed", commands_.load());
        text += "# Storage\r\n";
        line("page_size", options.page_size);
        line("max_children", options.max_children);
        line("buffer_bytes", options.buffer_limit());
        line("cache_bytes", options.cache_bytes);
        line("sync_writes", static_cast<int>(options.sync_writes));
        line("max_key_bytes", options.max_key_size());
        line("max_value_bytes", options.max_value_size());
        line("file_pages", stats.file_pages);
        line("free_pages", stats.free_pages);
        line("cached_nodes", stats.cached_nodes);
        return text;
    }

    DB& db_;
    ServerConfig config_;
    int listener_ = -1;
    int wake_[2] = {-1, -1};
    std::uint16_t port_ = 0;
    std::list<std::unique_ptr<Connection>> clients_; // touched only by run()
    std::atomic<std::size_t> connected_{0};
    std::atomic<std::uint64_t> commands_{0};
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
};
