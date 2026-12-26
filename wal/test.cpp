#include <iostream>

#include "wal.hpp"

int main() {
    Wal wal("/mnt/d/projs/epsilondb/tests/wal.log", SyncMode::EveryWrite);
    const Bytes payload = {std::byte{0x74}, std::byte{0x65}, std::byte{0x73}, std::byte{0x74}};
    wal.replay();
    std::cout << wal.upsert(payload, payload);
}
