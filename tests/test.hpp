#pragma once

// A very small test framework: TEST registers a function, CHECK records failures.

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>
#include <unistd.h>

#include "../db/db.hpp"

namespace testing {

struct Case {
    const char* name;
    void (*run)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> all;
    return all;
}

struct Register {
    Register(const char* name, void (*run)()) { cases().push_back({name, run}); }
};

struct Failure {
    std::string message;
};

// A directory that is empty now and removed afterwards.
class TempDir {
public:
    TempDir() {
        std::string name = (std::filesystem::temp_directory_path() / "epsilondb-test-XXXXXX").string();
        if (!::mkdtemp(name.data())) throw std::runtime_error("mkdtemp failed");
        path_ = name;
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    ~TempDir() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    const std::filesystem::path& path() const { return path_; }
    std::filesystem::path operator/(const char* file) const { return path_ / file; }

private:
    std::filesystem::path path_;
};

using Model = std::map<Bytes, Bytes>;

inline Bytes key_of(std::size_t n) {
    std::string digits = std::to_string(n);
    return to_bytes("key" + std::string(8 - digits.size(), '0') + digits);
}

inline Bytes random_bytes(std::mt19937& random, std::size_t max_length) {
    Bytes bytes(random() % (max_length + 1));
    for (std::byte& b : bytes) b = static_cast<std::byte>(random() % 256);
    return bytes;
}

inline int run_all() {
    int failed = 0;
    for (const Case& test : cases()) {
        std::cout << "  " << test.name << std::flush;
        try {
            test.run();
            std::cout << ": ok\n";
        } catch (const Failure& failure) {
            std::cout << ": FAILED\n    " << failure.message << "\n";
            failed++;
        } catch (const std::exception& error) {
            std::cout << ": FAILED\n    threw: " << error.what() << "\n";
            failed++;
        }
    }
    std::cout << cases().size() - failed << " of " << cases().size() << " tests passed\n";
    return failed == 0 ? 0 : 1;
}

} // namespace testing

#define TEST(name)                                                    \
    static void name();                                               \
    static const ::testing::Register register_##name(#name, name);    \
    static void name()

#define CHECK(condition)                                                                      \
    do {                                                                                      \
        if (!(condition)) {                                                                   \
            throw ::testing::Failure{std::string(__FILE__) + ":" + std::to_string(__LINE__) +  \
                                     ": CHECK(" #condition ")"};                              \
        }                                                                                     \
    } while (false)

#define CHECK_THROWS(statement)        \
    do {                               \
        bool threw = false;            \
        try {                          \
            statement;                 \
        } catch (const std::exception&) { \
            threw = true;              \
        }                              \
        CHECK(threw);                  \
    } while (false)

#define TEST_MAIN() \
    int main() { return ::testing::run_all(); }
