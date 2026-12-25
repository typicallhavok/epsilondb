#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

struct Payload {
    uint32_t key_length;
    std::vector<std::byte> key;
    std::vector<std::byte> value;
};

enum class RecordType : uint8_t {
    Upsert = 0x01,
    Delete = 0x02,
    FlushBegin = 0x03,
    FlushEnd = 0x04,
    Checkpoint = 0x05,
};

struct Message {
    RecordType type;
    std::vector<std::byte> key;
    std::vector<std::byte> value;
};

constexpr size_t uint32size = sizeof(uint32_t);

inline std::vector<std::byte> get_payload(const std::vector<std::byte> &key, const std::vector<std::byte> &value) {
    std::vector<std::byte> bytes(uint32size + key.size() + value.size());
    uint32_t key_length = key.size();
    std::memcpy(bytes.data(), &key_length, uint32size);
    std::memcpy(bytes.data()+uint32size, key.data(), key.size());
    if (!value.empty()) std::memcpy(bytes.data()+uint32size+key.size(), value.data(), value.size());
    return bytes;
};

inline Payload read_payload(std::span<const std::byte> buffer) {
    if (buffer.size() < uint32size) throw std::runtime_error("Invalid payload");

    Payload payload{};
    std::memcpy(&payload.key_length, buffer.data(), uint32size);

    if (buffer.size()-uint32size<payload.key_length) throw std::runtime_error("Invalid key in payload");

    payload.key.resize(payload.key_length);
    payload.value.resize(buffer.size()-payload.key_length-uint32size);
    std::memcpy(payload.key.data(), buffer.data()+uint32size, payload.key_length);
    std::memcpy(payload.value.data(), buffer.data()+uint32size+payload.key_length, buffer.size()-payload.key_length-uint32size);
    return payload;
};
