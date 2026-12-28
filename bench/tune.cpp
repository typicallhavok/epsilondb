// Measures one configuration on one payload size and prints a CSV line.
//
//   tune <dir> <value bytes> <records> <page> <fanout> <buffer%> <cache MB> <wal MB> <bloom 0|1> [newest_first 0|1]
//
// buffer% is the message buffer as a share of the page; 0 takes the default.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numeric>
#include <random>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <unistd.h>

#include "db/db.hpp"

static std::uint64_t bytes_written() {
    std::ifstream io("/proc/self/io");
    std::string name;
    std::uint64_t value = 0;
    while (io >> name >> value) {
        if (name == "write_bytes:") return value;
    }
    return 0;
}

// Flushes the filesystem that holds `dir`, and no other: sync() would also wait
// for every other mount, and one that does not answer would stall the run.
static void sync_disk_of(const std::filesystem::path& dir) {
    const int file = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
    if (file == -1) return;
    ::syncfs(file);
    ::close(file);
}

static Bytes key_of(std::size_t n) {
    char text[32];
    std::snprintf(text, sizeof(text), "k%015zu", n); // 16 bytes
    return to_bytes(text);
}

template <typename Work>
static double per_second(std::size_t operations, Work work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    const std::chrono::duration<double> taken = std::chrono::steady_clock::now() - start;
    return operations / taken.count();
}

int main(int argc, char** argv) {
    if (argc != 10 && argc != 11) {
        std::fprintf(stderr, "usage: tune dir value records page fanout buffer%% cache_mb wal_mb bloom [newest_first]\n");
        return 2;
    }
    const std::filesystem::path dir = argv[1];
    const std::size_t value_size = std::stoull(argv[2]);
    const std::size_t records = std::stoull(argv[3]);
    Options options;
    options.page_size = std::stoull(argv[4]);
    options.max_children = std::stoull(argv[5]);
    options.buffer_bytes = options.page_size * std::stoull(argv[6]) / 100;
    options.cache_bytes = std::stoull(argv[7]) << 20;
    options.wal_limit_bytes = std::stoull(argv[8]) << 20;
    options.bloom_filters = std::stoi(argv[9]) != 0;
    options.reuse_newest_first = argc == 11 && std::stoi(argv[10]) != 0;
    options.sync_writes = false;
    try {
        options.validate();
        if (value_size > options.max_value_size()) return 3; // the page is too small for these values
    } catch (const std::invalid_argument&) {
        return 3;
    }

    std::mt19937_64 random(42);
    Bytes value(value_size);
    for (std::byte& b : value) b = static_cast<std::byte>(random());
    std::vector<std::size_t> order(records);
    std::iota(order.begin(), order.end(), 0);
    std::ranges::shuffle(order, random);
    const double user_bytes = static_cast<double>(records) * (16 + value_size);
    const std::size_t lookups = std::min<std::size_t>(records, 100'000);

    std::filesystem::remove_all(dir);
    double load = 0, written = 0, gets = 0, misses = 0, scans = 0, durable = 0, space = 0;
    {
        DB db(dir, options);
        const std::uint64_t before = bytes_written();
        load = per_second(records, [&] {
            for (const std::size_t n : order) db.put(key_of(n), value);
            db.checkpoint();
        });
        sync_disk_of(dir); // so that every write of the load is counted
        written = (bytes_written() - before) / user_bytes;
        space = std::filesystem::file_size(dir / "data.edb") / user_bytes;
    }
    {
        DB db(dir, options); // reopened: the node cache starts empty
        std::size_t found = 0;
        gets = per_second(lookups, [&] {
            for (std::size_t i = 0; i < lookups; i++) found += db.get(key_of(random() % records)).has_value();
        });
        if (found != lookups) return 4;
        misses = per_second(lookups, [&] {
            for (std::size_t i = 0; i < lookups; i++) {
                Bytes key = key_of(random() % records);
                key.back() = std::byte{'x'}; // inside the key range, but never stored
                found += db.get(key).has_value();
            }
        });
        if (found != lookups) return 4;
        const std::size_t ranges = 2000;
        scans = per_second(ranges, [&] {
            for (std::size_t i = 0; i < ranges; i++) {
                const std::size_t start = random() % (records - 100);
                if (db.range_scan(key_of(start), key_of(start + 100)).size() != 100) std::exit(4);
            }
        });
    }
    {
        options.sync_writes = true;
        DB db(dir, options);
        constexpr std::size_t THREADS = 16, EACH = 250;
        durable = per_second(THREADS * EACH, [&] {
            std::vector<std::thread> threads;
            for (std::size_t t = 0; t < THREADS; t++) {
                threads.emplace_back([&, t] {
                    std::mt19937_64 mine(t);
                    for (std::size_t i = 0; i < EACH; i++) db.put(key_of(mine() % records), value);
                });
            }
            for (auto& thread : threads) thread.join();
        });
    }
    std::filesystem::remove_all(dir);
    std::printf("%zu,%zu,%zu,%s,%s,%s,%s,%s,%.0f,%.2f,%.2f,%.0f,%.0f,%.0f,%.0f,%d\n", value_size, records, options.page_size,
                argv[5], argv[6], argv[7], argv[8], argv[9], load, written, space, gets, misses, scans, durable,
                static_cast<int>(options.reuse_newest_first));
}
