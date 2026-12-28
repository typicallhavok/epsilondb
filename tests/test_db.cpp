// The database: durability, crashes, recovery and concurrent use.

#include <atomic>
#include <csignal>
#include <fstream>
#include <thread>
#include <sys/resource.h>
#include <sys/wait.h>

#include "test.hpp"

using namespace testing;

static Model contents(DB& db) {
    return db.range_scan({}, Bytes(1100, std::byte{0xFF}));
}

static void overwrite(const std::filesystem::path& file, std::uint64_t offset, std::size_t length) {
    std::fstream stream(file, std::ios::in | std::ios::out | std::ios::binary);
    stream.seekp(static_cast<std::streamoff>(offset));
    for (std::size_t i = 0; i < length; i++) stream.put('\x5A');
}

TEST(writes_survive_reopen_with_and_without_the_log) {
    const TempDir dir;
    Model model;
    {
        DB db(dir.path());
        for (int i = 0; i < 2000; i++) {
            db.put(key_of(i), to_bytes("value" + std::to_string(i)));
            model[key_of(i)] = to_bytes("value" + std::to_string(i));
        }
        for (int i = 0; i < 2000; i += 3) {
            db.del(key_of(i));
            model.erase(key_of(i));
        }
        CHECK(contents(db) == model);
    }
    {
        DB db(dir.path());
        CHECK(contents(db) == model);
    }
    std::filesystem::remove(dir / "wal.log"); // closing took a checkpoint
    DB db(dir.path());
    CHECK(contents(db) == model);
}

TEST(limits_are_enforced) {
    const TempDir dir;
    DB db(dir.path());
    const std::size_t key = db.options().max_key_size();
    const std::size_t value = db.options().max_value_size();
    db.put(Bytes(key), Bytes(value));
    CHECK_THROWS(db.put(Bytes(key + 1), Bytes{}));
    CHECK_THROWS(db.put(Bytes{}, Bytes(value + 1)));
    CHECK_THROWS(db.del(Bytes(key + 1)));
    CHECK(db.get(Bytes(key)) == Bytes(value));
}

TEST(del_reports_whether_the_key_existed) {
    const TempDir dir;
    DB db(dir.path());
    db.put("a", "1");
    CHECK(db.del_async(to_bytes("a")).existed);
    CHECK(!db.del_async(to_bytes("a")).existed);
    CHECK(!db.get("a"));
}

TEST(a_directory_is_opened_once) {
    const TempDir dir;
    DB db(dir.path());
    CHECK_THROWS(DB(dir.path()));
}

TEST(a_crash_while_creating_is_recovered) {
    const TempDir dir;
    { DB db(dir.path()); }
    // Creation writes the empty root first: here the superblock never followed it.
    std::fstream file(dir / "data.edb", std::ios::in | std::ios::out | std::ios::binary);
    for (std::size_t i = 0; i < 2 * 16384; i++) file.put('\0');
    file.close();
    DB db(dir.path());
    db.put("a", "1");
    CHECK(db.get("a") == to_bytes("1"));
}

TEST(a_torn_superblock_falls_back_to_the_previous_save) {
    const TempDir dir;
    {
        BEpsilon tree(dir / "data"); // save 1: empty
        tree.put(to_bytes("a"), to_bytes("first"));
        tree.save(); // save 2, in slot 0
        tree.put(to_bytes("a"), to_bytes("second"));
        tree.save(); // save 3, in slot 1
    }
    overwrite(dir / "data", 16384 + 40, 4); // the second slot is one page in
    {
        BEpsilon tree(dir / "data");
        CHECK(tree.get(to_bytes("a")) == to_bytes("first"));
    }
    overwrite(dir / "data", 40, 4);
    CHECK_THROWS(BEpsilon(dir / "data")); // both damaged: refuse, do not start empty
}

// Writers report each key only after put returns; the process is then killed.
TEST(acknowledged_writes_survive_a_kill) {
    for (int round = 0; round < 8; round++) {
        const TempDir dir;
        int pipe_ends[2];
        CHECK(::pipe(pipe_ends) == 0);
        const pid_t writer = ::fork();
        if (writer == 0) {
            ::close(pipe_ends[0]);
            Options options;
            options.wal_limit_bytes = 40000; // checkpoints in the middle of the writes
            options.cache_bytes = 0;
            DB* db = new DB(dir.path(), options);
            std::vector<std::thread> threads;
            for (int t = 0; t < 8; t++) {
                threads.emplace_back([&, t] {
                    for (int i = t; i < 100000; i += 8) {
                        db->put(key_of(i), Bytes(80, static_cast<std::byte>(i)));
                        if (::write(pipe_ends[1], &i, sizeof(i)) != sizeof(i)) ::_exit(1);
                    }
                });
            }
            for (auto& thread : threads) thread.join();
            ::_exit(0);
        }
        ::close(pipe_ends[1]);
        std::vector<int> acknowledged;
        int key = 0;
        while (acknowledged.size() < 100 + round * 300u && ::read(pipe_ends[0], &key, sizeof(key)) == sizeof(key)) {
            acknowledged.push_back(key);
        }
        ::kill(writer, SIGKILL);
        ::waitpid(writer, nullptr, 0);
        while (::read(pipe_ends[0], &key, sizeof(key)) == sizeof(key)) acknowledged.push_back(key);
        ::close(pipe_ends[0]);

        DB db(dir.path());
        CHECK(acknowledged.size() >= 100);
        for (const int i : acknowledged) CHECK(db.get(key_of(i)) == Bytes(80, static_cast<std::byte>(i)));
    }
}

