#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <type_traits>

#include "../core/message.hpp"

// Integers are stored in the machine's byte order (little-endian on x86).
// Always name the width, e.g. append_int<std::uint32_t>(out, n): it is part of the file format.

// Appends `value` to the end of `out`.
template <std::unsigned_integral T>
void append_int(Bytes& out, std::type_identity_t<T> value) {
    const auto bytes = std::as_bytes(std::span{&value, 1});
    out.insert(out.end(), bytes.begin(), bytes.end());
}

// Reads a T at `offset` and moves `offset` past it. Throws if `in` is too short.
template <std::unsigned_integral T>
T read_int(std::span<const std::byte> in, std::size_t& offset) {
    if (offset > in.size() || in.size() - offset < sizeof(T)) {
        throw std::runtime_error("Unexpected end of data");
    }
    T value;
    std::memcpy(&value, in.data() + offset, sizeof(T));
    offset += sizeof(T);
    return value;
}

// Reads `count` raw bytes at `offset` and moves `offset` past them. Throws if `in` is too short.
inline Bytes read_bytes(std::span<const std::byte> in, std::size_t& offset, std::size_t count) {
    if (offset > in.size() || in.size() - offset < count) {
        throw std::runtime_error("Unexpected end of data");
    }
    const auto part = in.subspan(offset, count);
    offset += count;
    return Bytes(part.begin(), part.end());
}
