#include <cassert>
#include <iostream>

#include "pager.hpp"

static Bytes bytes_of(const char* text) {
    Bytes out;
    while (*text) out.push_back(static_cast<std::byte>(*text++));
    return out;
}

template <typename Fn>
static bool throws(Fn fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

int main() {
    const std::filesystem::path path = "/mnt/d/projs/epsilondb/testdata/pager.edb";
    std::filesystem::create_directories(path.parent_path());
    std::filesystem::remove(path);

    Node leaf(5, 0);
    leaf.entries[bytes_of("apple")] = bytes_of("red");
    leaf.entries[bytes_of("banana")] = bytes_of("yellow");

    Node internal(2, 1);
    internal.pivots = {bytes_of("m")};
    internal.children = {5, 7};
    internal.buffer.emplace(bytes_of("kiwi"), Message{RecordType::Delete, bytes_of("kiwi"), {}});

    {
        Pager pager(path);
        assert(pager.page_count() == 0);
        write_node(pager, leaf);
        write_node(pager, internal);
        pager.sync();
    }

    Pager pager(path);
    assert(pager.page_count() == 6); // pages 0..5, page 5 being the last written
    assert(encode_node(*read_node(pager, 5)) == encode_node(leaf));
    assert(encode_node(*read_node(pager, 2)) == encode_node(internal));
    assert(throws([&] { pager.read_page(100); }));
    assert(throws([&] { read_node(pager, 3); })); // never written: all zeros
    assert(throws([&] { pager.write_page(0, Bytes(PAGE_SIZE + 1)); }));

    std::cout << "pager ok\n";
}
