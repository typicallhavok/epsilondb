//bepsilon.hpp
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <vector>
#include "message.hpp"
#include "node.hpp"
#include "store.hpp"

const int page_sizeB = 256000; //page size (B) could be 64kb or 256kb, Be shines with large nodes
const float buffer_shareE = 0.5; //buffer share (E) (half the node for buffered messages, half for pivots/pointers)


class BEpsilon {
    public:
        NodeStore store;
        PageId root_id;

        BEpsilon() {
            this->root_id = store.alloc(0);
        };

        void apply(std::shared_ptr<Node> leaf, std::vector<Message> batch) {
            for (Message message : batch) {
                RecordType type = message.type;
                switch (type) {
                    case RecordType::Upsert:
                        leaf->entries[message.key]=message.value;
                        break;
                    case RecordType::Delete:
                        leaf->entries.erase(message.key);
                        break;
                };
                if (leaf->entries.size()>4) {
                    split(leaf);
                };
            };
        };

        std::shared_ptr<Node> search(std::shared_ptr<Node> temp, const std::vector<std::byte> &key, uint64_t height=0) {
            if (temp->height==height) {
                return temp;
            }
            size_t i = route(key, *temp);
            PageId child_id = temp->children[i];
            temp = store.get(child_id);
            return search(temp, key, height);
        }

        void put(const std::vector<std::byte> &key, const std::vector<std::byte> &value) {
            Message message {RecordType::Upsert,key,value};
            std::vector<Message> batch = {message};
            std::shared_ptr<Node> searcher = store.get(root_id);
            searcher = search(searcher, key);
            apply(store.get(searcher->page_id), batch);
        };

        void del(const std::vector<std::byte> &key) {
            Message message {RecordType::Delete,key};
            std::vector<Message> batch = {message};
            std::shared_ptr<Node> searcher = store.get(root_id);
            searcher = search(searcher, key);
            apply(store.get(searcher->page_id), batch);
        };

        std::optional<std::vector<std::byte>> get(std::vector<std::byte> key) {
            std::shared_ptr<Node> searcher = store.get(root_id);
            searcher = search(searcher, key);
            if (auto it = searcher->entries.find(key); it!=searcher->entries.end()) return it->second;
            else return std::nullopt;
        };

        void split(std::shared_ptr<Node> leaf) {
            std::shared_ptr<Node> new_leaf = store.get(store.alloc(0));
            auto mid = std::next(leaf->entries.begin(), leaf->entries.size()/2);
            new_leaf->entries.insert(std::make_move_iterator(mid), std::make_move_iterator(leaf->entries.end()));
            std::vector<std::byte> pivot_key = mid->first;
            leaf->entries.erase(mid,leaf->entries.end());
            if (leaf->page_id==root_id) {
                PageId new_root = store.alloc(leaf->height+1);
                std::shared_ptr<Node> new_root_node = store.get(new_root);
                auto i_key = std::ranges::lower_bound(new_root_node->pivots, pivot_key);
                new_root_node->pivots.insert(i_key, pivot_key);
                auto i_left = std::ranges::lower_bound(new_root_node->children, leaf->page_id);
                new_root_node->children.insert(i_left, leaf->page_id);
                auto i_right = std::ranges::lower_bound(new_root_node->children, new_leaf->page_id);
                new_root_node->children.insert(i_right, new_leaf->page_id);
                root_id = new_root;
                return;
            };
            std::shared_ptr<Node> temp = store.get(root_id);
            temp = search(temp, pivot_key, leaf->height+1);
            // auto i_key = std::ranges::lower_bound(temp->pivots, pivot_key);
            // temp->pivots.insert(i_key,pivot_key);
            // auto i_left = std::ranges::lower_bound(temp->children, leaf->page_id);
            // temp->children.insert(i_left, leaf->page_id);
            // auto i_right = std::ranges::lower_bound(temp->children, new_leaf->page_id);
            // temp->children.insert(i_right, new_leaf->page_id);
            auto index = route(pivot_key, *temp);
            temp->pivots.insert(temp->pivots.begin()+index, pivot_key);
            temp->children.insert(temp->children.begin()+index+1, new_leaf->page_id);


        };
};

// bepsilon createBepsilon();
