#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include "../storage/pager.hpp"
#include "../codec/node_codec.hpp"
#include "message.hpp"
#include "node.hpp"

// Owns every node, looked up by page id. In memory for now.
class NodeStore {
public:
    NodeStore(const std::filesystem::path& path) : pager_(path) {
        if (pager_.page_count()==0) root_id_=alloc(0);
        else {
            Bytes page0 = pager_.read_page(0);
            std::size_t offset = 0;
            root_id_ = read_int<PageId>(page0, offset);
            next_page_id_ = read_int<PageId>(page0, offset);
        }
    };

    PageId get_root_id() { return root_id_; }

    PageId alloc(std::uint64_t height){
        if (next_page_id_ == INVALID_PAGE_ID) throw std::runtime_error("Out of page ids");
        const PageId id = next_page_id_++;
        std::shared_ptr<Node> node = std::make_shared<Node>(id, height);
        node->dirty=true;
        page_table_.emplace(id, node);
        return id;
    }

    std::shared_ptr<Node> get(PageId id) {
        if (next_page_id_<id) throw std::runtime_error("Page not found");
        if (auto it = page_table_.find(id); it != page_table_.end()) return it->second;
        else {
            Bytes page_bytes = pager_.read_page(id);
            std::shared_ptr<Node> node = decode_node(page_bytes);
            page_table_[id] = node;
            return node;
        }
    }

    PageId save(PageId root_id) {
        std::shared_ptr<Node> temp = get(root_id);
        std::vector<std::shared_ptr<Node>> stack{temp};
        size_t pos = 0;
        while (pos<stack.size()) {

            for (PageId child : stack[pos]->children) {
                if (auto it = page_table_.find(child);it!=page_table_.end())
                {
                    std::shared_ptr<Node> child_node = get(child);
                    stack.push_back(child_node);
                }
            }
            pos++;
        }
        std::map<PageId, PageId> changed_nodes;
        while(!stack.empty()) {
            std::shared_ptr<Node> node = stack.back();
            for (PageId i=0;i<node->children.size();i++) {
                PageId child = node->children[i];
                if (auto it = changed_nodes.find(child); it!=changed_nodes.end()) {
                    node->children[i]=changed_nodes[child];
                    node->dirty=true;
                }
            }
            if (node->dirty==true) {
                PageId old_page_id = node->page_id;
                node->page_id = next_page_id_++;
                if (old_page_id==root_id) root_id_=node->page_id;

                write_node(pager_, *node);
                page_table_[node->page_id]=node;
                changed_nodes[old_page_id] = node->page_id;
                node->dirty=false;
                page_table_.erase(old_page_id);
            }
            stack.pop_back();
        }
        Bytes page0;
        append_int<PageId>(page0, root_id_);
        append_int<PageId>(page0, next_page_id_);
        pager_.sync();
        pager_.write_page(0, page0);
        pager_.sync();
        return root_id_;
    }


private:
    PageId next_page_id_ = 1;
    PageId root_id_;
    Pager pager_;
    std::unordered_map<PageId, std::shared_ptr<Node>> page_table_;
};
