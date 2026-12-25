#pragma once

#include <cstddef>
#include <filesystem>
#include <cstdio>
#include <unistd.h>
#include <span>
#include <sys/stat.h>
#include <vector>

class WalFile {
    public:
        WalFile(const std::filesystem::path& path, const char *mode="a+") {
            log_file = fopen(path.string().c_str(), mode);
            if (!log_file) {
                throw std::runtime_error("Failed to open file");
            }
        }

        WalFile(const WalFile&) = delete;
        WalFile& operator=(const WalFile&) = delete;

        ~WalFile() {
            if (log_file) fclose(log_file);
        };

        void append(std::span<const std::byte> bytes) {
            std::size_t written = fwrite(bytes.data(), sizeof(std::byte), bytes.size(), log_file);
            if (written != bytes.size()) {
                throw std::runtime_error("Incomplete write to file");
            }
        }

        void flush() {
            if (std::fflush(log_file) != 0) {
                throw std::runtime_error("fflush failed");
            }
            int fd = ::fileno(log_file);
            if (fd == -1 || ::fdatasync(fd) != 0) {
                throw std::runtime_error("fdatasync failed");
            }
        }

        void truncate(off_t new_size) {
            if (ftruncate(fileno(log_file), new_size) != 0) {
                throw std::runtime_error("ftruncate failed");
            }
        }

        std::vector<std::byte> read() {
            struct stat st;
            if (fstat(fileno(log_file), &st) != 0) {
                throw std::runtime_error("fstat failed");
            }

            size_t f_size = static_cast<std::size_t>(st.st_size);
            std::vector<std::byte> buffer(f_size);
            if (fseek(log_file, 0, 0)==0) {
                fread(buffer.data(), sizeof(std::byte), f_size, log_file);
                return buffer;
            } else {
                throw std::runtime_error("fseek failed");
            };
        };

    private:
        FILE *log_file;
};


// inline bool append_bytes(const std::string& path, const std::vector<uint8_t>& data) {
//     std::ofstream file(path, std::ios::binary | std::ios::app);
//     if (!file) {
//         return false;
//     }

//     file.write(reinterpret_cast<const char*>(data.data()),
//                static_cast<std::streamsize>(data.size()));
//     file.flush();

//     return static_cast<bool>(file);
// }
