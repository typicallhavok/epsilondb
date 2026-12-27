#include <cstddef>
#include <filesystem>
#include <iostream>

#include "db.hpp"

constexpr int KEYS = 200;

static Bytes bytes_of(const std::string& text) {
    Bytes out;
    for (const char c : text) out.push_back(static_cast<std::byte>(c));
    return out;
}

// Even keys were deleted, odd keys must still hold their value.
static bool check(const std::filesystem::path& dir, const char* stage) {
    DB db(dir);
    int wrong = 0;
    for (int i = 0; i < KEYS; i++) {
        const auto value = db.get(bytes_of("key" + std::to_string(i)));
        const bool ok = i % 2 == 0 ? !value : value == bytes_of("value" + std::to_string(i));
        if (!ok) wrong++;
    }
    std::cout << stage << ": " << KEYS - wrong << " of " << KEYS << " correct\n";
    return wrong == 0;
}

int main() {
    const std::filesystem::path dir = "/mnt/d/projs/epsilondb/testdata/reopen";
    std::filesystem::remove_all(dir);

    {
        DB db(dir);
        for (int i = 0; i < KEYS; i++) {
            db.put(bytes_of("key" + std::to_string(i)), bytes_of("value" + std::to_string(i)));
        }
        for (int i = 0; i < KEYS; i += 2) db.del(bytes_of("key" + std::to_string(i)));
    }

    const bool with_log = check(dir, "reopen");

    // Without the log, the data can only come from the pages.
    std::filesystem::remove(dir / "wal.log");
    const bool pages_only = check(dir, "reopen without wal.log");

    return with_log && pages_only ? 0 : 1;
}
