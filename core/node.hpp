#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <vector>
#include "message.hpp"

#include <cstdint>
#include <limits>

using PageId = std::uint64_t;
constexpr PageId INVALID_PAGE_ID = std::numeric_limits<PageId>::max();

struct Node {
    PageId page_id;
    uint64_t height;
    std::map<std::vector<std::byte>, std::vector<std::byte>> entries;
    std::vector<std::vector<std::byte>> pivots;
    std::vector<PageId> children;
    std::vector<std::shared_ptr<const std::vector<Message>>> runs;
    Node(PageId id, uint64_t h) : page_id(id), height(h) {}
};

inline size_t route(const std::vector<std::byte> &key, const Node &node) {
    if (node.height==0) throw std::runtime_error("Leaf nodes have no children");
    auto it = std::upper_bound(node.pivots.begin(), node.pivots.end(), key);
    size_t index = it-node.pivots.begin();
    return index;
};
