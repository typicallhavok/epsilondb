#pragma once

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_map>

#include "node.hpp"

// Owns every node, looked up by page id. In memory for now.
class NodeStore {
public:
    PageId alloc(std::uint64_t height) {
        if (next_page_id_ == INVALID_PAGE_ID) throw std::runtime_error("Out of page ids");
        const PageId id = next_page_id_++;
        page_table_.emplace(id, std::make_shared<Node>(id, height));
        return id;
    }

    std::shared_ptr<Node> get(PageId id) const {
        if (auto it = page_table_.find(id); it != page_table_.end()) return it->second;
        throw std::runtime_error("Page not found");
    }

private:
    PageId next_page_id_ = 0;
    std::unordered_map<PageId, std::shared_ptr<Node>> page_table_;
};
