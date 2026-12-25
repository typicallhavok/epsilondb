#include <filesystem>
#include "wal.cpp"
#include <iostream>
#include <unistd.h>
#include <vector>

template <typename T>
void append_number(std::vector<std::byte>& buffer, T value) {
    auto bytes = std::as_bytes(std::span{&value, 1});

    buffer.insert(buffer.end(), bytes.begin(), bytes.end());
}

int main() {
    std::string pathnme = "/mnt/d/projs/epsilondb/tests/wal.log";
    std::filesystem::path path(pathnme);
    Wal wal = Wal(path, SyncMode::EveryWrite);
    std::vector<std::byte> payload = {
            std::byte{0x74}, std::byte{0x65}, std::byte{0x73}, std::byte{0x74}
        };
    wal.replay();
    // wal.append(RecordType::Upsert, payload);
    // wal.append(RecordType::Upsert, payload);
    // wal.append(RecordType::Upsert, payload);
    std::cout<<wal.upsert(payload,payload);

};
