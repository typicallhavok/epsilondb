// The interface the benchmark drives. Each engine is a thin wrapper over the
// library's ordinary API; the settings are in engine_<name>.cpp.
#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace epsbench {

// Relaxed: a commit returns once the OS has it (survives a process crash, not a
// power cut). Synced: a commit returns once it is on disk.
enum class Durability { Relaxed, Synced };

struct Config {
    std::string payload; // "small", "medium" or "large"
    std::size_t cache_bytes = 256 << 20;
    Durability durability = Durability::Relaxed;
    std::size_t sqlite_page = 4096;
    // SQLite only: combine concurrent puts into one transaction in the application.
    bool sqlite_app_batching = false;
};

struct Write {
    std::string key;
    std::string_view value;
};

using Visitor = std::function<void(std::string_view key, std::string_view value)>;

class Engine {
public:
    virtual ~Engine() = default;

    // One commit. Safe to call from several threads.
    virtual void put(std::string_view key, std::string_view value) = 0;
    // Several records, one commit.
    virtual void put_batch(std::span<const Write> writes) = 0;
    virtual bool get(std::string_view key, std::string& value) = 0;
    // Every record with begin <= key < end, in key order.
    virtual void scan(std::string_view begin, std::string_view end, const Visitor& visit) = 0;
    // Finishes the work the engine has put off: checkpoints, flushes, compactions.
    virtual void settle() = 0;
};

std::unique_ptr<Engine> open_epsilondb(const std::filesystem::path& dir, const Config& config);
std::unique_ptr<Engine> open_sqlite(const std::filesystem::path& dir, const Config& config);
std::unique_ptr<Engine> open_rocksdb(const std::filesystem::path& dir, const Config& config);

std::string sqlite_version_string();
std::string rocksdb_version_string();

} // namespace epsbench
