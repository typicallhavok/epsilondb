#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>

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

// Range scan: every result is compared with a std::map that got the same writes.
using Model = std::map<Bytes, Bytes>;

// Enough keys, with long enough values, for the tree to have several levels.
constexpr int SCAN_KEYS = 600;

static std::string text_of(const Bytes& bytes) {
    std::string out;
    for (const std::byte b : bytes) out.push_back(static_cast<char>(b));
    return out;
}

// Zero-padded, so byte order matches number order. Only even numbers are stored
// at first, which leaves the odd ones as bounds that do not exist.
static Bytes key_of(int n) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "k%06d", n);
    return bytes_of(buffer);
}

static void put(DB& db, Model& model, int n, const std::string& word) {
    const Bytes value = bytes_of(word + std::string(100, '.'));
    db.put(key_of(n), value);
    model[key_of(n)] = value;
}

static void del(DB& db, Model& model, int n) {
    db.del(key_of(n));
    model.erase(key_of(n));
}

// Stops the test at the first wrong scan and says which keys differ.
static void expect_scan(DB& db, const Model& model, int start, int end) {
    const Bytes first = key_of(start);
    const Bytes last = key_of(end);
    Model expected;
    if (first < last) expected.insert(model.lower_bound(first), model.lower_bound(last));

    const Model got = db.range_scan(first, last);
    if (got == expected) return;

    std::cout << "\nFAIL scan(" << text_of(first) << ", " << text_of(last) << "): got "
              << got.size() << " keys, expected " << expected.size() << "\n";
    for (const auto& [key, value] : expected) {
        const auto it = got.find(key);
        if (it == got.end()) {
            std::cout << "  missing " << text_of(key) << "\n";
            std::exit(1);
        }
        if (it->second != value) {
            std::cout << "  wrong (old) value for " << text_of(key) << "\n";
            std::exit(1);
        }
    }
    for (const auto& [key, value] : got) {
        if (!expected.contains(key)) {
            std::cout << "  should not be there: " << text_of(key) << "\n";
            std::exit(1);
        }
    }
}

// The name is printed first, so a crash shows which case caused it.
static void one_case(DB& db, const Model& model, const char* name, int start, int end) {
    std::cout << "  " << name << std::flush;
    expect_scan(db, model, start, end);
    std::cout << ": ok\n";
}

// Short ranges starting at every position, so every pivot gets used as a bound,
// then random ranges of any width.
static void many_ranges(DB& db, const Model& model) {
    std::cout << "  every short range" << std::flush;
    for (int n = 0; n < 2 * SCAN_KEYS; n++) expect_scan(db, model, n, n + 7);
    std::cout << ": ok\n  random ranges" << std::flush;

    std::mt19937 random(7);
    for (int i = 0; i < 300; i++) {
        const int a = static_cast<int>(random() % (2 * SCAN_KEYS));
        const int b = static_cast<int>(random() % (2 * SCAN_KEYS));
        expect_scan(db, model, std::min(a, b), std::max(a, b));
    }
    expect_scan(db, model, 0, 2 * SCAN_KEYS + 10);
    std::cout << ": ok\n";
}

static void scan_test(const std::filesystem::path& dir) {
    std::filesystem::remove_all(dir);
    Model model;

    {
        DB db(dir);

        std::cout << "scan: empty database\n";
        one_case(db, model, "everything", 0, 100);

        std::cout << "scan: one leaf, keys 10, 12 ... 28\n";
        for (int n = 10; n < 30; n += 2) put(db, model, n, "first");
        one_case(db, model, "both bounds exist", 12, 20);
        one_case(db, model, "neither bound exists", 13, 21);
        one_case(db, model, "one key", 14, 15);
        one_case(db, model, "start equals end", 14, 14);
        one_case(db, model, "start after end", 20, 12);
        one_case(db, model, "before all keys", 0, 5);
        one_case(db, model, "after all keys", 50, 60);
        one_case(db, model, "wider than all keys", 0, 100);

        std::cout << "scan: large tree\n";
        // 7919 shares no factor with SCAN_KEYS, so each key appears once, in a mixed order.
        for (int i = 0; i < SCAN_KEYS; i++) put(db, model, 2 * ((i * 7919) % SCAN_KEYS), "first");
        many_ranges(db, model);

        std::cout << "scan: after updates, deletes and new keys\n";
        for (int n = 0; n < 2 * SCAN_KEYS; n += 26) put(db, model, n, "updated");
        for (int n = 4; n < 2 * SCAN_KEYS; n += 34) del(db, model, n);
        for (int n = 1; n < 2 * SCAN_KEYS; n += 46) put(db, model, n, "new");
        many_ranges(db, model);
    }

    std::cout << "scan: after reopen\n";
    DB db(dir);
    many_ranges(db, model);
    std::cout << "range scan ok\n";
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

    scan_test("/mnt/d/projs/epsilondb/testdata/scan");

    return with_log && pages_only ? 0 : 1;
}
