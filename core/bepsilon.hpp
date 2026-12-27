#pragma once

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include "message.hpp"
#include "node.hpp"
#include "store.hpp"

// Small limits so that splits happen early while testing.
constexpr std::size_t MAX_LEAF_ENTRIES = 4;
constexpr std::size_t MAX_CHILDREN = 4;
constexpr std::size_t MAX_BUFFER = 3;

class BEpsilon {
public:
    BEpsilon(const std::filesystem::path& path) : store_(path), root_id_(store_.get_root_id()) {}

    void put(const Bytes& key, const Bytes& value) {
        push(store_.get(root_id_), {Message{RecordType::Upsert, key, value}});
    }

    void del(const Bytes& key) {
        push(store_.get(root_id_), {Message{RecordType::Delete, key, {}}});
    }

    void save() {
        root_id_=store_.save(root_id_);
    }

    std::optional<Bytes> get(const Bytes& key, std::uint64_t height=0) {
        auto node = store_.get(root_id_);
        while (node->height != height) {
            if (auto it = node->buffer.find(key); it != node->buffer.end()) {
                if (it->second.type==RecordType::Delete) return std::nullopt;
                return it->second.value;
            };
            node = store_.get(node->children[route(key, *node)]);
        }
        if (auto it = node->entries.find(key); it != node->entries.end()) return it->second;
        return std::nullopt;
    }

private:
    // Walks down from the root towards `key` and stops at the given height.
    std::shared_ptr<Node> find_node(const Bytes& key, std::uint64_t height=0) {
        auto node = store_.get(root_id_);
        while (node->height != height) {
            node = store_.get(node->children[route(key, *node)]);
        }
        return node;
    }

    void apply(const std::shared_ptr<Node>& leaf, const std::vector<Message>& batch) {
        for (const Message& message : batch) {
            switch (message.type) {
                case RecordType::Upsert:
                    leaf->entries[message.key] = message.value;
                    break;
                case RecordType::Delete:
                    leaf->entries.erase(message.key);
                    break;
                case RecordType::FlushBegin:
                case RecordType::FlushEnd:
                case RecordType::Checkpoint:
                    break; // log-only record types, nothing to apply
            }
        }
        if (leaf->entries.size() > MAX_LEAF_ENTRIES) split_leaf(leaf);
    }

    // Moves the upper half of a full leaf into a new right sibling.
    void split_leaf(const std::shared_ptr<Node>& leaf) {
        const auto sibling = store_.get(store_.alloc(leaf->height));
        const auto mid = std::next(leaf->entries.begin(), leaf->entries.size() / 2);
        const Bytes separator = mid->first; // copied: `mid` is erased below

        sibling->entries.insert(std::make_move_iterator(mid), std::make_move_iterator(leaf->entries.end()));
        leaf->entries.erase(mid, leaf->entries.end());

        insert_into_parent(*leaf, separator, sibling->page_id);
        if (leaf->entries.size()>MAX_LEAF_ENTRIES) split_leaf(leaf);
        if (sibling->entries.size()>MAX_LEAF_ENTRIES) split_leaf(sibling);
    }

    // Moves the upper half of a full internal node into a new right sibling.
    // The middle pivot moves up and stays in neither half.
    void split_internal(const std::shared_ptr<Node>& node) {
        const auto sibling = store_.get(store_.alloc(node->height));
        const std::size_t mid = node->children.size() / 2;
        const Bytes separator = node->pivots[mid];

        sibling->pivots.assign(node->pivots.begin() + mid + 1, node->pivots.end());
        sibling->children.assign(node->children.begin() + mid + 1, node->children.end());
        node->pivots.resize(mid);
        node->children.resize(mid + 1);

        auto pivot = node->buffer.lower_bound(separator);
        std::vector<Message> batch;
        while (pivot!=node->buffer.end()) {
            batch.push_back(pivot->second);
            pivot=node->buffer.erase(pivot);
        };
        insert_into_parent(*node, separator, sibling->page_id);
        push(sibling, batch);

    }

    // Adds `right`, which was just split off `left`, to the level above,
    // and splits that level too if it becomes full.
    void insert_into_parent(const Node& left, const Bytes& separator, PageId right) {
        if (left.page_id == root_id_) {
            const auto root = store_.get(store_.alloc(left.height + 1));
            root->pivots = {separator};
            root->children = {left.page_id, right};
            root_id_ = root->page_id;
            return;
        }

        const auto parent = find_node(separator, left.height + 1);
        const std::size_t index = route(separator, *parent);
        parent->pivots.insert(parent->pivots.begin() + index, separator);
        parent->children.insert(parent->children.begin() + index + 1, right);
        parent->dirty=true;
        if (parent->children.size() > MAX_CHILDREN) split_internal(parent);
    }

    void push(const std::shared_ptr<Node>& node, std::vector<Message> batch) {
        node->dirty=true;
        if (node->height==0) {
            apply(node, batch);
        } else {
            for (Message message : batch) {
                node->buffer[message.key]=message;
            }
            while (node->buffer.size()>MAX_BUFFER) {
                int largest = 0;
                PageId largest_child = node->children[0];
                auto lower = node->buffer.begin();
                auto end = node->buffer.lower_bound(node->pivots[0]);
                auto winning_lower = lower;
                auto winning_higher = end;
                std::vector<Message> push_messages;
                for (uint64_t i=1;i<node->pivots.size()+2;i++) {
                    int count = std::distance(lower,end);
                    if (count>largest) {
                        largest=count;
                        largest_child=node->children[i-1];
                        winning_lower = lower;
                        winning_higher = end;
                    }
                    lower=end;
                    if (node->pivots.size()<=i) {
                        end=node->buffer.end();
                    } else {
                        end=node->buffer.lower_bound(node->pivots[i]);
                    }
                }
                while (winning_lower!=winning_higher) {
                    push_messages.push_back(winning_lower->second);
                    winning_lower = node->buffer.erase(winning_lower);
                }
                push(store_.get(largest_child), push_messages);
            };
        }
    }

    NodeStore store_;
    PageId root_id_;
};
