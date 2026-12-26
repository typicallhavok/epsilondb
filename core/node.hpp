#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>

#include "message.hpp"

using PageId = std::uint64_t;
constexpr PageId INVALID_PAGE_ID = std::numeric_limits<PageId>::max();

struct Node {
    PageId page_id;
    std::uint64_t height; // 0 = leaf

    // Leaf nodes only.
    std::map<Bytes, Bytes> entries;

    // Internal nodes only: children[i] holds keys in [pivots[i-1], pivots[i]).
    std::vector<Bytes> pivots;
    std::vector<PageId> children;
    std::vector<std::shared_ptr<const std::vector<Message>>> runs; // message buffer, not used yet

    Node(PageId id, std::uint64_t h) : page_id(id), height(h) {}
};

// Index of the child whose range contains `key`. A key equal to a pivot goes right.
inline std::size_t route(const Bytes& key, const Node& node) {
    if (node.height == 0) throw std::runtime_error("Leaf nodes have no children");
    const auto it = std::upper_bound(node.pivots.begin(), node.pivots.end(), key);
    return it - node.pivots.begin();
}
