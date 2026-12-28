#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include "message.hpp"
#include "node.hpp"
#include "store.hpp"

// The Bε-tree. A leaf splits when it no longer fits in a page. An internal node
// splits above max_children, and flushes when its buffered messages pass the limit.
// get, range_scan and stats may run at the same time as each other; everything else
// needs the tree to itself.
class BEpsilon {
public:
    explicit BEpsilon(const std::filesystem::path& path, const Options& options = {})
        : store_(path, options), root_id_(store_.get_root_id()) {}

    // The options in force: the tree's shape comes from the file once it exists.
    const Options& options() const { return store_.options(); }

    NodeStore::Stats stats() const { return store_.stats(); }

    void put(const Bytes& key, const Bytes& value) {
        push_to_root(Message{RecordType::Upsert, key, value});
    }

    void del(const Bytes& key) {
        push_to_root(Message{RecordType::Delete, key, {}});
    }

    void save() {
        root_id_ = store_.save(root_id_);
    }

    // The first `limit` pairs with begin_key <= key < end_key, in key order.
    std::map<Bytes, Bytes> range_scan(const Bytes& begin_key, const Bytes& end_key,
                                      std::size_t limit = std::numeric_limits<std::size_t>::max()) {
        std::map<Bytes, Bytes> result;
        // One leaf's share of the keys at a time, so that the limit bounds the work and
        // the memory: each round goes from the root down to the leaf that holds `from`.
        Bytes from = begin_key;
        while (from < end_key && result.size() < limit) {
            store_.trim_cache();
            std::vector<std::shared_ptr<Node>> path; // the internal nodes above the leaf
            auto node = store_.get(root_id_);
            PageId leaf = root_id_;
            Bytes upto = end_key;
            while (node->height != 0) {
                const std::size_t index = route(from, *node);
                if (index < node->pivots.size() && node->pivots[index] < upto) upto = node->pivots[index];
                leaf = node->children[index];
                path.push_back(node);
                if (node->height == 1) break;
                node = store_.get(leaf);
            }
            store_.read_leaf(leaf, from, upto, result);
            apply_buffers(path, from, upto, result);
            from = std::move(upto);
        }
        if (result.size() > limit) result.erase(std::next(result.begin(), limit), result.end());
        return result;
    }

    std::optional<Bytes> get(const Bytes& key) {
        store_.trim_cache();
        auto node = store_.get(root_id_);
        while (node->height != 0) {
            // A buffered message is newer than anything below it.
            if (auto it = node->buffer.find(key); it != node->buffer.end()) {
                if (it->second.type == RecordType::Delete) return std::nullopt;
                return it->second.value;
            }
            const PageId child = node->children[route(key, *node)];
            if (node->height == 1) return store_.find_in_leaf(child, key);
            node = store_.get(child);
        }
        if (auto it = node->entries.find(key); it != node->entries.end()) return it->second;
        return std::nullopt;
    }

private:
    void push_to_root(Message message) {
        store_.trim_cache();
        std::vector<Message> batch;
        batch.push_back(std::move(message)); // a braced list would copy it
        push(store_.get(root_id_), std::move(batch));
    }

    // Walks down from the root towards `key` and stops at the given height.
    std::shared_ptr<Node> find_node(const Bytes& key, std::uint64_t height) {
        auto node = store_.get(root_id_);
        while (node->height != height) {
            node = store_.get(node->children[route(key, *node)]);
        }
        return node;
    }

    void push(const std::shared_ptr<Node>& node, std::vector<Message> batch) {
        node->dirty = true;
        if (node->height == 0) {
            apply(node, batch);
            return;
        }

        for (Message& message : batch) node->add_message(std::move(message));
        while (node->buffer_bytes > options().buffer_limit()) flush_largest_group(node);
    }

    // Pushes down the buffered messages of whichever child has the most of them.
    void flush_largest_group(const std::shared_ptr<Node>& node) {
        auto lower = node->buffer.begin();
        auto winning_lower = lower;
        auto winning_upper = lower;
        PageId winning_child = node->children[0];
        std::ptrdiff_t largest = 0;

        // Child i gets the keys from pivots[i - 1] up to pivots[i]; the last child gets the rest.
        for (std::size_t i = 0; i < node->children.size(); i++) {
            const auto upper = i < node->pivots.size() ? node->buffer.lower_bound(node->pivots[i]) : node->buffer.end();
            const auto count = std::distance(lower, upper);
            if (count > largest) {
                largest = count;
                winning_child = node->children[i];
                winning_lower = lower;
                winning_upper = upper;
            }
            lower = upper;
        }

        push(store_.get(winning_child), node->take_messages(winning_lower, winning_upper));
    }

    void apply(const std::shared_ptr<Node>& leaf, std::vector<Message>& batch) {
        for (Message& message : batch) {
            switch (message.type) {
                case RecordType::Upsert:
                    leaf->set_entry(std::move(message.key), std::move(message.value));
                    break;
                case RecordType::Delete:
                    leaf->erase_entry(message.key);
                    break;
                case RecordType::FlushBegin:
                case RecordType::FlushEnd:
                case RecordType::Checkpoint:
                    break; // log-only record types, nothing to apply
            }
        }
        if (encoded_size(*leaf) > options().page_size) split_leaf(leaf);
    }

    // Moves the upper half of a full leaf into a new right sibling.
    void split_leaf(const std::shared_ptr<Node>& leaf) {
        const auto sibling = store_.get(store_.alloc(leaf->height));
        const auto mid = std::next(leaf->entries.begin(), leaf->entries.size() / 2);
        const Bytes separator = mid->first; // copied: `mid` is erased below

        leaf->move_entries_to(*sibling, mid);

        insert_into_parent(*leaf, separator, sibling->page_id);
        if (encoded_size(*leaf) > options().page_size) split_leaf(leaf);
        if (encoded_size(*sibling) > options().page_size) split_leaf(sibling);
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

        auto batch = node->take_messages(node->buffer.lower_bound(separator), node->buffer.end());
        insert_into_parent(*node, separator, sibling->page_id);
        push(sibling, std::move(batch));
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
        parent->dirty = true;

        if (parent->children.size() > options().max_children) split_internal(parent);
    }

    // Applies what the nodes on `path` have buffered for keys in [from, upto) to the
    // leaf's entries in `result`, from the bottom up, as higher buffers are newer.
    static void apply_buffers(const std::vector<std::shared_ptr<Node>>& path, const Bytes& from, const Bytes& upto,
                              std::map<Bytes, Bytes>& result) {
        for (auto node = path.rbegin(); node != path.rend(); ++node) {
            const auto last = (*node)->buffer.lower_bound(upto);
            for (auto it = (*node)->buffer.lower_bound(from); it != last; ++it) {
                if (it->second.type == RecordType::Upsert) result.insert_or_assign(it->first, it->second.value);
                else result.erase(it->first);
            }
        }
    }

    NodeStore store_;
    PageId root_id_;
};
