// In-process benchmark of EpsilonDB, SQLite and RocksDB. See README.md.
//
//   epsbench run --engine E --payload P --dir D [options]   one engine, one payload, once
//   epsbench header                                         header of the lines `run` prints
//   epsbench summarize < raw.csv > summary.csv              medians over the repeats
//
// Options of `run`: --repeat N (label only) --scale X --cache-mb N --load-batch N
//                   --threads N --sqlite-page N --verify-all

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "engine.hpp"

using namespace epsbench;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::size_t KEY_BYTES = 16;
constexpr std::size_t SCAN_LENGTH = 100;

struct Payload {
    const char* name;
    std::size_t value_bytes;
    std::size_t records;
    std::size_t sqlite_page;
};

constexpr Payload PAYLOADS[] = {
    {"small", 100, 1'000'000, 4096},
    {"medium", 1024, 200'000, 8192},
    {"large", 8192, 30'000, 4096},
};

struct Args {
    std::string engine, payload, dir;
    int repeat = 1;
    double scale = 1.0;
    std::size_t cache_mb = 256;
    std::size_t load_batch = 1;
    std::size_t threads = 16;
    std::size_t sqlite_page = 0; // 0: the payload's default
    bool verify_all = false;
};

// ---- process and file system measurements ----

// Bytes this process (all its threads) has caused to be written to block devices.
std::uint64_t written_bytes() {
    std::ifstream io("/proc/self/io");
    std::string name;
    std::uint64_t value = 0;
    while (io >> name >> value) {
        if (name == "write_bytes:") return value;
    }
    throw std::runtime_error("cannot read /proc/self/io");
}

void reset_peak_rss() {
    std::ofstream("/proc/self/clear_refs") << "5";
}

double peak_rss_mb() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmHWM:", 0) == 0) return std::strtod(line.c_str() + 6, nullptr) / 1024.0;
    }
    return 0;
}

// Writes out the dirty pages of the file system that holds `dir`, and of no other.
// Never sync(): that waits on every mounted file system, and one that does not
// respond would hang the run.
void sync_filesystem(const fs::path& dir) {
    const int file = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    const bool synced = file != -1 && ::syncfs(file) == 0;
    if (file != -1) ::close(file);
    if (!synced) throw std::runtime_error("cannot sync the file system of " + dir.string());
}

// Disk space the database directory takes (allocated blocks, as `du` counts).
std::uint64_t directory_bytes(const fs::path& dir) {
    std::uint64_t total = 0;
    for (const auto& entry : fs::recursive_directory_iterator(dir)) {
        struct stat info{};
        if (entry.is_regular_file() && ::stat(entry.path().c_str(), &info) == 0) {
            total += static_cast<std::uint64_t>(info.st_blocks) * 512;
        }
    }
    return total;
}

// ---- data ----