// Automatic checkpoints reuse the log's space. A crash at any point after that must
// give back exactly the values written, never one left over in the log.
TEST(a_crash_with_a_recycled_log_gives_the_newest_values) {
    constexpr int KEYS = 40;
    for (int puts = 1; puts < 700; puts += 23) {
        const TempDir dir;
        Options options;
        options.wal_limit_bytes = 6000; // a checkpoint every hundred puts or so
        const pid_t writer = ::fork();
        if (writer == 0) {
            DB db(dir.path(), options);
            for (int i = 0; i < puts; i++) db.put(key_of(i % KEYS), key_of(i));
            ::_exit(0); // no checkpoint on the way out
        }
        int status = 0;
        ::waitpid(writer, &status, 0);
        CHECK(status == 0);

        Model model;
        for (int i = 0; i < puts; i++) model[key_of(i % KEYS)] = key_of(i);
        DB db(dir.path(), options);
        CHECK(contents(db) == model);
    }
}

// Readers share the tree while the cache is far too small, so they load and drop
// nodes under each other; some keys are still in buffers. Run with the sanitizers.
TEST(many_readers_at_once) {
    const TempDir dir;
    Options options = Options::profile("small");
    options.cache_bytes = 0;
    options.sync_writes = false;
    constexpr int KEYS = 6000;
    {
        DB db(dir.path(), options);
        for (int i = 0; i < KEYS; i++) db.put(key_of(i), key_of(i));
    }
    DB db(dir.path(), options);
    for (int i = 0; i < KEYS; i += 7) db.put(key_of(i), key_of(i + 1));
    const auto expected = [](int i) { return key_of(i % 7 == 0 ? i + 1 : i); };

    std::atomic<int> wrong{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 8; t++) {
        readers.emplace_back([&, t] {
            std::mt19937 random(t);
            for (int n = 0; n < 1500; n++) {
                const int i = static_cast<int>(random() % (KEYS - 20));
                if (db.get(key_of(i)) != expected(i)) wrong++;
                if (db.get(key_of(KEYS + i))) wrong++;
                if (n % 10 != 0) continue;
                const auto pairs = db.range_scan(key_of(i), key_of(i + 20));
                int next = i;
                for (const auto& [key, value] : pairs) {
                    if (key != key_of(next) || value != expected(next)) wrong++;
                    next++;
                }
                if (next != i + 20) wrong++;
            }
        });
    }
    for (auto& reader : readers) reader.join();
    CHECK(wrong == 0);
}

TEST(a_writer_gets_in_while_readers_keep_coming) {
    const TempDir dir;
    Options options;
    options.sync_writes = false;
    DB db(dir.path(), options);
    for (int i = 0; i < 1000; i++) db.put(key_of(i), key_of(i));
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (int t = 0; t < 8; t++) {
        readers.emplace_back([&] {
            while (!stop) db.range_scan(key_of(0), key_of(1000));
        });
    }
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; i++) db.put(key_of(i), key_of(i + 1));
    const auto took = std::chrono::steady_clock::now() - start;
    stop = true;
    for (auto& reader : readers) reader.join();
    CHECK(took < std::chrono::seconds(30));
}

