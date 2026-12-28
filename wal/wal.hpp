#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <span>
#include <stdexcept>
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

// The records at the start of the file, with numbers that follow on from each other,
// are the log. Whatever comes after them is zeros, or records from before the file was
// last recycled.
//
// Appending, syncing, clearing and recycling are safe to call from several threads.
// replay() is not: it runs while the database is being opened, and before anything is
// appended to a log that is already there.
class Wal {
public:
    explicit Wal(const std::filesystem::path& path, SyncMode mode = SyncMode::EveryWrite)
        : mode_(mode), file_(path) {}

    ~Wal() {
        try {
            if (synced_lsn_ + 1 < next_lsn_) sync();
        } catch (const std::exception& error) {
            std::cerr << "[Error] The WAL could not be synced on close: " << error.what() << "\n";
        }
    }

    // Only for after everything in the log has been saved elsewhere, so it also
    // counts as durable from here on.
    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        buffer_.clear();
        file_.truncate(0);
        synced_lsn_ = next_lsn_ - 1;
        synced_.notify_all();
    }

    // Like clear, but keeps the file's space: the records to come are written over the
    // old ones, which spares the disk the work of growing the file again.
    void recycle() {
        std::lock_guard<std::mutex> lock(mutex_);
        check_usable();
        buffer_.clear();
        file_.rewind();
        // Carries the numbering over to the next open. Everything left behind it has a
        // lower number, so it can never be read as part of the log.
        buffer_record(RecordType::Checkpoint, get_payload({}, {}));
        sync_locked();
    }

    std::uint64_t upsert(const Bytes& key, const Bytes& value) {
        return append(RecordType::Upsert, get_payload(key, value));
    }

    std::uint64_t remove(const Bytes& key) {
        return append(RecordType::Delete, get_payload(key, {}));
    }

    void sync() {
        std::lock_guard<std::mutex> lock(mutex_);
        sync_locked();
    }

    // Returns once the record `lsn` is on disk. One caller at a time syncs, and that
    // one sync covers every record appended before it, whoever is waiting for it.
    void wait_durable(std::uint64_t lsn) {
        std::unique_lock<std::mutex> lock(mutex_);
        while (synced_lsn_ < lsn) {
            check_usable();
            if (syncing_) {
                synced_.wait(lock);
                continue;
            }

            syncing_ = true;
            const std::uint64_t latest = next_lsn_ - 1;
            try {
                write_buffer();
                lock.unlock(); // appends carry on while the disk is busy
                file_.sync_to_disk();
                lock.lock();
            } catch (...) {
                if (!lock.owns_lock()) lock.lock();
                failed_ = true; // a later sync could succeed and still have lost these
                syncing_ = false;
                synced_.notify_all();
                throw;
            }
            synced_lsn_ = std::max(synced_lsn_, latest); // clear() may have got further
            syncing_ = false;
            synced_.notify_all();
        }
    }

    // Hands buffered records to the OS without waiting for the disk.
    void write_out() {
        std::lock_guard<std::mutex> lock(mutex_);
        write_buffer();
    }

    std::uint64_t log_size() {
        std::lock_guard<std::mutex> lock(mutex_);
        return file_.size() + buffer_.size();
    }

    std::vector<Message> decode_messages(Bytes bytes) {
        std::vector<Message> messages;
        std::size_t offset = 0;
        std::uint64_t expected = 0; // the next record's number; 0 before the first

        while (offset < bytes.size()) {
            if (bytes.size() - offset < sizeof(LogHeader)) {
                report_end(bytes, offset, "Incomplete record header");
                break;
            }

            LogHeader header;
            std::memcpy(&header, bytes.data() + offset, sizeof(LogHeader));
            if (header.magic != WAL_MAGIC) {
                report_end(bytes, offset, "Bad record magic");
                break;
            }

            const std::size_t payload_offset = offset + sizeof(LogHeader);
            if (bytes.size() - payload_offset < header.record_length) {
                report_end(bytes, offset, "Incomplete payload");
                break;
            }

            const auto payload = std::span{bytes}.subspan(payload_offset, header.record_length);
            if (checksum(header, payload) != header.crc32) {
                report_end(bytes, offset, "Checksum mismatch");
                break;
            }

            // Intact, but left over from before the log was last recycled.
            if (expected != 0 && header.lsn != expected) break;
            expected = header.lsn + 1;

            if (header.record_type != RecordType::Checkpoint) {
                Payload record = read_payload(payload);
                messages.push_back({header.record_type, std::move(record.key), std::move(record.value)});
            }
            next_lsn_ = std::max(next_lsn_, header.lsn + 1);
            offset = payload_offset + header.record_length;
        }
        // Cuts off what is not part of the log, so that none of it can ever follow on
        // from records appended from here.
        if (offset < bytes.size()) file_.truncate(offset);
        return messages;
    }

    // Returns every record of the log. The file is cut where the log ends.
    std::vector<Message> replay() {
        const Bytes bytes = file_.read();
        return decode_messages(bytes);
    }

