#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <utility>

#include "../core/node.hpp"
#include "../utils/crc32.hpp"
#include "codec.hpp"

// Layout of an encoded node:
//   header:   magic u32 | crc32 u32 | length u32 | page_id u64 | height u64
//   leaf:     entry count u32, then per entry:   klen u32 | vlen u32 | key | value
//   internal: pivot count u32, then per pivot:   klen u32 | key
//             child count u32, then per child:   page_id u64
//             message count u32, then per message: type u8 | klen u32 | vlen u32 | key | value
// `length` is the size of the whole encoding, so a page may be padded after it.
// `crc32` covers those `length` bytes, with the crc32 field itself counted as zero.

constexpr std::uint32_t NODE_MAGIC = 0x45444F4E; // "NODE" in the file
constexpr std::size_t NODE_CRC_OFFSET = 4;
constexpr std::size_t NODE_LENGTH_OFFSET = 8;
constexpr std::size_t NODE_HEADER_SIZE = 28;

inline std::uint32_t node_checksum(std::span<const std::byte> bytes) {
    const std::byte zero[sizeof(std::uint32_t)]{};
    std::uint32_t crc = compute_crc32(bytes.first(NODE_CRC_OFFSET));
    crc = compute_crc32(zero, crc);
    return compute_crc32(bytes.subspan(NODE_CRC_OFFSET + sizeof(zero)), crc);
}

inline void append_key_value(Bytes& out, const Bytes& key, const Bytes& value) {
    append_int<std::uint32_t>(out, key.size());
    append_int<std::uint32_t>(out, value.size());
    out.insert(out.end(), key.begin(), key.end());
    out.insert(out.end(), value.begin(), value.end());
}

inline std::pair<Bytes, Bytes> read_key_value(std::span<const std::byte> in, std::size_t& offset) {
    const auto key_length = read_int<std::uint32_t>(in, offset);
    const auto value_length = read_int<std::uint32_t>(in, offset);
    Bytes key = read_bytes(in, offset, key_length);
    Bytes value = read_bytes(in, offset, value_length);
    return {std::move(key), std::move(value)};
}

// The length of encode_node(node), worked out without building it.
// The cost depends on the number of pivots only, not on the entries or messages.
inline std::size_t encoded_size(const Node& node) {
    constexpr std::size_t COUNT = sizeof(std::uint32_t);
    if (node.height == 0) return NODE_HEADER_SIZE + COUNT + node.entry_bytes;

    std::size_t size = NODE_HEADER_SIZE + 3 * COUNT + node.children.size() * sizeof(PageId) + node.buffer_bytes;
    for (const Bytes& pivot : node.pivots) size += COUNT + pivot.size();
    return size;
}

inline Bytes encode_node(const Node& node) {
    Bytes out;
    out.reserve(encoded_size(node));
    append_int<std::uint32_t>(out, NODE_MAGIC);
    append_int<std::uint32_t>(out, 0); // crc32, filled in below
    append_int<std::uint32_t>(out, 0); // length, filled in below
    append_int<std::uint64_t>(out, node.page_id);
    append_int<std::uint64_t>(out, node.height);

    if (node.height == 0) {
        append_int<std::uint32_t>(out, node.entries.size());
        for (const auto& [key, value] : node.entries) append_key_value(out, key, value);
    } else {
        append_int<std::uint32_t>(out, node.pivots.size());
        for (const Bytes& pivot : node.pivots) {
            append_int<std::uint32_t>(out, pivot.size());
            out.insert(out.end(), pivot.begin(), pivot.end());
        }

        append_int<std::uint32_t>(out, node.children.size());
        for (const PageId child : node.children) append_int<std::uint64_t>(out, child);

        append_int<std::uint32_t>(out, node.buffer.size());
        for (const auto& [key, message] : node.buffer) {
            append_int<std::uint8_t>(out, static_cast<std::uint8_t>(message.type));
            append_key_value(out, key, message.value);
        }
    }

    assert(out.size() == encoded_size(node)); // catches a byte count that has drifted
    const std::uint32_t length = out.size();
    std::memcpy(out.data() + NODE_LENGTH_OFFSET, &length, sizeof(length));
    const std::uint32_t crc = node_checksum(out);
    std::memcpy(out.data() + NODE_CRC_OFFSET, &crc, sizeof(crc));
    return out;
}

