#pragma once

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../storage/pager.hpp"
#include "../utils/locks.hpp"
#include "bloom.hpp"
#include "node.hpp"
#include "options.hpp"

// The most queue entries one trim looks at, so it stays cheap when most nodes are dirty.
constexpr std::size_t MAX_TRIM_STEPS = 64;
constexpr std::uint64_t SUPERBLOCK_MAGIC = 0x314E4F4C49535045ULL; // "EPSILON1" in the file

// Owns every node, looked up by page id. Nodes are read from disk on first use.
// A leaf that is only read is kept as the bytes of its page and searched in place;
// it is decoded into a Node when something is about to change it.
// Pages 0 and 1 hold two copies of the superblock; nodes start at page 2.
//
// Several threads may read at once: get, find_in_leaf, read_leaf, trim_cache and
// stats. A mutex guards what they change, the record of what is in memory, and is
// not held while a leaf is read from disk or searched. Whatever they are given is
// shared, so another thread dropping it from the cache does no harm. alloc, save and
// any change to a node need the store to themselves.
class NodeStore {
public:
    struct Stats {
        std::size_t file_pages;
        std::size_t free_pages;
        std::size_t cached_nodes;
    };

    NodeStore(const std::filesystem::path& path, const Options& options)
        : start_(find_superblock(path, options)), options_(with_shape(options, start_)),
          pager_(path, options_.page_size),
          max_cached_(std::max<std::size_t>(8, options_.cache_bytes / options_.page_size)) {
        if (start_.save_number == 0) {
            create();
            return;
        }

        save_number_ = start_.save_number;
        root_id_ = start_.root_id;
        next_page_id_ = start_.next_page_id;
        find_free_pages();
    }

    // The options in force: the tree's shape comes from the file once it exists.
    const Options& options() const { return options_; }

    PageId get_root_id() const { return root_id_; }

    Stats stats() const {
        const std::lock_guard<SpinMutex> lock(mutex_);
        return {next_page_id_, free_pages_.size() + pending_pages_.size(), page_table_.size() + raw_leaves_.size()};
    }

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
        const std::lock_guard<SpinMutex> lock(mutex_);
        if (const auto node = loaded_node(id)) return node;

