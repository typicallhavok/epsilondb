#pragma once

#include <cstdint>
#include <span>
#include <zlib.h>

inline uint32_t compute_crc32(std::span<const std::byte> bytes, uint32_t previous_crc = 0) {
    uLong crc = (previous_crc == 0) ? crc32(0L, Z_NULL, 0) : previous_crc;

    crc = crc32(
        crc,
        reinterpret_cast<const Bytef*>(bytes.data()),
        static_cast<uInt>(bytes.size())
    );
    return static_cast<uint32_t>(crc);
};