private:
    static std::uint32_t checksum(LogHeader header, std::span<const std::byte> payload) {
        header.crc32 = 0;
        return compute_crc32(payload, compute_crc32(std::as_bytes(std::span{&header, 1})));
    }

    // Reports why the log ends at `offset`, unless only zeros follow. After a crash
    // this is normal: a record half written, or what was left in recycled space.
    static void report_end(std::span<const std::byte> bytes, std::size_t offset, const char* reason) {
        const auto rest = bytes.subspan(offset);
        if (std::ranges::all_of(rest, [](std::byte b) { return b == std::byte{0}; })) return;
        std::cerr << "[Warning] The WAL ends at byte " << offset << " (" << reason << "); the rest is discarded\n";
    }

    // After a failed write the file may end in half a record. Anything appended
    // behind it would be lost on replay, so nothing more is accepted.
    void check_usable() const {
        if (failed_) throw std::runtime_error("The WAL could not be written; reopen the database");
    }

    void write_buffer() {
        check_usable();
        try {
            file_.append(buffer_);
        } catch (...) {
            failed_ = true;
            throw;
        }
        buffer_.clear();
    }

    void sync_locked() {
        write_buffer();
        try {
            file_.sync_to_disk();
        } catch (...) {
            failed_ = true;
            throw;
        }
        synced_lsn_ = next_lsn_ - 1;
        synced_.notify_all();
    }

    std::uint64_t append(RecordType type, const Bytes& payload) {
        std::lock_guard<std::mutex> lock(mutex_);
        check_usable();
        const std::uint64_t lsn = buffer_record(type, payload);

        if (mode_ == SyncMode::EveryWrite) sync_locked();
        // Keeps the buffer small. Durability is left to wait_durable and sync.
        else if (buffer_.size() > WAL_BATCH_LIMIT) write_buffer();
        return lsn;
    }

    // Gives the record the next number and adds it to the buffer.
    std::uint64_t buffer_record(RecordType type, const Bytes& payload) {
        const std::uint64_t lsn = next_lsn_++;
        LogHeader header{WAL_MAGIC, payload.size(), lsn, 0, type};
        header.crc32 = checksum(header, payload);

        const auto header_bytes = std::as_bytes(std::span{&header, 1});
        buffer_.insert(buffer_.end(), header_bytes.begin(), header_bytes.end());
        buffer_.insert(buffer_.end(), payload.begin(), payload.end());
        return lsn;
    }

    SyncMode mode_;
    WalFile file_;
    Bytes buffer_;
    std::uint64_t next_lsn_ = 1;

    std::mutex mutex_; // guards everything above and below
    std::condition_variable synced_; // signalled when synced_lsn_ rises or a sync ends
    std::uint64_t synced_lsn_ = 0;   // records up to here are on disk
    bool syncing_ = false;
    bool failed_ = false;
};
