#pragma once

#include "../core/bepsilon.hpp"
#include "../wal/wal.hpp"
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class DB {
    public:
        // `dir` holds the database files; it is created if it does not exist.
        explicit DB(const std::filesystem::path& dir) : wal_(prepare_log_path(dir), SyncMode::EveryWrite), tree_(dir/"data.edb") {
            std::vector<Message> replay_messages = wal_.replay();
            for (Message message: replay_messages) {
                handle_message(message);
            };
        };

        ~DB() {
            tree_.save();
        }

        void put(const Bytes &key, const Bytes &value) {
            wal_.upsert(key, value);
            tree_.put(key, value);
        };

        void put(std::string key, std::string value) {
            put(to_byte_vector(key), to_byte_vector(value));
        };

        void del(const Bytes &key) {
            wal_.remove(key);
            tree_.del(key);
        };

        void del(std::string key) {
            auto span_key = std::as_bytes(std::span{key});
            const auto bkey = Bytes(span_key.begin(), span_key.end());
            wal_.remove(bkey);
            tree_.del(bkey);
        }

        std::optional<Bytes> get(const Bytes& key) {
            return tree_.get(key);
        };

        std::optional<Bytes> get(std::string key) {
            auto span_key = std::as_bytes(std::span{key});
            const auto bkey = Bytes(span_key.begin(), span_key.end());
            return tree_.get(bkey);
        };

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

        void handle_message(Message message) {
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
                    break; //logs
            };
        }

        Wal wal_;
        BEpsilon tree_;

};
