#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <span>
#include <utility>
#include <vector>

#include "../core/message.hpp"
#include "../utils/crc32.hpp"
#include "wal_file.hpp"

constexpr std::uint64_t WAL_MAGIC = 0x000057414C4C4F47ULL;
constexpr std::size_t WAL_BATCH_LIMIT = 64 * 1024;

enum class SyncMode {
    EveryWrite,
    Batched
};

// On-disk record header, followed by `record_length` bytes of payload.
struct LogHeader {
    std::uint64_t magic = WAL_MAGIC;
    std::uint64_t record_length = 0; // payload bytes
    std::uint64_t lsn = 0;
    std::uint32_t crc32 = 0;         // over the header (with this field zero) and the payload
    RecordType record_type = RecordType::Upsert;
    std::uint8_t reserved[3]{0, 0, 0};
};
static_assert(sizeof(LogHeader) == 32, "LogHeader is part of the on-disk format");

class Wal {
public:
    explicit Wal(const std::filesystem::path& path, SyncMode mode = SyncMode::EveryWrite)
        : mode_(mode), file_(path) {}

    ~Wal() {
        if (!buffer_.empty()) sync();
    }

    void clear() {
        buffer_.clear();
        file_.truncate(0);
    }

    std::uint64_t upsert(const Bytes& key, const Bytes& value) {
        return append(RecordType::Upsert, get_payload(key, value));
    }

    std::uint64_t remove(const Bytes& key) {
        return append(RecordType::Delete, get_payload(key, {}));
    }

    void sync() {
        file_.append(buffer_);
        file_.flush();
        buffer_.clear();
    }

    uint64_t log_size() {
        return file_.size()+buffer_.size();
    }

    std::vector<Message> decode_messages(Bytes bytes) {
        std::vector<Message> messages;
        std::size_t offset = 0;

        while (offset < bytes.size()) {
            if (bytes.size() - offset < sizeof(LogHeader)) {
                discard_from(offset, "Incomplete record header");
                break;
            }

            LogHeader header;
            std::memcpy(&header, bytes.data() + offset, sizeof(LogHeader));
            if (header.magic != WAL_MAGIC) {
                discard_from(offset, "Bad record magic");
                break;
            }

            const std::size_t payload_offset = offset + sizeof(LogHeader);
            if (bytes.size() - payload_offset < header.record_length) {
                discard_from(offset, "Incomplete payload");
                break;
            }

            const auto payload = std::span{bytes}.subspan(payload_offset, header.record_length);
            if (checksum(header, payload) != header.crc32) {
                discard_from(offset, "Checksum mismatch");
                break;
            }

            Payload record = read_payload(payload);
            messages.push_back({header.record_type, std::move(record.key), std::move(record.value)});
            next_lsn_ = std::max(next_lsn_, header.lsn + 1);
            offset = payload_offset + header.record_length;
        }
        return messages;
    }

    // Returns every intact record. The log is cut at the first damaged one.
    std::vector<Message> replay() {
        const Bytes bytes = file_.read();
        return decode_messages(bytes);
    }

private:
    static std::uint32_t checksum(LogHeader header, std::span<const std::byte> payload) {
        header.crc32 = 0;
        return compute_crc32(payload, compute_crc32(std::as_bytes(std::span{&header, 1})));
    }

    void discard_from(std::size_t offset, const char* reason) {
        std::cerr << "[Error] " << reason << " at byte " << offset << " of the WAL, discarding the rest\n";
        file_.truncate(static_cast<off_t>(offset));
    }

    std::uint64_t append(RecordType type, const Bytes& payload) {
        const std::uint64_t lsn = next_lsn_++;
        LogHeader header{WAL_MAGIC, payload.size(), lsn, 0, type};
        header.crc32 = checksum(header, payload);

        const auto header_bytes = std::as_bytes(std::span{&header, 1});
        buffer_.insert(buffer_.end(), header_bytes.begin(), header_bytes.end());
        buffer_.insert(buffer_.end(), payload.begin(), payload.end());

        if (mode_ == SyncMode::EveryWrite || buffer_.size() > WAL_BATCH_LIMIT) sync();
        return lsn;
    }

    SyncMode mode_;
    WalFile file_;
    Bytes buffer_;
    std::uint64_t next_lsn_ = 1;
};
