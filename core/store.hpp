#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include "../storage/pager.hpp"
#include "node.hpp"

// How many nodes stay in memory. Dirty ones can take it past this until the next save.
constexpr std::size_t MAX_CACHE_SIZE = 1024;
// The most queue entries one trim looks at, so it stays cheap when most nodes are dirty.
constexpr std::size_t MAX_TRIM_STEPS = 64;

// Owns every node, looked up by page id. Nodes are read from disk on first use.
// Pages 0 and 1 hold two copies of the superblock; nodes start at page 2.
class NodeStore {
public:
    explicit NodeStore(const std::filesystem::path& path) : pager_(path) {
        if (pager_.page_count() == 0) {
            root_id_ = alloc(0);
            return;
        }

        // The newest intact copy wins.
        const auto slot0 = read_superblock(0);
        const auto slot1 = read_superblock(1);
        if (!slot0 && !slot1) throw std::runtime_error("Invalid db save");
        const Superblock& newest = !slot1 || (slot0 && slot0->save_number > slot1->save_number) ? *slot0 : *slot1;
        save_number_ = newest.save_number;
        root_id_ = newest.root_id;
        next_page_id_ = newest.next_page_id;

        // Every page the tree does not point to is free. Leaves are listed by their
        // parents, so only internal nodes are read, and they are not cached.
        std::set<PageId> used_pages{root_id_};
        std::vector<std::shared_ptr<Node>> to_visit{get(root_id_)};
        for (std::size_t pos = 0; pos < to_visit.size(); pos++) {
            const auto node = to_visit[pos];
            for (const PageId child : node->children) {
                used_pages.insert(child);
                if (node->height > 1) to_visit.push_back(read_node(pager_, child));
            }
        }

        for (PageId id = 2; id < next_page_id_; id++) {
            if (!used_pages.contains(id)) free_pages_.push_back(id);
        }
    }

    PageId get_root_id() const { return root_id_; }

    PageId alloc(std::uint64_t height) {
        if (next_page_id_ == INVALID_PAGE_ID) throw std::runtime_error("Out of page ids");
        const PageId id = get_free_page();
        auto node = std::make_shared<Node>(id, height);
        node->dirty = true;
        page_table_.emplace(id, node);
        push_cache(node);
        return id;
    }

    std::shared_ptr<Node> get(PageId id) {
        if (id >= next_page_id_) throw std::runtime_error("Page not found");
        if (auto it = page_table_.find(id); it != page_table_.end()) {
            it->second->used = true;
            return it->second;
        }

        const auto node = read_node(pager_, id);
        page_table_.emplace(id, node);
        push_cache(node);
        return node;
    }

    // Writes the changed nodes to new pages, then points the superblock at the new root.
    // Returns that root's id.
    PageId save(PageId root_id) {
        root_id_ = write_changed_nodes(root_id);
        pager_.sync(); // the nodes must be on disk before anything points at them
        write_superblock();
        pager_.sync();

        free_pages_.insert(free_pages_.end(), pending_pages_.begin(), pending_pages_.end());
        pending_pages_.clear();
        return root_id_;
    }

    // Drops clean nodes until at most MAX_CACHE_SIZE are loaded. Call it only between
    // operations, while nothing else holds a node.
    void trim_cache() {
        // Second chance: a node used since the queue last reached it goes round again.
        // What is still over the limit is left for the next call.
        std::size_t steps = std::min(cache_.size() * 2, MAX_TRIM_STEPS);
        while (page_table_.size() > MAX_CACHE_SIZE && !cache_.empty() && steps-- > 0) {
            const PageId id = cache_.front();
            cache_.pop_front();

            const auto it = page_table_.find(id);
            if (it == page_table_.end()) continue; // moved to another page since

            Node& node = *it->second;
            if (node.dirty || node.used) {
                node.used = false;
                cache_.push_back(id);
            } else {
                page_table_.erase(it);
            }
        }
    }

private:
    struct Superblock {
        std::uint64_t save_number;
        PageId root_id;
        PageId next_page_id;
    };

    // The three fields, followed by their checksum.
    static Bytes encode_superblock(const Superblock& block) {
        Bytes bytes;
        append_int<std::uint64_t>(bytes, block.save_number);
        append_int<PageId>(bytes, block.root_id);
        append_int<PageId>(bytes, block.next_page_id);
        append_int<std::uint64_t>(bytes, compute_crc32(bytes));
        return bytes;
    }

    // Queues a node that has just entered page_table_. The root always stays.
    void push_cache(const std::shared_ptr<Node>& node) {
        node->used = true;
        if (node->page_id == root_id_) return;
        cache_.push_back(node->page_id);
    }

    // Returns nothing if the slot is empty or damaged.
    std::optional<Superblock> read_superblock(PageId slot) const {
        const Bytes page = pager_.read_page(slot);
        std::size_t offset = 0;
        Superblock block;
        block.save_number = read_int<std::uint64_t>(page, offset);
        block.root_id = read_int<PageId>(page, offset);
        block.next_page_id = read_int<PageId>(page, offset);

        // Intact if encoding these fields again gives the same bytes, checksum included.
        const Bytes expected = encode_superblock(block);
        if (!std::equal(expected.begin(), expected.end(), page.begin())) return std::nullopt;
        return block;
    }

    // Overwrites the older slot, so the newer one survives a torn write.
    void write_superblock() {
        ++save_number_;
        pager_.write_page(save_number_ % 2, encode_superblock({save_number_, root_id_, next_page_id_}));
    }

    PageId get_free_page() {
        if (!free_pages_.empty()) {
            PageId free_page = free_pages_.front();
            free_pages_.pop_front();
            return free_page;
        } else {
            return next_page_id_++;
        }
    }

    // Copy-on-write: every dirty node, and so every ancestor of one, moves to a new page.
    // Returns the root's id afterwards.
    PageId write_changed_nodes(PageId root_id) {
        // Only loaded nodes can have changed, and dirty ones are never dropped, nor are
        // their parents, which are dirty too. Parents are listed before their children.
        std::vector<std::shared_ptr<Node>> loaded{get(root_id)};
        for (std::size_t pos = 0; pos < loaded.size(); pos++) {
            for (const PageId child : loaded[pos]->children) {
                if (auto it = page_table_.find(child); it != page_table_.end()) loaded.push_back(it->second);
            }
        }

        // Working from the back handles children before their parents.
        std::map<PageId, PageId> new_ids; // old id -> new id
        while (!loaded.empty()) {
            const auto node = loaded.back();
            loaded.pop_back();

            for (PageId& child : node->children) {
                if (auto it = new_ids.find(child); it != new_ids.end()) {
                    child = it->second;
                    node->dirty = true;
                }
            }
            if (!node->dirty) continue;

            const PageId old_id = node->page_id;
            node->page_id = get_free_page();
            write_node(pager_, *node);
            node->dirty = false;

            page_table_.erase(old_id);
            page_table_.emplace(node->page_id, node);
            new_ids.emplace(old_id, node->page_id);
            push_cache(node);
            pending_pages_.push_back(old_id);
        }

        const auto moved = new_ids.find(root_id);
        return moved == new_ids.end() ? root_id : moved->second;
    }

    PageId next_page_id_ = 2;
    PageId root_id_ = INVALID_PAGE_ID;
    std::uint64_t save_number_ = 0;
    Pager pager_;
    std::unordered_map<PageId, std::shared_ptr<Node>> page_table_;
    std::deque<PageId> pending_pages_;
    std::deque<PageId> free_pages_;
    std::deque<PageId> cache_;
};
