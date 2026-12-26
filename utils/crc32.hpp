#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <zlib.h>

// CRC32 from zlib. Pass the previous result to continue a checksum over more bytes.
inline std::uint32_t compute_crc32(std::span<const std::byte> bytes, std::uint32_t previous_crc = 0) {
    return static_cast<std::uint32_t>(crc32(previous_crc,
                                            reinterpret_cast<const Bytef*>(bytes.data()),
                                            static_cast<uInt>(bytes.size())));
}