std::uint64_t mix(std::uint64_t x) { // splitmix64
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

// "k" and 15 digits.
std::string key_of(std::size_t n) {
    std::string key(KEY_BYTES, '0');
    key[0] = 'k';
    for (std::size_t i = KEY_BYTES - 1; n != 0; i--, n /= 10) key[i] = static_cast<char>('0' + n % 10);
    return key;
}

// Random, so incompressible, and the same for every engine. A record's value
// depends on its key and on which write phase last stored it.
class Values {
public:
    explicit Values(std::size_t size) : size_(size), pool_(8 << 20, '\0') {
        std::mt19937_64 random(1234);
        for (std::size_t i = 0; i + 8 <= pool_.size(); i += 8) {
            const std::uint64_t word = random();
            std::memcpy(pool_.data() + i, &word, 8);
        }
    }

    std::string_view of(std::size_t key, unsigned generation) const {
        const std::size_t at = mix(key * 8 + generation) % (pool_.size() - size_);
        return std::string_view(pool_).substr(at, size_);
    }

private:
    std::size_t size_;
    std::string pool_;
};

std::vector<std::size_t> random_keys(std::size_t count, std::size_t records, std::uint64_t seed) {
    std::mt19937_64 random(seed);
    std::vector<std::size_t> keys(count);
    for (std::size_t& key : keys) key = random() % records;
    return keys;
}

// ---- results ----

const char* const RAW_HEADER =
    "source,cpus,memory_limit,engine,engine_version,payload,phase,threads,durability,commit_batch,records,"
    "value_bytes,cache_mb,sqlite_page,repeat,ops,seconds,ops_per_sec,settle_seconds,settled_ops_per_sec,"
    "write_amp,space_amp,p50_us,p99_us,peak_rss_mb";

struct Result {
    std::string phase;
    std::size_t threads = 1;
    Durability durability = Durability::Relaxed;
    std::size_t commit_batch = 0; // 0: the phase does not write
    std::size_t ops = 0;
    double seconds = 0;
    double settle_seconds = -1; // negative: not measured, printed empty
    double write_amp = -1;
    double space_amp = -1;
    double p50 = -1, p99 = -1;
    double peak_rss = -1;
};

std::string number(double value, int digits) {
    if (value < 0) return "";
    char text[64];
    std::snprintf(text, sizeof(text), "%.*f", digits, value);
    return text;
}

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void set_percentiles(Result& result, std::vector<float>& latencies) {
    if (latencies.empty()) return;
    const auto at = [&](double share) {
        const auto position = latencies.begin() + static_cast<std::ptrdiff_t>(share * (latencies.size() - 1));
        std::nth_element(latencies.begin(), position, latencies.end());
        return static_cast<double>(*position);
    };
    result.p50 = at(0.50);
    result.p99 = at(0.99);
}

// ---- the run ----

class Run {
public:
    Run(const Args& args, const Payload& payload)
        : args_(args), payload_(payload), records_(scaled(payload.records, SCAN_LENGTH * 2)),
          values_(payload.value_bytes), generation_(records_, 0), dir_(fs::path(args.dir) / "db") {
        config_.payload = payload.name;
        config_.cache_bytes = args.cache_mb << 20;
        config_.sqlite_page = args.sqlite_page ? args.sqlite_page : payload.sqlite_page;
    }

    void all() {
        fs::remove_all(dir_);
        fs::create_directories(dir_);
        load();
        reads();
        // Overwrite: as many writes as there are records, keys drawn at random.
        writes("overwrite", Durability::Relaxed, 1, random_keys(records_, records_, 10), 1);
        writes("durable_1t", Durability::Synced, 1, random_keys(scaled(500, 50), records_, 11), 2);
        const std::vector<std::size_t> many = random_keys(scaled(3200, 160), records_, 12);
        const std::string label = "durable_" + std::to_string(args_.threads) + "t";
        writes(label, Durability::Synced, args_.threads, many, 3);
        if (args_.engine == "sqlite") {
            // The other two group commits inside the library; SQLite leaves that to
            // the application, so this shows what an application can get.
            config_.sqlite_app_batching = true;
            writes(label + "_app_batching", Durability::Synced, args_.threads, many, 4);
            config_.sqlite_app_batching = false;
        }
        verify();
        fs::remove_all(dir_);
    }

private:
    std::size_t scaled(std::size_t base, std::size_t least) const {
        return std::max(least, static_cast<std::size_t>(static_cast<double>(base) * args_.scale));
    }

    std::unique_ptr<Engine> open(Durability durability) {
        config_.durability = durability;
        if (args_.engine == "epsilondb") return open_epsilondb(dir_, config_);
        if (args_.engine == "sqlite") return open_sqlite(dir_, config_);
        if (args_.engine == "rocksdb") return open_rocksdb(dir_, config_);
        throw std::runtime_error("unknown engine: " + args_.engine);
    }

    double user_bytes(std::size_t count) const {
        return static_cast<double>(count) * static_cast<double>(KEY_BYTES + payload_.value_bytes);
    }

    void report(const Result& result) const {
        const char* source = std::getenv("EPSBENCH_SOURCE");
        const char* cpus = std::getenv("EPSBENCH_CPUS");
        const char* memory = std::getenv("EPSBENCH_MEM");
        std::string version = source ? source : "";
        if (args_.engine == "sqlite") version = sqlite_version_string();
        if (args_.engine == "rocksdb") version = rocksdb_version_string();

        const double rate = result.ops / result.seconds;
        const double settled =
            result.settle_seconds < 0 ? -1 : result.ops / (result.seconds + result.settle_seconds);
        std::ostringstream line;
        line << (source ? source : "") << ',' << (cpus ? cpus : "") << ',' << (memory ? memory : "") << ','
             << args_.engine << ',' << version << ',' << payload_.name << ',' << result.phase << ','
             << result.threads << ',' << (result.durability == Durability::Synced ? "synced" : "relaxed") << ','
             << (result.commit_batch ? std::to_string(result.commit_batch) : "") << ',' << records_ << ','
             << payload_.value_bytes << ',' << args_.cache_mb << ','
             << (args_.engine == "sqlite" ? std::to_string(config_.sqlite_page) : "") << ',' << args_.repeat << ','
             << result.ops << ',' << number(result.seconds, 4) << ',' << number(rate, 1) << ','
             << number(result.settle_seconds, 4) << ',' << number(settled, 1) << ',' << number(result.write_amp, 3)
             << ',' << number(result.space_amp, 3) << ',' << number(result.p50, 2) << ',' << number(result.p99, 2)
             << ',' << number(result.peak_rss, 1);
        std::printf("%s\n", line.str().c_str());
        std::fflush(stdout);
        std::fprintf(stderr, "  %-10s %-6s %-26s %12.0f ops/s  WA %s  SA %s\n", args_.engine.c_str(), payload_.name,
                     result.phase.c_str(), rate, number(result.write_amp, 2).c_str(),
                     number(result.space_amp, 2).c_str());
    }

    // Opens the database, runs `work`, lets the engine catch up and closes it, then
    // fills in the figures that cover all of that.
    template <typename Work>
    void write_phase(Result result, Work work) {
        sync_filesystem(dir_); // nothing left over from the phase before
        reset_peak_rss();
        const std::uint64_t before = written_bytes();
        std::vector<float> latencies;
        {
            const auto engine = open(result.durability);
            const auto start = Clock::now();
            work(*engine, latencies);
            result.seconds = seconds_since(start);
            const auto settling = Clock::now();
            engine->settle();
            sync_filesystem(dir_);
            result.settle_seconds = seconds_since(settling);
        }
        sync_filesystem(dir_);
        result.write_amp = static_cast<double>(written_bytes() - before) / user_bytes(result.ops);
        result.space_amp = static_cast<double>(directory_bytes(dir_)) / user_bytes(records_);
        result.peak_rss = peak_rss_mb();
        set_percentiles(result, latencies);
        report(result);
    }

    // Every record once, in random order.
    void load() {
        std::vector<std::size_t> order(records_);
        std::iota(order.begin(), order.end(), 0);
        std::mt19937_64 random(7);
        std::ranges::shuffle(order, random);

        Result result;
        result.phase = "load";
        result.commit_batch = args_.load_batch;
        result.ops = records_;
        write_phase(result, [&](Engine& engine, std::vector<float>&) {
            if (args_.load_batch <= 1) {
                for (const std::size_t n : order) engine.put(key_of(n), values_.of(n, 0));
                return;
            }
            std::vector<Write> batch;
            for (const std::size_t n : order) {
                batch.push_back({key_of(n), values_.of(n, 0)});
                if (batch.size() == args_.load_batch) {
                    engine.put_batch(batch);
                    batch.clear();
                }
            }
            if (!batch.empty()) engine.put_batch(batch);
        });
    }

    // One commit per record, `threads` writers. `keys` is split between them.
    void writes(const std::string& phase, Durability durability, std::size_t threads,
                const std::vector<std::size_t>& keys, unsigned generation) {
        Result result;
        result.phase = phase;
        result.threads = threads;
        result.durability = durability;
        result.commit_batch = 1;
        result.ops = keys.size();
        write_phase(result, [&](Engine& engine, std::vector<float>& latencies) {
            latencies.resize(keys.size());
            const auto writer = [&](std::size_t first) {
                for (std::size_t i = first; i < keys.size(); i += threads) {
                    const std::size_t n = keys[i];
                    const auto start = Clock::now();
                    engine.put(key_of(n), values_.of(n, generation));
                    latencies[i] = std::chrono::duration<float, std::micro>(Clock::now() - start).count();
                }
            };
            if (threads == 1) {
                writer(0);
                return;
            }
            std::vector<std::thread> running;
            for (std::size_t t = 0; t < threads; t++) running.emplace_back(writer, t);
            for (std::thread& thread : running) thread.join();
        });
        for (const std::size_t n : keys) generation_[n] = static_cast<std::uint8_t>(generation);
    }

    // Times `ops` calls of `work(i)`.
    template <typename Work>
    void read_phase(const std::string& phase, std::size_t ops, Work work) {
        Result result;
        result.phase = phase;
        result.ops = ops;
        std::vector<float> latencies(ops);
        reset_peak_rss();
        const auto start = Clock::now();
        for (std::size_t i = 0; i < ops; i++) {
            const auto before = Clock::now();
            work(i);
            latencies[i] = std::chrono::duration<float, std::micro>(Clock::now() - before).count();
        }
        result.seconds = seconds_since(start);
        result.peak_rss = peak_rss_mb();
        set_percentiles(result, latencies);
        report(result);
    }

    void expect(bool condition, const char* what) const {
        if (!condition) {
            throw std::runtime_error(args_.engine + " " + payload_.name + ": wrong answer: " + what);
        }
    }

    // The database is reopened, so the engine's own cache starts empty, and then
    // warmed with unmeasured lookups. The OS page cache is not dropped.
    void reads() {
        sync_filesystem(dir_);
        const auto engine = open(Durability::Relaxed);
        std::string value;
        const std::size_t lookups = scaled(100'000, 100);
        for (const std::size_t n : random_keys(lookups, records_, 1)) {
            expect(engine->get(key_of(n), value), "warm-up read missed");
        }

        const std::vector<std::size_t> hits = random_keys(lookups, records_, 2);
        read_phase("read_hit", lookups, [&](std::size_t i) {
            expect(engine->get(key_of(hits[i]), value), "stored key not found");
            expect(value == values_.of(hits[i], 0), "wrong value");
        });

        const std::vector<std::size_t> misses = random_keys(lookups, records_, 3);
        read_phase("read_miss", lookups, [&](std::size_t i) {
            std::string key = key_of(misses[i]);
            key.back() = 'x'; // inside the key range, never stored
            expect(!engine->get(key, value), "found a key that was never stored");
        });

        const std::size_t scans = scaled(2000, 20);
        const std::vector<std::size_t> starts = random_keys(scans, records_ - SCAN_LENGTH, 4);
        read_phase("scan_100", scans, [&](std::size_t i) {
            std::size_t n = starts[i];
            engine->scan(key_of(n), key_of(n + SCAN_LENGTH), [&](std::string_view, std::string_view found) {
                expect(found == values_.of(n, 0), "wrong value in a scan");
                n++;
            });
            expect(n == starts[i] + SCAN_LENGTH, "scan returned the wrong number of records");
        });
    }

    // After all the writes: reopened, the database must hold the latest value of
    // every key checked.
    void verify() {
        const auto engine = open(Durability::Relaxed);
        std::string value;
        const auto check = [&](std::size_t n) {
            expect(engine->get(key_of(n), value), "key lost after the write phases");
            expect(value == values_.of(n, generation_[n]), "stale value after the write phases");
        };
        if (args_.verify_all) {
            for (std::size_t n = 0; n < records_; n++) check(n);
        } else {
            for (const std::size_t n : random_keys(std::min<std::size_t>(records_, 10'000), records_, 5)) check(n);
        }
    }

    const Args args_;
    const Payload payload_;
    const std::size_t records_;
    Values values_;
    std::vector<std::uint8_t> generation_;
    const fs::path dir_;
    Config config_;
};

// ---- summary ----

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> fields(1);
    for (const char c : line) {
        if (c == ',') fields.emplace_back();
        else if (c != '\r') fields.back() += c;
    }
    return fields;
}

std::string median(std::vector<double> values, int digits) {
    if (values.empty()) return "";
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    return number(values.size() % 2 ? values[middle] : (values[middle - 1] + values[middle]) / 2, digits);
}

int summarize() {
    std::string line;
    if (!std::getline(std::cin, line)) return 1;
    const std::vector<std::string> header = split(line);
    const auto column = [&](const std::string& name) {
        const auto found = std::find(header.begin(), header.end(), name);
        if (found == header.end()) throw std::runtime_error("missing column " + name);
        return static_cast<std::size_t>(found - header.begin());
    };
    const std::size_t repeat = column("repeat");
    const std::size_t measured = column("ops") + 1; // every column after `ops` is a measurement
    const std::size_t rate = column("ops_per_sec");

    std::vector<std::string> order; // groups, as first seen
    std::map<std::string, std::vector<std::vector<std::string>>> groups;
    while (std::getline(std::cin, line)) {
        const std::vector<std::string> fields = split(line);
        if (fields.size() != header.size()) continue; // cut short by a crash
        std::string key;
        for (std::size_t i = 0; i < measured; i++) {
            if (i != repeat) key += fields[i] + ",";
        }
        if (!groups.contains(key)) order.push_back(key);
        groups[key].push_back(fields);
    }

    for (std::size_t i = 0; i < measured; i++) {
        if (i != repeat) std::printf("%s,", header[i].c_str());
    }
    std::printf("repeats");
    for (std::size_t i = measured; i < header.size(); i++) {
        std::printf(",%s", header[i].c_str());
        if (i == rate) std::printf(",ops_per_sec_min,ops_per_sec_max");
    }
    std::printf("\n");

    for (const std::string& key : order) {
        const auto& rows = groups[key];
        std::printf("%s%zu", key.c_str(), rows.size());
        for (std::size_t i = measured; i < header.size(); i++) {
            std::vector<double> values;
            for (const auto& row : rows) {
                if (!row[i].empty()) values.push_back(std::stod(row[i]));
            }
            const int digits = header[i] == "seconds" || header[i] == "settle_seconds" ? 4 : 3;
            std::printf(",%s", median(values, digits).c_str());
            if (i == rate) {
                const auto [low, high] = std::minmax_element(values.begin(), values.end());
                std::printf(",%.1f,%.1f", *low, *high);
            }
        }
        std::printf("\n");
    }
    return 0;
}

Args parse(int argc, char** argv) {
    Args args;
    for (int i = 2; i < argc; i++) {
        const std::string name = argv[i];
        if (name == "--verify-all") {
            args.verify_all = true;
            continue;
        }
        if (i + 1 >= argc) throw std::runtime_error("missing value for " + name);
        const std::string value = argv[++i];
        if (name == "--engine") args.engine = value;
        else if (name == "--payload") args.payload = value;
        else if (name == "--dir") args.dir = value;
        else if (name == "--repeat") args.repeat = std::stoi(value);
        else if (name == "--scale") args.scale = std::stod(value);
        else if (name == "--cache-mb") args.cache_mb = std::stoull(value);
        else if (name == "--load-batch") args.load_batch = std::stoull(value);
        else if (name == "--threads") args.threads = std::stoull(value);
        else if (name == "--sqlite-page") args.sqlite_page = std::stoull(value);
        else throw std::runtime_error("unknown option " + name);
    }
    if (args.engine.empty() || args.payload.empty() || args.dir.empty()) {
        throw std::runtime_error("run needs --engine, --payload and --dir");
    }
    if (args.scale <= 0 || args.threads == 0 || args.cache_mb == 0) {
        throw std::runtime_error("--scale, --threads and --cache-mb must be positive");
    }
    return args;
}

} // namespace

int main(int argc, char** argv) {
    try {
        const std::string command = argc > 1 ? argv[1] : "";
        if (command == "header") {
            std::printf("%s\n", RAW_HEADER);
            return 0;
        }
        if (command == "summarize") return summarize();
        if (command == "run") {
            const Args args = parse(argc, argv);
            for (const Payload& payload : PAYLOADS) {
                if (args.payload == payload.name) {
                    Run(args, payload).all();
                    return 0;
                }
            }
            throw std::runtime_error("unknown payload: " + args.payload);
        }
        std::fprintf(stderr, "usage: epsbench run|header|summarize (see bench.cpp)\n");
        return 2;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
}
