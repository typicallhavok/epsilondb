// The node format and the pager.

#include "test.hpp"
#include "../codec/node_codec.hpp"
#include "../storage/pager.hpp"

using namespace testing;

static Node sample_leaf() {
    Node node(7, 0);
    node.set_entry(to_bytes("alpha"), to_bytes("1"));
    node.set_entry(to_bytes("beta"), Bytes{});
    node.set_entry(Bytes{}, to_bytes("empty key"));
    node.set_entry(to_bytes("alpha"), to_bytes("replaced"));
    return node;
}

static Node sample_internal() {
    Node node(9, 2);
    node.pivots = {to_bytes("g"), to_bytes("p")};
    node.children = {2, 3, 4};
    node.add_message({RecordType::Upsert, to_bytes("a"), to_bytes("value")});
    node.add_message({RecordType::Delete, to_bytes("z"), {}});
    return node;
}

TEST(leaf_round_trip) {
    const Node node = sample_leaf();
    const Bytes bytes = encode_node(node);
    CHECK(bytes.size() == encoded_size(node));
    const auto back = decode_node(bytes);
    CHECK(back->page_id == 7 && back->height == 0);
    CHECK(back->entries == node.entries);
    CHECK(back->entry_bytes == node.entry_bytes);
}

TEST(internal_round_trip) {
    const Node node = sample_internal();
    const Bytes bytes = encode_node(node);
    CHECK(bytes.size() == encoded_size(node));
    const auto back = decode_node(bytes);
    CHECK(back->pivots == node.pivots && back->children == node.children);
    CHECK(back->buffer.size() == 2 && back->buffer_bytes == node.buffer_bytes);
    CHECK(back->buffer.at(to_bytes("z")).type == RecordType::Delete);
}

TEST(damaged_nodes_are_rejected) {
    const Bytes good = encode_node(sample_internal());
    for (std::size_t i = 0; i < good.size(); i++) {
        Bytes bad = good;
        bad[i] ^= std::byte{0x40};
        CHECK_THROWS(decode_node(bad));
    }
    CHECK_THROWS(decode_node(Bytes(4096)));
    CHECK_THROWS(decode_node(std::span(good).first(good.size() - 1)));
}

TEST(pager_reads_back_pages) {
    for (const std::size_t page_size : {4096u, 16384u, 65536u}) {
        const TempDir dir;
        Pager pager(dir / "pages", page_size);
        CHECK(pager.page_count() == 0);
        Node node = sample_leaf();
        node.page_id = 5;
        write_node(pager, node);
        pager.sync();
        CHECK(pager.page_count() == 6);
        CHECK(read_node(pager, 5)->entries == node.entries);
        CHECK_THROWS(pager.read_page(6));
        CHECK_THROWS(read_node(pager, 4)); // a hole in the file
        CHECK_THROWS(pager.write_page(0, Bytes(page_size + 1)));
    }
}

TEST_MAIN()
