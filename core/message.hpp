#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <vector>

using Bytes = std::vector<std::byte>;

enum class RecordType : std::uint8_t {
    Upsert = 0x01,
    Delete = 0x02,
    FlushBegin = 0x03,
    FlushEnd = 0x04,
    Checkpoint = 0x05,
};

struct Message {
    RecordType type;
    Bytes key;
    Bytes value;
};

// Encoded form of a key and value: [u32 key length][key][value]
struct Payload {
    std::uint32_t key_length;
    Bytes key;
    Bytes value;
};

constexpr std::size_t KEY_LENGTH_SIZE = sizeof(std::uint32_t);

// Bytes a message takes in an encoded node: type, two u32 lengths, key and value.
inline std::size_t get_message_size(const Message& message) {
    return sizeof(RecordType) + 2 * sizeof(std::uint32_t) + message.key.size() + message.value.size();
}

inline Bytes get_payload(const Bytes& key, const Bytes& value) {
    Bytes bytes(KEY_LENGTH_SIZE);
    const std::uint32_t key_length = key.size();
    std::memcpy(bytes.data(), &key_length, KEY_LENGTH_SIZE);
    bytes.insert(bytes.end(), key.begin(), key.end());
    bytes.insert(bytes.end(), value.begin(), value.end());
    return bytes;
}

inline Payload read_payload(std::span<const std::byte> buffer) {
    if (buffer.size() < KEY_LENGTH_SIZE) throw std::runtime_error("Invalid payload");

    Payload payload{};
    std::memcpy(&payload.key_length, buffer.data(), KEY_LENGTH_SIZE);

    const auto body = buffer.subspan(KEY_LENGTH_SIZE);
    if (body.size() < payload.key_length) throw std::runtime_error("Invalid key in payload");

    const auto key = body.first(payload.key_length);
    const auto value = body.subspan(payload.key_length);
    payload.key.assign(key.begin(), key.end());
    payload.value.assign(value.begin(), value.end());
    return payload;
}
