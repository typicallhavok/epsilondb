#pragma once

#include "node.hpp"
#include <memory>
#include <stdexcept>
#include <unordered_map>


class NodeStore {
    public:

        PageId alloc(uint64_t height) {
            PageId page_id = next_page_id_++;
            if (page_id==INVALID_PAGE_ID) throw std::runtime_error("Page fault");
            std::shared_ptr<Node> new_node = std::make_shared<Node>(page_id, height);
            page_table[page_id]=new_node;
            return page_id;
        };

        std::shared_ptr<Node> get(PageId page_id) {
            if (auto it = page_table.find(page_id); it!=page_table.end()) return it->second;
            else throw std::runtime_error("Page fault");
        };

    private:
        PageId next_page_id_=0;
        std::unordered_map<PageId, std::shared_ptr<Node>> page_table;
};
