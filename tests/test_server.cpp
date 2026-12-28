// The server, spoken to over TCP.

#include <thread>
#include <arpa/inet.h>
#include <sys/socket.h>

#include "test.hpp"
#include "../server/client.hpp"
#include "../server/server.hpp"

using namespace testing;

// A server on a free port, running until this goes out of scope.
struct Running {
    explicit Running(ServerConfig config = {}) : db(dir.path()), server(db, on_free_port(std::move(config))) {
        thread = std::thread([this] { server.run(); });
    }
    ~Running() {
        server.stop();
        thread.join();
    }
    static ServerConfig on_free_port(ServerConfig config) {
        config.port = 0;
        return config;
    }
    Client client() { return Client("127.0.0.1", server.port()); }

    TempDir dir;
    DB db;
    Server server;
    std::thread thread;
};

// Sends raw bytes and returns everything received until `expected` bytes or a close.
static std::string exchange(std::uint16_t port, const std::string& request, std::size_t expected) {
    const int socket = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    // In small pieces, so that requests arrive split.
    for (std::size_t at = 0; at < request.size(); at += 7) {
        const std::size_t size = std::min<std::size_t>(7, request.size() - at);
        CHECK(::send(socket, request.data() + at, size, MSG_NOSIGNAL) == static_cast<ssize_t>(size));
    }
    std::string reply;
    char chunk[4096];
    while (reply.size() < expected) {
        const ssize_t count = ::recv(socket, chunk, sizeof(chunk), 0);
        if (count <= 0) break;
        reply.append(chunk, count);
    }
    ::close(socket);
    return reply;
}

TEST(commands) {
    Running running;
    Client client = running.client();
    CHECK(client.call({"ping"}) == "PONG");
    CHECK(client.call({"SET", "a", "1"}) == "OK");
    CHECK(client.call({"SET", "b", "two words"}) == "OK");
    CHECK(client.call({"GET", "a"}) == "\"1\"");
    CHECK(client.call({"GET", "nope"}) == "(nil)");
    CHECK(client.call({"EXISTS", "a", "b", "c"}) == "(integer) 2");
    CHECK(client.call({"MGET", "a", "c"}) == "1) \"1\"\n2) (nil)");
    CHECK(client.call({"MSET", "c", "3", "d", "4"}) == "OK");
    CHECK(client.call({"RANGE", "a", "c"}) == "1) \"a\"\n2) \"1\"\n3) \"b\"\n4) \"two words\"");
    CHECK(client.call({"RANGE", "-", "+", "LIMIT", "1"}) == "1) \"a\"\n2) \"1\"");
    CHECK(client.call({"RANGE", "z", "a"}) == "(empty array)");
    CHECK(client.call({"DEL", "a", "b", "nope"}) == "(integer) 2");
    CHECK(client.call({"SAVE"}) == "OK");
    CHECK(client.call({"INFO"}).find("page_size:16384") != std::string::npos);
}

TEST(bad_requests_are_answered) {
    Running running;
    Client client = running.client();
    CHECK(client.call({"NOPE"}).starts_with("(error)"));
    CHECK(client.call({"GET"}).starts_with("(error)"));
    CHECK(client.call({"SET", std::string(5000, 'k'), "v"}).starts_with("(error)"));
    CHECK(client.call({"SET", "k", std::string(5000, 'v')}).starts_with("(error)"));
    CHECK(client.call({"RANGE", "a", "b", "LIMIT", "x"}).starts_with("(error)"));
    CHECK(client.call({"PING"}) == "PONG"); // the connection is still good
    for (const char* garbage : {"*x\r\n", "*1\r\n+PING\r\n", "*1\r\n$99999999\r\n", "*99999999\r\n"}) {
        CHECK(exchange(running.server.port(), garbage, 1 << 20).starts_with("-ERR Protocol error"));
    }
    CHECK(client.call({"PING"}) == "PONG");
}

