#include <iostream>

#include "node_codec.hpp"

// Build with: g++ -std=c++20 -g test.cpp -lz
int main() {
    Node leaf(7, 0);
    leaf.set_entry({std::byte{1}}, {std::byte{10}});
    leaf.set_entry({std::byte{2}}, {}); // empty value

    const Bytes encoded = encode_node(leaf);
    const auto copy = decode_node(encoded);

    const bool same = copy->page_id == leaf.page_id && copy->height == leaf.height && copy->entries == leaf.entries;
    std::cout << (same ? "leaf round trip ok" : "leaf round trip FAILED") << ", " << encoded.size() << " bytes\n";
    return same ? 0 : 1;
}
