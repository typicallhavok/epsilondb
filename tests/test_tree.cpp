// The tree against a std::map, across page sizes, fanouts, caches and reopens.

#include "test.hpp"

using namespace testing;

static void compare_everything(BEpsilon& tree, const Model& model, std::mt19937& random, std::size_t keys) {
    const Bytes everything(2000, std::byte{0xFF});
    CHECK(tree.range_scan({}, everything) == model);
    for (std::size_t i = 0; i < keys; i++) {
        const auto it = model.find(key_of(i));
        const auto got = tree.get(key_of(i));
        CHECK(it == model.end() ? !got : got == it->second);
    }
    for (int i = 0; i < 50; i++) {
        const Bytes a = key_of(random() % (keys + 10));
        const Bytes b = key_of(random() % (keys + 10));
        Model expected;
        if (a < b) expected.insert(model.lower_bound(a), model.lower_bound(b));
        CHECK(tree.range_scan(a, b) == expected);
        if (expected.size() > 3) {
            const Model first = tree.range_scan(a, b, 3);
            CHECK(first.size() == 3 && std::equal(first.begin(), first.end(), expected.begin()));
        }
    }
}

// Random puts and deletes with regular checkpoints and reopens.
static void churn(const Options& options, std::size_t keys, int operations, std::size_t value_size, unsigned seed) {
    const TempDir dir;
    std::mt19937 random(seed);
    Model model;
    auto tree = std::make_unique<BEpsilon>(dir / "data", options);
    for (int i = 1; i <= operations; i++) {
        const Bytes key = key_of(random() % keys);
        if (random() % 4 == 0) {
            tree->del(key);
            model.erase(key);
        } else {
            const Bytes value = random_bytes(random, value_size);
            tree->put(key, value);
            model[key] = value;
        }
        if (i % (operations / 7) == 0) tree->save();
        if (i % (operations / 3) == 0) {
            compare_everything(*tree, model, random, keys);
            tree->save();
            tree.reset();
            tree = std::make_unique<BEpsilon>(dir / "data", options);
            compare_everything(*tree, model, random, keys);
        }
    }
}

static Options shape(std::size_t page_size, std::size_t fanout, std::size_t buffer = 0) {
    Options options;
    options.page_size = page_size;
    options.max_children = fanout;
    options.buffer_bytes = buffer;
    return options;
}

TEST(default_shape) { churn(Options{}, 3000, 20000, 100, 1); }
TEST(small_profile) { churn(Options::profile("small"), 3000, 20000, 100, 12); }
TEST(tiny_cache) {
    Options options;
    options.cache_bytes = 0; // the minimum of 8 nodes: constant eviction
    churn(options, 3000, 20000, 100, 2);
}
TEST(without_bloom_filters) {
    Options options;
    options.bloom_filters = false;
    options.cache_bytes = 0;
    churn(options, 1500, 9000, 100, 3);
}
TEST(narrow_fanout) { churn(shape(4096, 4), 3000, 15000, 200, 4); }
TEST(wide_fanout) { churn(shape(16384, 32), 4000, 20000, 200, 5); }
TEST(largest_page) { churn(shape(65536, 16), 4000, 15000, 2000, 6); }
TEST(largest_values) {
    churn(Options{}, 400, 4000, Options{}.max_value_size(), 7);
    Options large = Options::profile("large");
    large.cache_bytes = 0;
    churn(large, 400, 3000, large.max_value_size(), 8);
}
TEST(small_buffer) { churn(shape(8192, 8, 4096), 3000, 15000, 100, 9); }

TEST(newest_free_page_first) {
    Options options;
    options.reuse_newest_first = true;
    options.cache_bytes = 0;
    churn(options, 3000, 20000, 100, 10);
}

TEST(a_limited_scan_reads_only_what_it_needs) {
    const TempDir dir;
    Options options;
    options.cache_bytes = 0;
    {
        BEpsilon writer(dir / "data", options);
        for (int i = 0; i < 20000; i++) writer.put(key_of(i), Bytes(100));
        writer.save();
    }
    BEpsilon tree(dir / "data", options); // nothing cached yet
    const auto first = tree.range_scan({}, Bytes(200, std::byte{0xFF}), 5);
    CHECK(first.size() == 5 && first.begin()->first == key_of(0));
    CHECK(tree.stats().cached_nodes < 50);
    // Emptied leaves in the middle of a range are passed over.
    for (int i = 100; i < 19000; i++) tree.del(key_of(i));
    const auto across = tree.range_scan(key_of(98), key_of(20000), 4);
    CHECK(across.size() == 4 && across.contains(key_of(99)) && across.contains(key_of(19001)));
}

TEST(keys_of_any_bytes) {
    const TempDir dir;
    Options options;
    options.cache_bytes = 0;
    BEpsilon tree(dir / "data", options);
    std::mt19937 random(11);
    Model model;
    for (int i = 0; i < 20000; i++) {
        const Bytes key = random_bytes(random, i % 100 == 0 ? options.max_key_size() : 3);
        const Bytes value = random_bytes(random, 40);
        tree.put(key, value);
        model[key] = value;
        if (i % 3000 == 0) tree.save();
    }
    CHECK(tree.range_scan({}, Bytes(200, std::byte{0xFF})) == model);
    for (const auto& [key, value] : model) CHECK(tree.get(key) == value);
}

TEST(bloom_filters_never_hide_a_key) {
    const TempDir dir;
    Options options;
    options.cache_bytes = 0;
    BEpsilon tree(dir / "data", options);
    for (int i = 0; i < 20000; i += 2) tree.put(key_of(i), to_bytes("v"));
    tree.save();
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 20000; i++) CHECK(tree.get(key_of(i)).has_value() == (i % 2 == 0));
    }
}

TEST(freed_pages_are_reused) {
    const TempDir dir;
    std::size_t after_ten = 0;
    for (int session = 0; session < 3; session++) {
        BEpsilon tree(dir / "data");
        for (int round = 0; round < 30; round++) {
            for (int i = 0; i < 300; i++) tree.put(key_of(i), Bytes(100, static_cast<std::byte>(round)));
            tree.save();
            if (session == 0 && round == 9) after_ten = tree.stats().file_pages;
        }
        CHECK(tree.stats().file_pages < after_ten + after_ten / 2);
    }
}

TEST(shape_is_fixed_at_creation) {
    const TempDir dir;
    {
        BEpsilon tree(dir / "data", shape(16384, 16));
        for (int i = 0; i < 5000; i++) tree.put(key_of(i), to_bytes("v"));
        tree.save();
    }
    BEpsilon tree(dir / "data", shape(4096, 8)); // asks for another shape
    CHECK(tree.options().page_size == 16384 && tree.options().max_children == 16);
    CHECK(tree.get(key_of(4999)) == to_bytes("v"));
}

TEST(impossible_shapes_are_refused) {
    const TempDir dir;
    CHECK_THROWS(BEpsilon(dir / "a", shape(5000, 8)));
    CHECK_THROWS(BEpsilon(dir / "b", shape(4096, 64)));
    CHECK_THROWS(BEpsilon(dir / "c", shape(4096, 8, 500)));
    for (const char* name : {"small", "medium", "large"}) Options::profile(name).validate();
}

TEST_MAIN()
