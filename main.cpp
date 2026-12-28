// The epsilondb program: the server and the command-line client.

#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>
#include <unistd.h>

#include "server/client.hpp"
#include "server/server.hpp"

namespace {

constexpr const char* USAGE = R"(EpsilonDB - a key-value database built on a B-epsilon tree

Usage:
  epsilondb server [options]      start the server (the default)
  epsilondb cli [options] [cmd]   talk to a server; with no command, a prompt
  epsilondb --version

Server options (each can also be set as an environment variable, e.g. EPSILONDB_DIR):
  --dir PATH         data directory                          [./data]
  --host ADDRESS     address to listen on                    [127.0.0.1]
  --port N           port                                    [7379]
  --password TEXT    require AUTH with this password         [none]
  --max-clients N    connections at once                     [1000]
  --cache-mb N       memory for cached nodes                 [256]
  --wal-mb N         log size that triggers a checkpoint     [64]
  --sync yes|no      wait for the disk on every write        [yes]
  --bloom yes|no     Bloom filters for missing keys          [yes]

Set when a database is created, then read from its files:
  --profile NAME     values up to 1, 4 or 8 KiB: small,      [medium]
                     medium or large
  --page-size N      4096 to 65536
  --fanout N         children per internal node
  --buffer-kb N      message buffer per internal node

Client options: --host, --port, --password
)";

// Flags win over environment variables; anything not given is absent.
using Settings = std::map<std::string, std::string>;

constexpr const char* SETTING_NAMES[] = {"dir",  "host",  "port",    "password",  "max-clients", "cache-mb", "wal-mb",
                                         "sync", "bloom", "profile", "page-size", "fanout",      "buffer-kb"};

Settings read_environment() {
    Settings settings;
    for (const char* name : SETTING_NAMES) {
        std::string variable = "EPSILONDB_";
        for (const char* c = name; *c; c++) variable += *c == '-' ? '_' : static_cast<char>(std::toupper(*c));
        if (const char* value = std::getenv(variable.c_str()); value && *value) settings[name] = value;
    }
    return settings;
}

std::size_t to_number(const std::string& name, const std::string& text) {
    std::size_t value = 0;
    const auto [stop, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || stop != text.data() + text.size()) {
        throw std::invalid_argument("--" + name + " needs a number, got '" + text + "'");
    }
    return value;
}

bool to_bool(const std::string& name, const std::string& text) {
    if (text == "yes" || text == "true" || text == "1") return true;
    if (text == "no" || text == "false" || text == "0") return false;
    throw std::invalid_argument("--" + name + " needs yes or no, got '" + text + "'");
}

Server* running = nullptr;

void on_signal(int) {
    if (running) running->stop();
}

int run_server(Settings settings) {
    Options options;
    ServerConfig config;
    std::string dir = "./data";

    if (settings.contains("profile")) options = Options::profile(settings["profile"]);
    const auto number = [&](const char* name, auto& field, std::size_t unit = 1) {
        if (!settings.contains(name)) return;
        const std::size_t value = to_number(name, settings[name]);
        if (value > std::numeric_limits<std::size_t>::max() / unit) {
            throw std::invalid_argument(std::string("--") + name + " is too large");
        }
        field = value * unit;
    };
    if (settings.contains("dir")) dir = settings["dir"];
    if (settings.contains("host")) config.host = settings["host"];
    if (settings.contains("password")) config.password = settings["password"];
    if (settings.contains("port")) {
        const std::size_t port = to_number("port", settings["port"]);
        if (port > 65535) throw std::invalid_argument("--port must be below 65536");
        config.port = static_cast<std::uint16_t>(port);
    }
    number("max-clients", config.max_clients);
    number("cache-mb", options.cache_bytes, 1 << 20);
    number("wal-mb", options.wal_limit_bytes, 1 << 20);
    number("page-size", options.page_size);
    number("fanout", options.max_children);
    number("buffer-kb", options.buffer_bytes, 1024);
    if (settings.contains("sync")) options.sync_writes = to_bool("sync", settings["sync"]);
    if (settings.contains("bloom")) options.bloom_filters = to_bool("bloom", settings["bloom"]);

    DB db(dir, options);
    Server server(db, config);
    running = &server;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    std::cout << "EpsilonDB " << EPSILONDB_VERSION << " ready on " << config.host << ":" << server.port()
              << "  data: " << dir << "  page: " << db.options().page_size
              << "  sync: " << (db.options().sync_writes ? "yes" : "no") << std::endl;
    if (config.host != "127.0.0.1" && config.password.empty()) {
        std::cout << "Warning: listening beyond this machine without a password" << std::endl;
    }
    server.run();
    running = nullptr;
    std::cout << "Shutting down" << std::endl;
    return 0; // closing the DB takes a last checkpoint
}

int run_client(Settings settings, const std::vector<std::string>& command) {
    const std::string host = settings.contains("host") && settings["host"] != "0.0.0.0" ? settings["host"] : "127.0.0.1";
    const auto port = static_cast<std::uint16_t>(settings.contains("port") ? to_number("port", settings["port"]) : 7379);
    Client client(host, port);
    if (settings.contains("password")) {
        const std::string reply = client.call({"AUTH", settings["password"]});
        if (reply != "OK") throw std::runtime_error(reply);
    }

    if (!command.empty()) {
        const std::string reply = client.call(command);
        std::cout << reply << "\n";
        return reply.starts_with("(error)") ? 1 : 0;
    }

    const bool interactive = ::isatty(STDIN_FILENO);
    std::string line;
    while (true) {
        if (interactive) std::cout << host << ":" << port << "> " << std::flush;
        if (!std::getline(std::cin, line)) break;
        try {
            const std::vector<std::string> words = split_words(line);
            if (words.empty()) continue;
            if (words[0] == "exit" || words[0] == "quit") break;
            std::cout << client.call(words) << std::endl;
        } catch (const std::invalid_argument& error) {
            std::cout << "(error) " << error.what() << std::endl;
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::vector<std::string> args(argv + 1, argv + argc);
    std::string mode = "server";
    if (!args.empty() && !args[0].starts_with("-")) {
        mode = args[0];
        args.erase(args.begin());
    }

    try {
        Settings settings = read_environment();
        std::vector<std::string> command;
        for (std::size_t i = 0; i < args.size(); i++) {
            if (args[i] == "--help" || args[i] == "-h") {
                std::cout << USAGE;
                return 0;
            }
            if (args[i] == "--version") {
                std::cout << "epsilondb " << EPSILONDB_VERSION << "\n";
                return 0;
            }
            if (!args[i].starts_with("--")) {
                command.assign(args.begin() + i, args.end()); // the rest is the client's command
                break;
            }
            // A mistyped --password must not start a server without one.
            const std::string name = args[i].substr(2);
            if (std::ranges::find(SETTING_NAMES, name) == std::end(SETTING_NAMES)) {
                throw std::invalid_argument("unknown option " + args[i]);
            }
            if (i + 1 >= args.size()) throw std::invalid_argument(args[i] + " needs a value");
            settings[args[i].substr(2)] = args[i + 1];
            i++;
        }

        if (mode == "server" && command.empty()) return run_server(settings);
        if (mode == "cli") return run_client(settings, command);
        if (mode == "help") {
            std::cout << USAGE;
            return 0;
        }
        std::cerr << USAGE;
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "epsilondb: " << error.what() << "\n";
        return 1;
    }
}
