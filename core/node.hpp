#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>
#include <vector>
#include "message.hpp"

using PageId = std::uint64_t;
constexpr PageId INVALID_PAGE_ID = std::numeric_limits<PageId>::max();

struct Node {
    PageId page_id;
    std::uint64_t height;
    bool dirty = false; // changed since it was last written; not stored on disk
    std::map<Bytes, Bytes> entries;
    std::vector<Bytes> pivots;
    std::vector<PageId> children;
    std::map<Bytes, Message> buffer;

    Node(PageId id, std::uint64_t h) : page_id(id), height(h) {}
};

// Index of the child that `key` belongs to; a key equal to a pivot goes right.
inline std::size_t route(const Bytes& key, const Node& node) {
    if (node.height == 0) throw std::runtime_error("Leaf nodes have no children");
    return std::upper_bound(node.pivots.begin(), node.pivots.end(), key) - node.pivots.begin();
}
