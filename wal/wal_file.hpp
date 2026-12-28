#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <system_error>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

// The log file grows by this much at a time, filled with zeros. A sync then has no new
// file size or blocks to record, which makes it about twice as fast on ext4.
constexpr std::uint64_t WAL_GROWTH = 1024 * 1024;

// Owns the log's file handle. end_ is where the next record goes; the file behind it
// holds zeros or records that are no longer wanted.
class WalFile {
public:
    explicit WalFile(const std::filesystem::path& path)
        : file_(::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644)) {
        if (file_ == -1) throw std::system_error(errno, std::generic_category(), "open the log");
        struct stat st{};
        if (::fstat(file_, &st) != 0) {
            ::close(file_);
            throw std::runtime_error("fstat failed");
        }
        end_ = allocated_ = static_cast<std::uint64_t>(st.st_size);
    }

    WalFile(const WalFile&) = delete;
    WalFile& operator=(const WalFile&) = delete;

    ~WalFile() {
        // Only tidiness: replay knows where the records end, so a failure does not matter.
        if (allocated_ > end_ && ::ftruncate(file_, static_cast<off_t>(end_)) != 0) {}
        ::close(file_);
    }

    // Hands the bytes to the OS, not yet to the disk.
    void append(std::span<const std::byte> bytes) {
        if (write_at(end_, bytes) != bytes.size()) throw std::runtime_error("Incomplete write to file");
        end_ += bytes.size();
        if (end_ > allocated_) {
            allocated_ = end_;
            grow();
        }
    }

    // Waits until what the OS holds is on disk. Safe while another thread appends.
    void sync_to_disk() {
        if (::fdatasync(file_) != 0) throw std::runtime_error("fdatasync failed");
    }

    // Durable when it returns, so that records cut off cannot come back.
    void truncate(std::uint64_t new_size) {
        if (::ftruncate(file_, static_cast<off_t>(new_size)) != 0) throw std::runtime_error("ftruncate failed");
        end_ = allocated_ = new_size;
        sync_to_disk();
    }

    // The next append writes over the file from its start.
    void rewind() { end_ = 0; }

    // Bytes up to where the next record goes.
    std::uint64_t size() const { return end_; }

    // The whole file.
    std::vector<std::byte> read() const {
        std::vector<std::byte> bytes(static_cast<std::size_t>(allocated_));
        std::size_t done = 0;
        while (done < bytes.size()) {
            const ssize_t count = ::pread(file_, bytes.data() + done, bytes.size() - done, static_cast<off_t>(done));
            if (count == -1 && errno == EINTR) continue;
            if (count <= 0) throw std::runtime_error("Incomplete read from file");
            done += static_cast<std::size_t>(count);
        }
        return bytes;
    }

private:
    // Returns how many bytes were written; less than all of them means an error.
    std::size_t write_at(std::uint64_t offset, std::span<const std::byte> bytes) {
        std::size_t done = 0;
        while (done < bytes.size()) {
            const ssize_t count =
                ::pwrite(file_, bytes.data() + done, bytes.size() - done, static_cast<off_t>(offset + done));
            if (count == -1 && errno == EINTR) continue;
            if (count <= 0) break;
            done += static_cast<std::size_t>(count);
        }
        return done;
    }

    // Zero-fills up to the next multiple of WAL_GROWTH. This only makes later syncs
    // cheaper, so when it fails (a full disk, say) the log carries on without it.
    void grow() {
        static constexpr std::array<std::byte, 64 * 1024> zeros{};
        const std::uint64_t target = (allocated_ / WAL_GROWTH + 1) * WAL_GROWTH;
        while (allocated_ < target) {
            const std::size_t length = std::min<std::uint64_t>(zeros.size(), target - allocated_);
            const std::size_t written = write_at(allocated_, std::span(zeros).first(length));
            allocated_ += written;
            if (written != length) return;
        }
    }

    int file_;
    std::uint64_t end_ = 0;       // where the next record goes
    std::uint64_t allocated_ = 0; // the file's size
};
