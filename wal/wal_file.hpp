#pragma once

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <vector>

// Owns the log's file handle.
class WalFile {
public:
    explicit WalFile(const std::filesystem::path& path, const char* mode = "a+")
        : file_(std::fopen(path.string().c_str(), mode)) {
        if (!file_) throw std::runtime_error("Failed to open file");
    }

    WalFile(const WalFile&) = delete;
    WalFile& operator=(const WalFile&) = delete;

    ~WalFile() {
        std::fclose(file_);
    }

    void append(std::span<const std::byte> bytes) {
        if (std::fwrite(bytes.data(), 1, bytes.size(), file_) != bytes.size()) {
            throw std::runtime_error("Incomplete write to file");
        }
    }

    // Makes everything appended so far durable.
    void flush() {
        if (std::fflush(file_) != 0) throw std::runtime_error("fflush failed");
        if (::fdatasync(::fileno(file_)) != 0) throw std::runtime_error("fdatasync failed");
    }

    void truncate(off_t new_size) {
        if (::ftruncate(::fileno(file_), new_size) != 0) throw std::runtime_error("ftruncate failed");
    }

    std::uint64_t size() const {
        std::fflush(file_);

        struct stat st{};
        if (::fstat(::fileno(file_), &st) != 0) {
            throw std::runtime_error("fstat failed");
        }
        return static_cast<std::uint64_t>(st.st_size);
    }

    std::vector<std::byte> read() {
        struct stat st;
        if (::fstat(::fileno(file_), &st) != 0) throw std::runtime_error("fstat failed");
        if (std::fseek(file_, 0, SEEK_SET) != 0) throw std::runtime_error("fseek failed");

        std::vector<std::byte> bytes(static_cast<std::size_t>(st.st_size));
        if (std::fread(bytes.data(), 1, bytes.size(), file_) != bytes.size()) {
            throw std::runtime_error("Incomplete read from file");
        }
        return bytes;
    }

private:
    std::FILE* file_;
};