TEST(readers_and_writers_at_once) {
    const TempDir dir;
    Options options;
    options.cache_bytes = 0;
    options.wal_limit_bytes = 50000;
    auto db = std::make_unique<DB>(dir.path(), options);
    constexpr int WRITERS = 6;
    std::vector<Model> models(WRITERS);
    std::atomic<bool> stop{false};
    std::atomic<int> wrong{0};
    std::vector<std::thread> writers;
    for (int t = 0; t < WRITERS; t++) {
        writers.emplace_back([&, t] {
            std::mt19937 random(t);
            for (int i = 0; i < 600; i++) {
                const Bytes key = key_of(t * 1000 + random() % 200);
                if (random() % 4 == 0) {
                    db->del(key);
                    models[t].erase(key);
                    if (db->get(key)) wrong++;
                } else {
                    const Bytes value = random_bytes(random, 150);
                    db->put(key, value);
                    models[t][key] = value;
                    if (db->get(key) != value) wrong++;
                }
                if (i % 251 == 250) db->checkpoint();
            }
        });
    }
    std::thread reader([&] {
        while (!stop) {
            contents(*db);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    for (auto& writer : writers) writer.join();
    stop = true;
    reader.join();

    Model all;
    for (const Model& model : models) all.insert(model.begin(), model.end());
    CHECK(wrong == 0);
    CHECK(contents(*db) == all);
    db.reset();
    db = std::make_unique<DB>(dir.path(), options);
    CHECK(contents(*db) == all);
}

TEST(without_sync_the_data_survives_a_process_crash) {
    const TempDir dir;
    const pid_t writer = ::fork();
    if (writer == 0) {
        Options options;
        options.sync_writes = false;
        DB* db = new DB(dir.path(), options);
        for (int i = 0; i < 1000; i++) db->put(key_of(i), to_bytes("v"));
        ::_exit(0); // no destructor, no checkpoint
    }
    int status = 0;
    ::waitpid(writer, &status, 0);
    CHECK(status == 0);
    DB db(dir.path());
    CHECK(contents(db).size() == 1000);
}

// Runs `work` in a child process whose files cannot grow past `limit`, as if the
// disk were full. Returns true if the child's checks all held.
template <typename Work>
static bool with_full_disk(Work work) {
    const pid_t child = ::fork();
    if (child == 0) {
        ::signal(SIGXFSZ, SIG_IGN); // report the failed write instead of being killed
        try {
            work();
        } catch (const Failure& failure) {
            std::cerr << failure.message << "\n";
            ::_exit(1);
        } catch (const std::exception& error) {
            std::cerr << "threw: " << error.what() << "\n";
            ::_exit(1);
        }
        ::_exit(0);
    }
    int status = 0;
    ::waitpid(child, &status, 0);
    return status == 0;
}

static void limit_file_size(rlim_t bytes) {
    rlimit limit{};
    ::getrlimit(RLIMIT_FSIZE, &limit);
    limit.rlim_cur = bytes;
    ::setrlimit(RLIMIT_FSIZE, &limit);
}

TEST(a_failed_checkpoint_never_shows_wrong_values) {
    const TempDir dir;
    CHECK(with_full_disk([&] {
        DB db(dir.path());
        for (int i = 0; i < 4000; i++) db.put(key_of(i), Bytes(100, std::byte{1}));
        db.checkpoint();
        for (int i = 0; i < 4000; i += 2) db.put(key_of(i), Bytes(100, std::byte{2}));
        limit_file_size(5 * 4096); // the checkpoint can write only the first few pages
        CHECK_THROWS(db.checkpoint());
        CHECK_THROWS(db.get(key_of(1))); // refused, rather than answered from stale pages
        CHECK_THROWS(db.put(key_of(1), Bytes{}));
    }));
    DB db(dir.path());
    for (int i = 0; i < 4000; i++) {
        CHECK(db.get(key_of(i)) == Bytes(100, static_cast<std::byte>(i % 2 == 0 ? 2 : 1)));
    }
}

TEST(nothing_is_accepted_after_a_failed_log_write) {
    for (const bool sync : {false, true}) {
        const TempDir dir;
        const TempDir crashed;
        CHECK(with_full_disk([&] {
            Options options;
            options.sync_writes = sync;
            DB db(dir.path(), options);
            db.put("before", "1");
            limit_file_size(sizeof(LogHeader) + 8 + 6 + 1 + 10); // ten bytes past the first record
            CHECK_THROWS(db.put("torn", "2"));
            limit_file_size(RLIM_INFINITY); // the disk has room again
            CHECK_THROWS(db.put("after", "3"));
            // What a crash at this point would leave behind.
            std::filesystem::copy(dir.path(), crashed.path(), std::filesystem::copy_options::recursive |
                                                                   std::filesystem::copy_options::overwrite_existing);
        }));
        DB db(crashed.path());
        CHECK(db.get("before") == to_bytes("1"));
        CHECK(!db.get("after"));
    }
}

TEST(an_old_log_that_reappears_does_not_bring_back_old_values) {
    const TempDir dir;
    const TempDir saved;
    Options options;
    options.wal_limit_bytes = 1 << 30;
    {
        DB db(dir.path(), options);
        db.put("k", "old");
        db.put_async(to_bytes("k"), to_bytes("new")); // still only buffered
        db.checkpoint();
    }
    // As if a power cut had undone the emptying of the log just after the checkpoint.
    {
        DB db(dir.path(), options);
        db.put("x", "1");
        db.put("k", "older");
        db.put_async(to_bytes("k"), to_bytes("newest"));
        Wal(dir / "wal.log").sync();
        std::filesystem::copy_file(dir / "wal.log", saved / "wal.log");
        db.checkpoint();
    }
    const auto before = std::filesystem::file_size(saved / "wal.log");
    CHECK(before > 0);
    std::filesystem::copy_file(saved / "wal.log", dir / "wal.log", std::filesystem::copy_options::overwrite_existing);
    DB db(dir.path(), options);
    CHECK(db.get("x") == to_bytes("1"));
}

TEST(lost_superblocks_are_not_a_new_database) {
    const TempDir dir;
    {
        DB db(dir.path());
        db.put("a", "1");
    }
    std::fstream file(dir / "data.edb", std::ios::in | std::ios::out | std::ios::binary);
    for (std::size_t i = 0; i < 2 * 16384; i++) file.put('\0');
    file.close();
    const auto size = std::filesystem::file_size(dir / "data.edb");
    CHECK_THROWS(DB(dir.path()));
    CHECK(std::filesystem::file_size(dir / "data.edb") == size);
}

TEST_MAIN()