// Returns the encoded node at the start of `page`, after checking its magic, length
// and checksum. Throws std::runtime_error if it is not intact.
inline std::span<const std::byte> check_node(std::span<const std::byte> page) {
    std::size_t offset = 0;
    if (read_int<std::uint32_t>(page, offset) != NODE_MAGIC) throw std::runtime_error("Not a node page");
    const auto crc = read_int<std::uint32_t>(page, offset);
    const auto length = read_int<std::uint32_t>(page, offset);
    if (length < NODE_HEADER_SIZE || length > page.size()) throw std::runtime_error("Bad node length");

    const auto in = page.first(length);
    if (node_checksum(in) != crc) throw std::runtime_error("Node checksum mismatch");
    return in;
}

// A part of an encoded leaf, read in place.
inline std::span<const std::byte> view_bytes(std::span<const std::byte> in, std::size_t& offset, std::size_t count) {
    if (offset > in.size() || in.size() - offset < count) throw std::runtime_error("Unexpected end of data");
    const auto part = in.subspan(offset, count);
    offset += count;
    return part;
}

// Calls visit(key, value) for the entries of a leaf that check_node has returned, in
// key order, until it returns false. Nothing is copied.
template <typename Visit>
void visit_leaf_entries(std::span<const std::byte> in, Visit visit) {
    std::size_t offset = NODE_HEADER_SIZE;
    const auto count = read_int<std::uint32_t>(in, offset);
    for (std::uint32_t i = 0; i < count; i++) {
        const auto key_length = read_int<std::uint32_t>(in, offset);
        const auto value_length = read_int<std::uint32_t>(in, offset);
        const auto key = view_bytes(in, offset, key_length);
        const auto value = view_bytes(in, offset, value_length);
        if (!visit(key, value)) return;
    }
}

// Throws std::runtime_error if `page` does not hold an intact node.
inline std::shared_ptr<Node> decode_node(std::span<const std::byte> page) {
    const auto in = check_node(page);
    std::size_t offset = NODE_LENGTH_OFFSET + sizeof(std::uint32_t);

    const auto page_id = read_int<std::uint64_t>(in, offset);
    const auto height = read_int<std::uint64_t>(in, offset);
    auto node = std::make_shared<Node>(page_id, height);

    if (height == 0) {
        const auto count = read_int<std::uint32_t>(in, offset);
        for (std::uint32_t i = 0; i < count; i++) {
            auto [key, value] = read_key_value(in, offset);
            node->set_entry(std::move(key), std::move(value));
        }
    } else {
        const auto pivot_count = read_int<std::uint32_t>(in, offset);
        for (std::uint32_t i = 0; i < pivot_count; i++) {
            const auto size = read_int<std::uint32_t>(in, offset);
            node->pivots.push_back(read_bytes(in, offset, size));
        }

        const auto child_count = read_int<std::uint32_t>(in, offset);
        if (child_count != pivot_count + 1) throw std::runtime_error("Pivot and child counts do not match");
        for (std::uint32_t i = 0; i < child_count; i++) {
            node->children.push_back(read_int<std::uint64_t>(in, offset));
        }

        const auto message_count = read_int<std::uint32_t>(in, offset);
        for (std::uint32_t i = 0; i < message_count; i++) {
            const auto type = static_cast<RecordType>(read_int<std::uint8_t>(in, offset));
            if (type != RecordType::Upsert && type != RecordType::Delete) {
                throw std::runtime_error("Unknown message type");
            }
            auto [key, value] = read_key_value(in, offset);
            node->add_message(Message{type, std::move(key), std::move(value)});
        }
    }

    if (offset != in.size()) throw std::runtime_error("Unused bytes in node page");
    return node;
}
