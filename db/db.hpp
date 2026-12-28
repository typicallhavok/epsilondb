#pragma once

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "../core/bepsilon.hpp"
#include "../utils/locks.hpp"
#include "../wal/wal.hpp"

inline Bytes to_bytes(std::string_view text) {
    const auto bytes = std::as_bytes(std::span{text});
    return {bytes.begin(), bytes.end()};
}

inline std::string_view to_view(const Bytes& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// Keeps a second DB, in this process or another, out of the same directory.
class DirectoryLock {
public:
    explicit DirectoryLock(const std::filesystem::path& dir) {
        std::filesystem::create_directories(dir);
        file_ = ::open((dir / "LOCK").c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (file_ == -1) throw std::system_error(errno, std::generic_category(), "open lock file");
        if (::flock(file_, LOCK_EX | LOCK_NB) != 0) {
            ::close(file_);
            throw std::runtime_error("The database is already open: " + dir.string());
        }
    }

    DirectoryLock(const DirectoryLock&) = delete;
    DirectoryLock& operator=(const DirectoryLock&) = delete;

    ~DirectoryLock() {
        ::close(file_);
    }

private:
    int file_;
};

// A thread-safe key-value store: a Bε-tree on disk with a write-ahead log in front.
//
// Readers share the tree and a writer has it to itself. Writers wait for the disk
// outside that lock, so that one sync covers all of them (group commit). get can
// therefore see a write a moment before it is durable.
class DB {
    public:
        struct DeleteResult {
            bool existed;
            std::uint64_t lsn; // to pass to wait_durable; 0 if nothing was written
        };

        // `dir` holds the database files; it is created if it does not exist.
        explicit DB(const std::filesystem::path& dir, const Options& options = {})
            : lock_(dir), wal_(dir / "wal.log", SyncMode::Batched), tree_(dir / "data.edb", options) {
            sync_directory(dir); // so that newly created files survive a power cut
            for (const Message& message : wal_.replay()) {
                handle_message(message);
            }
        }

        ~DB() {
            try {
                checkpoint();
            } catch (const std::exception& error) {
                // Everything acknowledged is in the log and is replayed on the next open.
                std::cerr << "[Error] Checkpoint on close failed: " << error.what() << "\n";
            }
        }

        // The options in force: the tree's shape comes from the file once it exists.
        const Options& options() const { return tree_.options(); }

        // put and del return once the write is durable (or, without sync_writes, once
        // the OS has it). They throw std::invalid_argument if a key or value is too big.
        void put(const Bytes& key, const Bytes& value) {
            wait_durable(put_async(key, value));
        }

        void put(const std::string& key, const std::string& value) {
            put(to_bytes(key), to_bytes(value));
        }

        void del(const Bytes& key) {
            check_key(key);
            std::uint64_t lsn = 0;
            {
                std::lock_guard<RwLock> lock(mutex_);
                lsn = apply_delete(key);
            }
            wait_durable(lsn);
        }

        void del(const std::string& key) {
            del(to_bytes(key));
        }

        // The _async forms apply a write and return at once with its log number. Pass
        // the last one to wait_durable to make a whole batch durable with one wait.
        std::uint64_t put_async(const Bytes& key, const Bytes& value) {
            check_key(key);
            if (value.size() > options().max_value_size()) {
                throw std::invalid_argument("value is larger than " + std::to_string(options().max_value_size()) + " bytes");
            }
            std::lock_guard<RwLock> lock(mutex_);
            check_healthy();
            std::uint64_t lsn = 0;
            guard([&] {
                lsn = wal_.upsert(key, value);
                tree_.put(key, value);
                checkpoint_if_log_is_full();
            });
            return lsn;
        }

        // Writes nothing if the key is not there.
        DeleteResult del_async(const Bytes& key) {
            check_key(key);
            std::lock_guard<RwLock> lock(mutex_);
            check_healthy();
            if (!tree_.get(key)) return {false, 0};
            return {true, apply_delete(key)};
        }

        void wait_durable(std::uint64_t lsn) {
            if (lsn == 0) return;
            if (options().sync_writes) wal_.wait_durable(lsn);
            else wal_.write_out();
        }

        std::optional<Bytes> get(const Bytes& key) {
            std::shared_lock<RwLock> lock(mutex_);
            check_healthy();
            return tree_.get(key);
        }

        std::optional<Bytes> get(const std::string& key) {
            return get(to_bytes(key));
        }

        // The first `limit` pairs with begin_key <= key < end_key, in key order.
        std::map<Bytes, Bytes> range_scan(const Bytes& begin_key, const Bytes& end_key,
                                          std::size_t limit = std::numeric_limits<std::size_t>::max()) {
            std::shared_lock<RwLock> lock(mutex_);
            check_healthy();
            return tree_.range_scan(begin_key, end_key, limit);
        }

        // Folds the log into the tree and empties it.
        void checkpoint() {
            std::lock_guard<RwLock> lock(mutex_);
            check_healthy();
            guard([&] { checkpoint_locked(false); });
        }

        NodeStore::Stats stats() {
            std::shared_lock<RwLock> lock(mutex_);
            return tree_.stats();
        }

    private:
        void check_key(const Bytes& key) const {
            if (key.size() > options().max_key_size()) {
                throw std::invalid_argument("key is larger than " + std::to_string(options().max_key_size()) + " bytes");
            }
        }

        // A write that fails part way can leave the tree in memory half changed. Nothing
        // is read or written after that; reopening recovers from disk and the log.
        template <typename Work>
        void guard(Work work) {
            try {
                work();
            } catch (...) {
                broken_ = true;
                throw;
            }
        }

        void check_healthy() const {
            if (broken_) throw std::runtime_error("An earlier write failed; reopen the database");
        }

        std::uint64_t apply_delete(const Bytes& key) {
            check_healthy();
            std::uint64_t lsn = 0;
            guard([&] {
                lsn = wal_.remove(key);
                tree_.del(key);
                checkpoint_if_log_is_full();
            });
            return lsn;
        }

        void checkpoint_if_log_is_full() {
            if (wal_.log_size() > options().wal_limit_bytes) checkpoint_locked(true);
        }

        // A checkpoint that more writes will follow keeps the log's space for them;
        // one that was asked for, or taken on closing, gives it back.
        void checkpoint_locked(bool keep_log_space) {
            // The log must be complete on disk first: if clearing it below is lost in a
            // power cut, replaying all of it still ends at the newest values, while
            // replaying part of it would bring old ones back.
            wal_.sync();
            tree_.save();
            if (keep_log_space) wal_.recycle();
            else wal_.clear();
        }

        static void sync_directory(const std::filesystem::path& dir) {
            const int file = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (file == -1) return;
            ::fsync(file);
            ::close(file);
        }

        // Re-applies one logged record to the tree.
        void handle_message(const Message& message) {
            switch (message.type) {
                case RecordType::Upsert:
                    tree_.put(message.key, message.value);
                    break;
                case RecordType::Delete:
                    tree_.del(message.key);
                    break;
                case RecordType::FlushBegin:
                case RecordType::FlushEnd:
                case RecordType::Checkpoint:
                    break; // nothing to re-apply
            }
        }

        DirectoryLock lock_; // taken first, released last
        Wal wal_;
        BEpsilon tree_;
        RwLock mutex_;
        bool broken_ = false;
};
