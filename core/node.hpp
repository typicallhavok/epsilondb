#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>
#include "message.hpp"

using PageId = std::uint64_t;
constexpr PageId INVALID_PAGE_ID = std::numeric_limits<PageId>::max();

// Bytes a leaf entry takes in an encoded node: two u32 lengths, key and value.
inline std::size_t get_entry_size(const Bytes& key, const Bytes& value) {
    return 2 * sizeof(std::uint32_t) + key.size() + value.size();
}

struct Node {
    PageId page_id;
    std::uint64_t height;
    bool dirty = false; // changed since it was last written; not stored on disk
    bool used = false;  // touched since the cache queue last reached it; not stored on disk
    std::map<Bytes, Bytes> entries;
    std::vector<Bytes> pivots;
    std::vector<PageId> children;
    std::map<Bytes, Message> buffer;

    // Encoded size of `entries` and of `buffer`, kept up to date so they never need
    // recounting. Change those two maps only through the functions below.
    std::size_t entry_bytes = 0;
    std::size_t buffer_bytes = 0;

    Node(PageId id, std::uint64_t h) : page_id(id), height(h) {}

    void set_entry(Bytes key, Bytes value) {
        const auto [it, added] = entries.try_emplace(std::move(key));
        if (!added) entry_bytes -= get_entry_size(it->first, it->second);
        it->second = std::move(value);
        entry_bytes += get_entry_size(it->first, it->second);
    }

    void erase_entry(const Bytes& key) {
        const auto it = entries.find(key);
        if (it == entries.end()) return;
        entry_bytes -= get_entry_size(it->first, it->second);
        entries.erase(it);
    }

    // Moves every entry from `first` onwards into `right`, whose keys are all smaller.
    void move_entries_to(Node& right, std::map<Bytes, Bytes>::iterator first) {
        while (first != entries.end()) {
            const std::size_t size = get_entry_size(first->first, first->second);
            const auto next = std::next(first);
            right.entries.insert(right.entries.end(), entries.extract(first)); // moves the map node itself
            entry_bytes -= size;
            right.entry_bytes += size;
            first = next;
        }
    }

    // Adds a message to the buffer, replacing any older one for the same key.
    void add_message(Message message) {
        const auto [it, added] = buffer.try_emplace(message.key);
        if (!added) buffer_bytes -= get_message_size(it->second);
        it->second = std::move(message);
        buffer_bytes += get_message_size(it->second);
    }

    // Removes [first, last) from the buffer and returns those messages.
    std::vector<Message> take_messages(std::map<Bytes, Message>::iterator first,
                                       std::map<Bytes, Message>::iterator last) {
        std::vector<Message> batch;
        while (first != last) {
            buffer_bytes -= get_message_size(first->second);
            batch.push_back(std::move(first->second));
            first = buffer.erase(first);
        }
        return batch;
    }
};

// Index of the child that `key` belongs to; a key equal to a pivot goes right.
inline std::size_t route(const Bytes& key, const Node& node) {
    if (node.height == 0) throw std::runtime_error("Leaf nodes have no children");
    return std::upper_bound(node.pivots.begin(), node.pivots.end(), key) - node.pivots.begin();
}
