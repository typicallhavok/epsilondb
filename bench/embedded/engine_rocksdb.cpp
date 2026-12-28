// RocksDB (LSM tree), leveled compaction.
//
//   compression             none, on every level
//   memory                  cache budget = block cache + one memtable
//   write_buffer_size       64 MiB, its default (a quarter of the budget if less),
//                           like the 64 MiB log limit of the other two;
//                           max_write_buffer_number 2, so briefly one more
//   target_file_size_base   = write_buffer_size
//   max_bytes_for_level_base  4 x write_buffer_size (the default ratio)
//   max_background_jobs     4, the container's default CPU count
//   Bloom filter            10 bits per key
//   WriteOptions.sync       true when a commit must be durable, false otherwise
//                           (the WAL is on in both cases)
//   block size, I/O mode    defaults (4 KiB blocks, buffered I/O, no BlobDB)

#include <algorithm>
#include <stdexcept>
#include <rocksdb/cache.h>
#include <rocksdb/db.h>
#include <rocksdb/filter_policy.h>
#include <rocksdb/table.h>
#include <rocksdb/version.h>
#include <rocksdb/write_batch.h>

#include "engine.hpp"

namespace epsbench {
namespace {

rocksdb::Slice slice(std::string_view text) {
    return {text.data(), text.size()};
}

void check(const rocksdb::Status& status) {
    if (!status.ok()) throw std::runtime_error("rocksdb: " + status.ToString());
}

class RocksEngine : public Engine {
public:
    RocksEngine(const std::filesystem::path& dir, const Config& config) {
        const std::size_t write_buffer = std::min<std::size_t>(64 << 20, config.cache_bytes / 4);

        rocksdb::Options options;
        options.create_if_missing = true;
        options.compression = rocksdb::kNoCompression;
        options.bottommost_compression = rocksdb::kNoCompression;
        options.compression_per_level.clear();
        options.write_buffer_size = write_buffer;
        options.max_write_buffer_number = 2;
        options.target_file_size_base = write_buffer;
        options.max_bytes_for_level_base = 4 * write_buffer;
        options.max_background_jobs = 4;
        options.info_log_level = rocksdb::WARN_LEVEL; // keep the text log out of the size figures

        rocksdb::BlockBasedTableOptions table;
        table.block_cache = rocksdb::NewLRUCache(config.cache_bytes - write_buffer);
        table.filter_policy.reset(rocksdb::NewBloomFilterPolicy(10, false));
        options.table_factory.reset(rocksdb::NewBlockBasedTableFactory(table));

        write_.sync = config.durability == Durability::Synced;

        std::filesystem::create_directories(dir);
        rocksdb::DB* db = nullptr;
        check(rocksdb::DB::Open(options, dir.string(), &db));
        db_.reset(db);
    }

    ~RocksEngine() override {
        if (db_) db_->Close().PermitUncheckedError();
    }

    void put(std::string_view key, std::string_view value) override {
        check(db_->Put(write_, slice(key), slice(value)));
    }

    void put_batch(std::span<const Write> writes) override {
        rocksdb::WriteBatch batch;
        for (const Write& write : writes) check(batch.Put(slice(write.key), slice(write.value)));
        check(db_->Write(write_, &batch));
    }

    bool get(std::string_view key, std::string& value) override {
        const rocksdb::Status status = db_->Get(rocksdb::ReadOptions(), slice(key), &value);
        if (status.IsNotFound()) return false;
        check(status);
        return true;
    }

    void scan(std::string_view begin, std::string_view end, const Visitor& visit) override {
        const rocksdb::Slice upper = slice(end);
        rocksdb::ReadOptions options;
        options.iterate_upper_bound = &upper;
        const std::unique_ptr<rocksdb::Iterator> it(db_->NewIterator(options));
        for (it->Seek(slice(begin)); it->Valid(); it->Next()) {
            visit({it->key().data(), it->key().size()}, {it->value().data(), it->value().size()});
        }
        check(it->status());
    }

    void settle() override {
        check(db_->Flush(rocksdb::FlushOptions())); // waits for the flush
        check(db_->WaitForCompact(rocksdb::WaitForCompactOptions()));
    }

private:
    std::unique_ptr<rocksdb::DB> db_;
    rocksdb::WriteOptions write_;
};

} // namespace

std::unique_ptr<Engine> open_rocksdb(const std::filesystem::path& dir, const Config& config) {
    return std::make_unique<RocksEngine>(dir, config);
}

std::string rocksdb_version_string() {
    return std::to_string(ROCKSDB_MAJOR) + "." + std::to_string(ROCKSDB_MINOR) + "." + std::to_string(ROCKSDB_PATCH);
}

} // namespace epsbench
