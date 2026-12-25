#pragma once
#include "append.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <optional>
#include "../utils/crc32.hpp"
#include "../core/message.hpp"
#include <vector>

constexpr uint64_t WAL_MAGIC = 0x000057414C4C4F47ULL;
constexpr std::array<std::byte, 8> WAL_MAGIC_BYTES = std::bit_cast<std::array<std::byte, sizeof(uint64_t)>>(WAL_MAGIC);

enum SyncMode {
    EveryWrite,
    Batched
};

struct LogHeader {
    uint64_t magic = WAL_MAGIC;
    uint64_t record_length = 0; // payload byte length (or total frame length, pick one)
    uint64_t lsn = 0;
    uint32_t crc32 = 0;
    RecordType record_type = RecordType::Upsert;
    uint8_t reserved[3]{0, 0, 0};
};

struct LogRecord {
    LogHeader header;
    std::vector<std::byte> payload;
};

class Wal {
    public:
        uint64_t next_lsn = 1;
        SyncMode mode;
        std::vector<std::byte> buffer;
        std::optional<WalFile> log_file;

        Wal(const std::filesystem::path path, SyncMode mode=SyncMode::Batched) {
            this->mode=mode;
            this->log_file.emplace(path);
        };

        ~Wal() {
            if (buffer.size()>0) {
                sync();
            }
        }

        template <typename T>
        void append_bytes(std::vector<std::byte>& buffer, T value) {
            auto bytes = std::as_bytes(std::span{&value, 1});
            buffer.insert(buffer.end(), bytes.begin(), bytes.end());
        };

        void sync() {
            log_file->append(buffer);
            log_file->flush();
            buffer = {};
        }

        uint64_t upsert(std::vector<std::byte> key, std::vector<std::byte> value) {
            std::vector<std::byte> payload = get_payload(key, value);
            return append(RecordType::Upsert, payload);
        };

        uint64_t remove(std::vector<std::byte> key) {
            std::vector<std::byte> payload = get_payload(key, {});
            return append(RecordType::Delete, payload);
        };

        std::vector<Message> replay() {
            std::vector<std::byte> bytes = log_file->read();
            std::size_t offset = 0;
            std::vector<Message> messages;
            while (offset<bytes.size()) {
                LogRecord rec{};

                if (bytes.size()-offset < 32) {
                    std::cerr << "[Error] Buffer too small for Record header\n";
                    log_file->truncate(static_cast<off_t>(offset));
                    break;
                };

                std::array<std::byte, 32> raw{};
                std::memcpy(raw.data(), bytes.data()+offset, 32);
                rec.header = std::bit_cast<LogHeader>(raw);

                if (rec.header.magic!=WAL_MAGIC) {
                    std::cerr << "[Error] Invalid val record at\n" << next_lsn;
                    constexpr auto max_off = static_cast<std::size_t>(std::numeric_limits<off_t>::max());

                    if (offset > max_off) {
                        throw std::overflow_error("size_t value exceeds off_t::max()");
                    }
                    log_file->truncate(static_cast<off_t>(offset));
                    break;
                }
                uint32_t final_crc32 = rec.header.crc32;
                rec.header.crc32=0;
                uint32_t crc = compute_crc32(std::as_bytes(std::span{&rec.header, 1}));

                offset+=32;

                if (bytes.size()-offset<rec.header.record_length) {
                    std::cerr << "[Error] Payload too small for the length specified\n";
                    log_file->truncate(static_cast<off_t>(offset-32));
                    break;
                };

                rec.payload.resize(rec.header.record_length);
                std::memcpy(rec.payload.data(), bytes.data()+offset, rec.header.record_length);
                if (compute_crc32(rec.payload, crc)!= final_crc32) {
                    std::cerr << "[Error] Invalid or malicious payload\n";
                    log_file->truncate(static_cast<off_t>(offset-32));
                    break;
                };

                Payload load = read_payload(rec.payload);
                Message message = Message {
                    rec.header.record_type,
                    load.key,
                    load.value
                };
                messages.push_back(message);
                if (rec.header.lsn>=next_lsn) next_lsn=rec.header.lsn+1;
                offset+=rec.header.record_length;
            };
            return messages;
        };

    private:
        uint64_t append(RecordType type, std::vector<std::byte> payload) {
            const uint64_t lsn = next_lsn++;
            LogHeader header{WAL_MAGIC, static_cast<uint64_t>(payload.size()) // (explicitly narrows/converts size_t to a fixed 64-bit width so on-disk format doesn't vary across 32/64-bit targets
                , lsn
                , 0 // placeholder for crc32
                , type};
            uint32_t crc = compute_crc32(std::as_bytes(std::span{&header, 1}));
            crc = compute_crc32(payload, crc);
            header.crc32=crc;
            append_bytes(buffer, header);
            for (std::byte byte:payload) {
                append_bytes(buffer, byte);
            };
            if (this->mode==SyncMode::EveryWrite) {
                sync();
            } else {
                if (buffer.size()>65536) {
                    sync();
                };
            };
            return lsn;
        };
};
