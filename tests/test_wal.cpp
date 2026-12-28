// The write-ahead log: replay, damaged tails and shared syncs.

#include <fstream>
#include <thread>

#include "test.hpp"

using namespace testing;

static std::vector<Message> replay(const std::filesystem::path& path) {
    Wal wal(path);
    return wal.replay();
}

TEST(records_replay_in_order) {
    const TempDir dir;
    {
        Wal wal(dir / "log", SyncMode::Batched);
        CHECK(wal.upsert(to_bytes("a"), to_bytes("1")) == 1);
        CHECK(wal.remove(to_bytes("a")) == 2);
        CHECK(wal.upsert(to_bytes("b"), Bytes{}) == 3);
    } // closing syncs what is buffered
    const auto records = replay(dir / "log");
    CHECK(records.size() == 3);
    CHECK(records[0].type == RecordType::Upsert && records[0].value == to_bytes("1"));
    CHECK(records[1].type == RecordType::Delete && records[1].key == to_bytes("a"));
    CHECK(records[2].value.empty());
}

TEST(a_torn_tail_is_cut_off) {
    const TempDir dir;
    {
        Wal wal(dir / "log");
        wal.upsert(to_bytes("a"), to_bytes("1"));
        wal.upsert(to_bytes("b"), to_bytes("2"));
    }
    const auto full = std::filesystem::file_size(dir / "log");
    for (std::uintmax_t cut = 1; cut < 40; cut += 3) {
        std::filesystem::copy_file(dir / "log", dir / "torn", std::filesystem::copy_options::overwrite_existing);
        std::filesystem::resize_file(dir / "torn", full - cut);
        CHECK(replay(dir / "torn").size() == 1);
        CHECK(std::filesystem::file_size(dir / "torn") == full / 2);
    }
}

TEST(a_damaged_record_ends_the_log) {
    const TempDir dir;
    {
        Wal wal(dir / "log");
        for (int i = 0; i < 5; i++) wal.upsert(key_of(i), to_bytes("v"));
    }
    const auto record = std::filesystem::file_size(dir / "log") / 5;
    std::fstream file(dir / "log", std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(static_cast<std::streamoff>(2 * record + 34));
    file.put('!');
    file.close();
    CHECK(replay(dir / "log").size() == 2);
}

TEST(clear_empties_the_log) {
    const TempDir dir;
    Wal wal(dir / "log");
    const auto lsn = wal.upsert(to_bytes("a"), to_bytes("1"));
    wal.clear();
    CHECK(wal.log_size() == 0);
    wal.wait_durable(lsn); // saved elsewhere, so there is nothing to wait for
    CHECK(wal.upsert(to_bytes("b"), to_bytes("2")) == lsn + 1);
}

TEST(the_log_is_allocated_ahead) {
    const TempDir dir;
    {
        Wal wal(dir / "log");
        wal.upsert(to_bytes("a"), to_bytes("1"));
        CHECK(wal.log_size() < 100);
        CHECK(std::filesystem::file_size(dir / "log") >= 1 << 20);
        // What a crash would leave behind: the record, then zeros.
        std::filesystem::copy_file(dir / "log", dir / "crashed");
        CHECK(replay(dir / "crashed").size() == 1);
    }
    CHECK(std::filesystem::file_size(dir / "log") < 100); // closing gives the space back
}

// Recycling writes over the old records. Those still behind the new ones are intact
// and, with records of one size, start exactly where the new ones end.
TEST(a_recycled_log_ignores_what_is_left_over) {
    const TempDir dir;
    Wal wal(dir / "log", SyncMode::Batched);
    wal.recycle();
    for (int i = 0; i < 5; i++) wal.upsert(key_of(i), to_bytes("old"));
    wal.sync();
    const auto size = std::filesystem::file_size(dir / "log");
    wal.recycle();
    CHECK(wal.log_size() < 100);
    for (int i = 5; i < 7; i++) wal.upsert(key_of(i), to_bytes("new"));
    wal.sync();
    CHECK(std::filesystem::file_size(dir / "log") == size); // the space is kept

    std::filesystem::copy_file(dir / "log", dir / "crashed");
    const auto records = replay(dir / "crashed");
    CHECK(records.size() == 2);
    CHECK(records[0].key == key_of(5) && records[1].key == key_of(6));
}

// The numbering has to carry on through a restart, or left-over records would fit again.
TEST(a_recycled_log_keeps_its_numbering_after_reopening) {
    const TempDir dir;
    std::uint64_t last = 0;
    {
        Wal wal(dir / "log");
        for (int i = 0; i < 5; i++) wal.upsert(key_of(i), to_bytes("old"));
        wal.recycle();
        std::filesystem::copy_file(dir / "log", dir / "crashed");
        last = 5;
    }
    Wal wal(dir / "crashed");
    CHECK(wal.replay().empty());
    CHECK(wal.upsert(to_bytes("b"), to_bytes("2")) > last);
}

TEST(many_threads_share_syncs) {
    const TempDir dir;
    {
        Wal wal(dir / "log", SyncMode::Batched);
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; t++) {
            threads.emplace_back([&wal, t] {
                for (int i = 0; i < 200; i++) wal.wait_durable(wal.upsert(key_of(t * 1000 + i), Bytes(300)));
            });
        }
        for (auto& thread : threads) thread.join();
    }
    CHECK(replay(dir / "log").size() == 1600);
}

TEST_MAIN()