TEST(pipelined_and_split_requests) {
    Running running;
    std::string request = "PING\r\n";
    std::string expected = "+PONG\r\n";
    const std::string binary("a\0\r\nb", 5);
    for (int i = 0; i < 200; i++) {
        request += resp::request({"SET", "k" + std::to_string(i), binary});
        request += resp::request({"GET", "k" + std::to_string(i)});
        expected += "+OK\r\n$5\r\n" + binary + "\r\n";
    }
    CHECK(exchange(running.server.port(), request, expected.size()) == expected);
}

TEST(password) {
    ServerConfig config;
    config.password = "secret";
    Running running(config);
    Client client = running.client();
    CHECK(client.call({"GET", "a"}).starts_with("(error) NOAUTH"));
    CHECK(client.call({"AUTH", "wrong"}).starts_with("(error) WRONGPASS"));
    CHECK(client.call({"AUTH", "secret"}) == "OK");
    CHECK(client.call({"GET", "a"}) == "(nil)");
}

TEST(client_limit) {
    ServerConfig config;
    config.max_clients = 1;
    Running running(config);
    Client first = running.client();
    CHECK(first.call({"PING"}) == "PONG");
    Client second = running.client();
    bool refused = false;
    try {
        refused = second.call({"PING"}).find("max number of clients") != std::string::npos;
    } catch (const std::exception&) {
        refused = true; // closed before the request was sent
    }
    CHECK(refused);
}

TEST(many_clients_and_a_clean_stop) {
    Running running;
    std::vector<std::thread> threads;
    for (int t = 0; t < 16; t++) {
        threads.emplace_back([&running, t] {
            Client client = running.client();
            for (int i = 0; i < 100; i++) client.call({"SET", std::to_string(t) + ":" + std::to_string(i), "v"});
        });
    }
    for (auto& thread : threads) thread.join();
    Client idle = running.client(); // still connected when the server stops
    CHECK(idle.call({"GET", "15:99"}) == "\"v\"");
}

TEST(one_client_cannot_take_all_the_memory) {
    ServerConfig config;
    config.password = "secret";
    Running running(config);
    // A large request is refused before AUTH, without waiting for all of it.
    const std::string large = "*2\r\n$4\r\nPING\r\n$100000\r\n" + std::string(65600, 'x');
    CHECK(exchange(running.server.port(), large, 1 << 20).starts_with("-ERR Protocol error"));
    Client client = running.client();
    CHECK(client.call({"AUTH", "secret"}) == "OK");
    CHECK(client.call({"RANGE", "-", "+", "LIMIT", "1000000000"}).starts_with("(error)"));
}

TEST(multi_key_writes_are_all_or_nothing) {
    Running running;
    Client client = running.client();
    CHECK(client.call({"MSET", "a", "1", "b", std::string(5000, 'v')}).starts_with("(error)"));
    CHECK(client.call({"GET", "a"}) == "(nil)");
    CHECK(client.call({"SET", "a", "line one\r\n\x1b[2J"}) == "OK");
    CHECK(client.call({"DEL", "a", std::string(5000, 'k')}).starts_with("(error)"));
    CHECK(client.call({"GET", "a"}) == "\"line one\\x0d\\x0a\\x1b[2J\"");
}

TEST(large_replies_are_complete) {
    Running running;
    Client client = running.client();
    const std::string value(1000, 'v');
    for (int i = 0; i < 500; i++) CHECK(client.call({"SET", std::to_string(1000 + i), value}) == "OK");
    std::vector<std::string> command{"MGET"};
    for (int i = 0; i < 500; i++) command.push_back(std::to_string(1000 + i));
    const std::string many = client.call(command);
    CHECK(many.find("500) \"v") != std::string::npos);
    CHECK(client.call({"RANGE", "-", "+"}).find("1000) \"v") != std::string::npos);
}

TEST(split_words_handles_quotes) {
    CHECK(split_words("set \"a b\" 'c d'") == (std::vector<std::string>{"set", "a b", "c d"}));
    CHECK(split_words("  ").empty());
    CHECK(split_words("get \"\"") == (std::vector<std::string>{"get", ""}));
    CHECK_THROWS(split_words("get \"a"));
}

TEST_MAIN()
