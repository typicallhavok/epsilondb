#pragma once

#include "../core/bepsilon.hpp"
#include "../wal/wal.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

constexpr uint64_t MAX_WAL_SIZE = 1ULL << 22;
constexpr uint MAX_KEY_SIZE = 128;
constexpr uint MAX_VALUE_SIZE = 1024;

class DB {
    public:
        // `dir` holds the database files; it is created if it does not exist.
        explicit DB(const std::filesystem::path& dir)
            : wal_(prepare_log_path(dir), SyncMode::EveryWrite), tree_(dir / "data.edb") {
            for (const Message& message : wal_.replay()) {
                handle_message(message);
            }
        }

        ~DB() {
            checkpoint();
        }

        void put(const Bytes& key, const Bytes& value) {
            if (key.size()>MAX_KEY_SIZE || value.size()>MAX_VALUE_SIZE) {
                std::cerr << "[Error] Payload too large";
                return;
            }
            wal_.upsert(key, value);
            tree_.put(key, value);
            if (wal_.log_size()>MAX_WAL_SIZE) {
                checkpoint();
            }
        }

        void put(const std::string& key, const std::string& value) {
            put(to_byte_vector(key), to_byte_vector(value));
        }

        void del(const Bytes& key) {
            if (key.size()>MAX_KEY_SIZE) {
                std::cerr << "[Error] Payload too large";
                return;
            }
            wal_.remove(key);
            tree_.del(key);
            if (wal_.log_size()>MAX_WAL_SIZE) {
                checkpoint();
            }
        }

        std::map<Bytes, Bytes> range_scan(const Bytes& begin_key, const Bytes& end_key) {
            return tree_.range_scan(begin_key, end_key);
        }

        void del(const std::string& key) {
            del(to_byte_vector(key));
        }

        std::optional<Bytes> get(const Bytes& key) {
            return tree_.get(key);
        }

        std::optional<Bytes> get(const std::string& key) {
            return get(to_byte_vector(key));
        }

        void checkpoint() {
            tree_.save();
            wal_.clear();
        }

    private:
        // Runs before wal_ is built, so the directory exists when the log is opened.
        static std::filesystem::path prepare_log_path(const std::filesystem::path& dir) {
            std::filesystem::create_directories(dir);
            return dir / "wal.log";
        }

        static Bytes to_byte_vector(std::string_view str) {
            const auto bytes = std::as_bytes(std::span{str});
            return {bytes.begin(), bytes.end()};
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
                    wal_.sync();
                    break;
                case RecordType::FlushEnd:
                case RecordType::Checkpoint:
                    break; // nothing to re-apply
            }
        }

        Wal wal_;
        BEpsilon tree_;
};
