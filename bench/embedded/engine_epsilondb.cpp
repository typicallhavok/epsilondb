// EpsilonDB (B-epsilon tree). Tree shape: the default (16 KiB pages) for 100 B and
// 1 KiB values, the "large" profile for 8 KiB, which the default does not take. The
// other settings, apart from the cache size and sync_writes, are the defaults
// (64 MiB log limit, Bloom filters on).

#include "db/db.hpp"
#include "engine.hpp"

namespace epsbench {
namespace {

Options options_for(const Config& config) {
    Options options = Options::profile(config.payload == "large" ? "large" : "medium");
    options.cache_bytes = config.cache_bytes;
    options.sync_writes = config.durability == Durability::Synced;
    return options;
}

class EpsilonEngine : public Engine {
public:
    EpsilonEngine(const std::filesystem::path& dir, const Config& config) : db_(dir, options_for(config)) {}

    void put(std::string_view key, std::string_view value) override {
        db_.put(to_bytes(key), to_bytes(value));
    }

    void put_batch(std::span<const Write> writes) override {
        std::uint64_t lsn = 0;
        for (const Write& write : writes) lsn = db_.put_async(to_bytes(write.key), to_bytes(write.value));
        db_.wait_durable(lsn);
    }

    bool get(std::string_view key, std::string& value) override {
        const auto found = db_.get(to_bytes(key));
        if (!found) return false;
        value.assign(to_view(*found));
        return true;
    }

    void scan(std::string_view begin, std::string_view end, const Visitor& visit) override {
        for (const auto& [key, value] : db_.range_scan(to_bytes(begin), to_bytes(end))) {
            visit(to_view(key), to_view(value));
        }
    }

    void settle() override {
        db_.checkpoint();
    }

private:
    DB db_;
};

} // namespace

std::unique_ptr<Engine> open_epsilondb(const std::filesystem::path& dir, const Config& config) {
    return std::make_unique<EpsilonEngine>(dir, config);
}

} // namespace epsbench