        // Internal nodes get here once each, so reading one under the mutex is fine.
        std::shared_ptr<Node> node;
        if (auto it = raw_leaves_.find(id); it != raw_leaves_.end()) {
            node = decode_node(*it->second.page);
            raw_leaves_.erase(it); // its place in the queue now stands for the node
            node->used = true;
            page_table_.emplace(id, node);
        } else {
            node = read_node(pager_, id);
            page_table_.emplace(id, node);
            push_cache(node);
            remember_keys(*node);
        }
        return node;
    }

    // Looks `key` up in leaf `id`. A leaf that is not in memory is unchanged since its
    // filter was built, so the filter can spare the read.
    std::optional<Bytes> find_in_leaf(PageId id, const Bytes& key) {
        std::optional<Bytes> found;
        std::shared_ptr<Node> node;
        std::shared_ptr<const Bytes> page;
        {
            const std::lock_guard<SpinMutex> lock(mutex_);
            node = loaded_node(id);
            if (!node) page = cached_page(id);
            if (!node && !page) {
                const auto filter = filters_.find(id);
                if (filter != filters_.end() && !filter->second.may_contain(key)) return found;
            }
        }
        if (node) {
            if (auto it = node->entries.find(key); it != node->entries.end()) found = it->second;
            return found;
        }
        if (!page) page = load_leaf(id);
        visit_leaf_entries(encoded(*page), [&](std::span<const std::byte> other, std::span<const std::byte> value) {
            const int order = compare(other, key);
            if (order == 0) found.emplace(value.begin(), value.end());
            return order < 0; // the keys are sorted
        });
        return found;
    }

    // Adds the entries of leaf `id` with from <= key < upto to `result`, whose keys
    // are all smaller.
    void read_leaf(PageId id, const Bytes& from, const Bytes& upto, std::map<Bytes, Bytes>& result) {
        std::shared_ptr<Node> node;
        std::shared_ptr<const Bytes> page;
        {
            const std::lock_guard<SpinMutex> lock(mutex_);
            node = loaded_node(id);
            if (!node) page = cached_page(id);
        }
        if (node) {
            const auto last = node->entries.lower_bound(upto);
            for (auto it = node->entries.lower_bound(from); it != last; ++it) result.insert(result.end(), *it);
            return;
        }
        if (!page) page = load_leaf(id);
        visit_leaf_entries(encoded(*page), [&](std::span<const std::byte> key, std::span<const std::byte> value) {
            if (compare(key, upto) >= 0) return false;
            if (compare(key, from) >= 0) {
                result.emplace_hint(result.end(), Bytes(key.begin(), key.end()), Bytes(value.begin(), value.end()));
            }
            return true;
        });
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
        // Ids that have since moved stay queued until a trim reaches them, and a cache
        // with room to spare is never trimmed.
        if (cache_.size() > 2 * (page_table_.size() + raw_leaves_.size())) {
            std::erase_if(cache_, [this](PageId id) {
                return !page_table_.contains(id) && !raw_leaves_.contains(id);
            });
        }
        return root_id_;
    }

    // Drops clean nodes until at most max_cached_ are loaded. Call it between
    // operations: a writer must not hold a node it may still change.
    void trim_cache() {
        const std::lock_guard<SpinMutex> lock(mutex_);
        // Second chance: a node used since the queue last reached it goes round again.
        // What is still over the limit is left for the next call.
        std::size_t steps = std::min(cache_.size() * 2, MAX_TRIM_STEPS);
        while (page_table_.size() + raw_leaves_.size() > max_cached_ && !cache_.empty() && steps-- > 0) {
            const PageId id = cache_.front();
            cache_.pop_front();

            if (const auto raw = raw_leaves_.find(id); raw != raw_leaves_.end()) {
                if (raw->second.used) {
                    raw->second.used = false;
                    cache_.push_back(id);
                } else {
                    raw_leaves_.erase(raw);
                }
                continue;
            }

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
    struct RawLeaf {
        std::shared_ptr<const Bytes> page; // checked when it was read
        bool used = true; // as Node::used
    };

    // The node `id` if it is decoded in memory, marked as used; null otherwise.
    // The caller holds mutex_, as for cached_page.
    std::shared_ptr<Node> loaded_node(PageId id) {
        if (id >= next_page_id_) throw std::runtime_error("Page not found");
        const auto it = page_table_.find(id);
        if (it == page_table_.end()) return nullptr;
        it->second->used = true;
        return it->second;
    }

    std::shared_ptr<const Bytes> cached_page(PageId id) {
        const auto it = raw_leaves_.find(id);
        if (it == raw_leaves_.end()) return nullptr;
        it->second.used = true;
        return it->second.page;
    }

    // Reads leaf `id` from disk and keeps it. Called without mutex_.
    std::shared_ptr<const Bytes> load_leaf(PageId id) {
        auto page = std::make_shared<const Bytes>(pager_.read_page(id));
        const auto leaf = check_node(*page);
        std::size_t at = NODE_LENGTH_OFFSET + sizeof(std::uint32_t);
        if (read_int<std::uint64_t>(leaf, at) != id) throw std::runtime_error("Page holds a different node");
        if (read_int<std::uint64_t>(leaf, at) != 0) throw std::runtime_error("Page is not a leaf");

        const std::lock_guard<SpinMutex> lock(mutex_);
        remember_keys(id, leaf);
        // Another reader may have loaded it meanwhile; then that copy stays.
        const auto [it, added] = raw_leaves_.try_emplace(id, RawLeaf{std::move(page)});
        if (added) cache_.push_back(id);
        return it->second.page;
    }

    // The part of a checked page that holds the node.
    static std::span<const std::byte> encoded(const Bytes& page) {
        std::size_t at = NODE_LENGTH_OFFSET;
        const auto length = read_int<std::uint32_t>(page, at);
        return std::span<const std::byte>(page).first(length);
    }

    // Orders bytes as std::vector<std::byte> does.
    static int compare(std::span<const std::byte> a, const Bytes& b) {
        const std::size_t common = std::min(a.size(), b.size());
        const int order = common == 0 ? 0 : std::memcmp(a.data(), b.data(), common);
        if (order != 0) return order;
        return a.size() < b.size() ? -1 : a.size() > b.size() ? 1 : 0;
    }

    // Builds the filter for a leaf that has none yet, from its encoded bytes.
    void remember_keys(PageId id, std::span<const std::byte> leaf) {
        if (!options_.bloom_filters || filters_.contains(id)) return;
        std::size_t at = NODE_HEADER_SIZE;
        BloomFilter filter(read_int<std::uint32_t>(leaf, at));
        visit_leaf_entries(leaf, [&](std::span<const std::byte> key, std::span<const std::byte>) {
            filter.add(key);
            return true;
        });
        filters_.emplace(id, std::move(filter));
    }

    struct Superblock {
        std::uint64_t page_size = 0;
        std::uint64_t max_children = 0;
        std::uint64_t buffer_bytes = 0;
        std::uint64_t save_number = 0; // 0: the database has not been created yet
        PageId root_id = INVALID_PAGE_ID;
        PageId next_page_id = 2;
    };
    static constexpr std::size_t SUPERBLOCK_SIZE = 8 * sizeof(std::uint64_t);

    // Magic, the six fields, then their checksum.
    static Bytes encode_superblock(const Superblock& block) {
        Bytes bytes;
        for (const std::uint64_t field : {SUPERBLOCK_MAGIC, block.page_size, block.max_children, block.buffer_bytes,
                                          block.save_number, block.root_id, block.next_page_id}) {
            append_int<std::uint64_t>(bytes, field);
        }
        append_int<std::uint64_t>(bytes, compute_crc32(bytes));
        return bytes;
    }

    // Reads the copy at `offset`. `has_magic` reports that something was written there.
    static std::optional<Superblock> read_superblock(int file, std::uint64_t offset, bool& has_magic) {
        Bytes bytes(SUPERBLOCK_SIZE);
        const ssize_t count = ::pread(file, bytes.data(), bytes.size(), static_cast<off_t>(offset));
        if (count == -1) throw std::system_error(errno, std::generic_category(), "read superblock");
        if (count != static_cast<ssize_t>(bytes.size())) return std::nullopt;

        std::size_t at = 0;
        if (read_int<std::uint64_t>(bytes, at) != SUPERBLOCK_MAGIC) return std::nullopt;
        has_magic = true;

        Superblock block;
        block.page_size = read_int<std::uint64_t>(bytes, at);
        block.max_children = read_int<std::uint64_t>(bytes, at);
        block.buffer_bytes = read_int<std::uint64_t>(bytes, at);
        block.save_number = read_int<std::uint64_t>(bytes, at);
        block.root_id = read_int<std::uint64_t>(bytes, at);
        block.next_page_id = read_int<std::uint64_t>(bytes, at);

        // Intact if encoding these fields again gives the same bytes, checksum included.
        if (encode_superblock(block) != bytes) return std::nullopt;
        return block;
    }

    // The newest intact copy, or one with save_number 0 if there is no database yet.
    // The second copy starts one page in, and the page size may be any of a few.
    static Superblock find_superblock(const std::filesystem::path& path, const Options& options) {
        const int file = ::open(path.c_str(), O_RDONLY);
        if (file == -1) {
            if (errno == ENOENT) return new_superblock(options);
            throw std::system_error(errno, std::generic_category(), "open");
        }

        bool has_magic = false;
        std::optional<Superblock> best = read_superblock(file, 0, has_magic);
        for (std::uint64_t size = 4096; size <= 65536; size *= 2) {
            const auto second = read_superblock(file, size, has_magic);
            if (!second || second->page_size != size) continue;
            if (!best || second->save_number > best->save_number) best = second;
        }
        if (best) {
            // Normal after a crash during a save; otherwise the disk has damaged it.
            for (const std::uint64_t offset : {std::uint64_t{0}, best->page_size}) {
                bool written = false;
                if (!read_superblock(file, offset, written) && written) {
                    std::cerr << "[Warning] A superblock is damaged; using the other one, from save "
                              << best->save_number << "\n";
                }
            }
        }
        const bool unfinished = !best && !has_magic && is_unfinished(file);
        ::close(file);

        if (best) return *best;
        if (unfinished) return new_superblock(options);
        throw std::runtime_error("Both superblocks are damaged: " + path.string());
    }

    // True if the file holds no more than a crash during create() can leave behind:
    // nothing, or the empty root at page 2 with no superblock yet. Anything else is a
    // database whose superblocks have been lost, and must not be written over.
    static bool is_unfinished(int file) {
        struct stat info{};
        if (::fstat(file, &info) != 0) throw std::system_error(errno, std::generic_category(), "fstat");
        if (info.st_size > 3 * 65536) return false;

        Bytes bytes(static_cast<std::size_t>(info.st_size));
        if (::pread(file, bytes.data(), bytes.size(), 0) != static_cast<ssize_t>(bytes.size())) {
            throw std::system_error(errno, std::generic_category(), "read");
        }
        const auto is_set = [](std::byte b) { return b != std::byte{0}; };
        const auto first = std::ranges::find_if(bytes, is_set);
        if (first == bytes.end()) return true;

        const auto at = static_cast<std::size_t>(first - bytes.begin());
        const std::size_t page = at / 2;
        if (at % 2 != 0 || page < 4096 || page > 65536 || (page & (page - 1)) != 0) return false;
        try {
            const auto root = decode_node(std::span(bytes).subspan(at));
            const std::size_t length = encoded_size(*root);
            return root->height == 0 && root->entries.empty() &&
                   std::none_of(first + static_cast<std::ptrdiff_t>(length), bytes.end(), is_set);
        } catch (const std::runtime_error&) {
            return false;
        }
    }

    static Superblock new_superblock(const Options& options) {
        options.validate();
        Superblock block;
        block.page_size = options.page_size;
        block.max_children = options.max_children;
        block.buffer_bytes = options.buffer_limit();
        return block;
    }

    static Options with_shape(Options options, const Superblock& block) {
        options.page_size = block.page_size;
        options.max_children = block.max_children;
        options.buffer_bytes = block.buffer_bytes;
        options.validate();
        return options;
    }

    // Saves an empty root, so that there is a valid superblock from the very start.
    void create() {
        root_id_ = alloc(0);
        Node& root = *page_table_.at(root_id_);
        write_node(pager_, root);
        root.dirty = false;
        pager_.sync();
        write_superblock();
        pager_.sync();
    }

    // Every page the tree does not point to is free. Leaves are listed by their
    // parents, so only internal nodes are read, and they are not cached.
    void find_free_pages() {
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

    // Queues a node that has just entered page_table_. The root always stays.
    void push_cache(const std::shared_ptr<Node>& node) {
        node->used = true;
        if (node->page_id == root_id_) return;
        cache_.push_back(node->page_id);
    }

    // Builds the filter for a leaf whose contents match its page on disk. A filter
    // that is there already is right: it is dropped when the page is freed.
    void remember_keys(const Node& node) {
        if (!options_.bloom_filters || node.height != 0 || filters_.contains(node.page_id)) return;
        BloomFilter filter(node.entries.size());
        for (const auto& [key, value] : node.entries) filter.add(key);
        filters_.insert_or_assign(node.page_id, std::move(filter));
    }

    // Overwrites the older slot, so the newer one survives a torn write.
    void write_superblock() {
        ++save_number_;
        pager_.write_page(save_number_ % 2,
                          encode_superblock({options_.page_size, options_.max_children, options_.buffer_bytes,
                                             save_number_, root_id_, next_page_id_}));
    }

    // Reuses a free page, or takes a new one at the end of the file. free_pages_ is
    // in the order the pages were freed.
    PageId get_free_page() {
        if (free_pages_.empty()) return next_page_id_++;
        const bool newest = options_.reuse_newest_first;
        const PageId id = newest ? free_pages_.back() : free_pages_.front();
        if (newest) free_pages_.pop_back();
        else free_pages_.pop_front();
        return id;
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
            raw_leaves_.erase(old_id);
            filters_.erase(old_id);
            page_table_.emplace(node->page_id, node);
            new_ids.emplace(old_id, node->page_id);
            push_cache(node);
            remember_keys(*node);
            pending_pages_.push_back(old_id);
        }

        const auto moved = new_ids.find(root_id);
        return moved == new_ids.end() ? root_id : moved->second;
    }

    Superblock start_; // as found on disk when opening
    Options options_;
    Pager pager_;
    std::size_t max_cached_;
    mutable SpinMutex mutex_; // for readers: what is in memory, filters and the queue

    PageId next_page_id_ = 2;
    PageId root_id_ = INVALID_PAGE_ID;
    std::uint64_t save_number_ = 0;
    std::unordered_map<PageId, std::shared_ptr<Node>> page_table_;
    std::unordered_map<PageId, RawLeaf> raw_leaves_; // unchanged leaves that are only read
    std::unordered_map<PageId, BloomFilter> filters_; // by leaf page id
    std::deque<PageId> pending_pages_; // freed by the save in progress
    std::deque<PageId> free_pages_;    // safe to reuse
    std::deque<PageId> cache_;         // loaded ids, in the order trim_cache looks at them
};
