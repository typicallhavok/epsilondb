#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

// A set that can answer "definitely not here" or "maybe here". It is only kept in
// memory, so it needs no stable hash and no file format.
class BloomFilter {
public:
    explicit BloomFilter(std::size_t keys) : bits_((keys * BITS_PER_KEY + 63) / 64 + 1) {}

    void add(std::span<const std::byte> key) {
        for_each_bit(key, [this](std::size_t bit) { bits_[bit / 64] |= 1ULL << (bit % 64); return true; });
    }

    bool may_contain(std::span<const std::byte> key) const {
        return for_each_bit(key, [this](std::size_t bit) { return (bits_[bit / 64] >> (bit % 64) & 1) != 0; });
    }

private:
    static constexpr std::size_t BITS_PER_KEY = 10; // about 1% false "maybe"
    static constexpr int HASHES = 7;

    // Calls `visit` on each of the key's bit positions until it returns false.
    template <typename Visit>
    bool for_each_bit(std::span<const std::byte> key, Visit visit) const {
        const std::string_view view(reinterpret_cast<const char*>(key.data()), key.size());
        std::uint64_t hash = std::hash<std::string_view>{}(view);
        const std::uint64_t step = (hash >> 32) | (hash << 32) | 1; // double hashing
        for (int i = 0; i < HASHES; i++, hash += step) {
            if (!visit(hash % (bits_.size() * 64))) return false;
        }
        return true;
    }

    std::vector<std::uint64_t> bits_;
};
