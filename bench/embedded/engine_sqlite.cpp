// SQLite (B-tree).
//
//   table          kv(k BLOB PRIMARY KEY, v BLOB) WITHOUT ROWID, prepared statements
//   journal_mode   WAL
//   synchronous    FULL when a commit must be durable, NORMAL otherwise (in WAL mode
//                  NORMAL does not sync per commit but does sync at checkpoints)
//   locking_mode   EXCLUSIVE: one process, as with the other two; skips the shared
//                  memory index and the lock system calls on every read
//   cache_size     the cache budget
//   page_size      --sqlite-page (see README)
//   wal_autocheckpoint  64 MiB of WAL, EpsilonDB's limit (SQLite's default is ~4 MiB)
//   mmap_size      0: all three engines read with system calls
//
// One connection guarded by a mutex: SQLite allows one writer at a time, and waiting
// on a mutex avoids the sleeps of its busy handler.

#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <vector>
#include <sqlite3.h>

#include "engine.hpp"

namespace epsbench {
namespace {

class SqliteEngine : public Engine {
public:
    SqliteEngine(const std::filesystem::path& dir, const Config& config) : app_batching_(config.sqlite_app_batching) {
        // Only works before the library starts, so a failure on a later open is fine.
        sqlite3_config(SQLITE_CONFIG_MEMSTATUS, 0);
        std::filesystem::create_directories(dir);
        check(sqlite3_open_v2((dir / "kv.db").c_str(), &db_,
                              SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, nullptr),
              "open");
        const std::size_t page = config.sqlite_page;
        exec("PRAGMA page_size=" + std::to_string(page)); // takes effect only on a new database
        exec("PRAGMA locking_mode=EXCLUSIVE");
        if (query("PRAGMA journal_mode=WAL") != "wal") throw std::runtime_error("sqlite: WAL mode refused");
        exec(config.durability == Durability::Synced ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL");
        exec("PRAGMA cache_size=-" + std::to_string(config.cache_bytes / 1024));
        exec("PRAGMA wal_autocheckpoint=" + std::to_string((64 << 20) / page));
        exec("PRAGMA mmap_size=0");
        exec("CREATE TABLE IF NOT EXISTS kv(k BLOB PRIMARY KEY, v BLOB NOT NULL) WITHOUT ROWID");
        insert_ = prepare("INSERT OR REPLACE INTO kv VALUES(?1, ?2)");
        select_ = prepare("SELECT v FROM kv WHERE k = ?1");
        range_ = prepare("SELECT k, v FROM kv WHERE k >= ?1 AND k < ?2 ORDER BY k");
        begin_ = prepare("BEGIN IMMEDIATE");
        commit_ = prepare("COMMIT");
    }

    ~SqliteEngine() override {
        for (sqlite3_stmt* statement : {insert_, select_, range_, begin_, commit_}) sqlite3_finalize(statement);
        sqlite3_close(db_);
    }

    void put(std::string_view key, std::string_view value) override {
        if (app_batching_) {
            put_grouped(key, value);
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        insert(key, value); // autocommit
    }

    void put_batch(std::span<const Write> writes) override {
        std::lock_guard<std::mutex> lock(mutex_);
        run(begin_);
        for (const Write& write : writes) insert(write.key, write.value);
        run(commit_);
    }

    bool get(std::string_view key, std::string& value) override {
        std::lock_guard<std::mutex> lock(mutex_);
        bind(select_, 1, key);
        const int code = sqlite3_step(select_);
        if (code == SQLITE_ROW) value.assign(column(select_, 0));
        else if (code != SQLITE_DONE) check(code, "select");
        sqlite3_reset(select_);
        return code == SQLITE_ROW;
    }

    void scan(std::string_view begin, std::string_view end, const Visitor& visit) override {
        std::lock_guard<std::mutex> lock(mutex_);
        bind(range_, 1, begin);
        bind(range_, 2, end);
        int code;
        while ((code = sqlite3_step(range_)) == SQLITE_ROW) visit(column(range_, 0), column(range_, 1));
        if (code != SQLITE_DONE) check(code, "scan");
        sqlite3_reset(range_);
    }

    void settle() override {
        std::lock_guard<std::mutex> lock(mutex_);
        check(sqlite3_wal_checkpoint_v2(db_, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr), "checkpoint");
    }

private:
    struct Pending {
        std::string_view key, value;
        bool done = false;
    };

    // Group commit done by the application: whoever finds no leader takes every
    // queued write and commits them as one transaction.
    void put_grouped(std::string_view key, std::string_view value) {
        Pending mine{key, value};
        std::unique_lock<std::mutex> lock(queue_mutex_);
        queue_.push_back(&mine);
        committed_.wait(lock, [&] { return mine.done || !leading_; });
        if (mine.done) return;

        leading_ = true;
        std::vector<Pending*> batch;
        batch.swap(queue_);
        lock.unlock();
        {
            std::lock_guard<std::mutex> database(mutex_);
            run(begin_);
            for (const Pending* pending : batch) insert(pending->key, pending->value);
            run(commit_);
        }
        lock.lock();
        for (Pending* pending : batch) pending->done = true;
        leading_ = false;
        committed_.notify_all();
    }

    void check(int code, const char* what) const {
        if (code != SQLITE_OK) {
            throw std::runtime_error(std::string("sqlite ") + what + ": " + (db_ ? sqlite3_errmsg(db_) : "no handle"));
        }
    }

    void exec(const std::string& sql) {
        check(sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, nullptr), sql.c_str());
    }

    // The first column of the first row.
    std::string query(const std::string& sql) {
        sqlite3_stmt* statement = prepare(sql.c_str());
        std::string result;
        if (sqlite3_step(statement) == SQLITE_ROW) {
            result = reinterpret_cast<const char*>(sqlite3_column_text(statement, 0));
        }
        sqlite3_finalize(statement);
        return result;
    }

    sqlite3_stmt* prepare(const char* sql) {
        sqlite3_stmt* statement = nullptr;
        check(sqlite3_prepare_v2(db_, sql, -1, &statement, nullptr), sql);
        return statement;
    }

    void bind(sqlite3_stmt* statement, int index, std::string_view bytes) {
        check(sqlite3_bind_blob(statement, index, bytes.data(), static_cast<int>(bytes.size()), SQLITE_STATIC), "bind");
    }

    static std::string_view column(sqlite3_stmt* statement, int index) {
        const auto* data = static_cast<const char*>(sqlite3_column_blob(statement, index));
        return {data, static_cast<std::size_t>(sqlite3_column_bytes(statement, index))};
    }

    void run(sqlite3_stmt* statement) {
        if (sqlite3_step(statement) != SQLITE_DONE) check(sqlite3_reset(statement), "step");
        sqlite3_reset(statement);
    }

    void insert(std::string_view key, std::string_view value) {
        bind(insert_, 1, key);
        bind(insert_, 2, value);
        run(insert_);
    }

    sqlite3* db_ = nullptr;
    sqlite3_stmt *insert_ = nullptr, *select_ = nullptr, *range_ = nullptr, *begin_ = nullptr, *commit_ = nullptr;
    std::mutex mutex_; // guards the connection

    const bool app_batching_;
    std::mutex queue_mutex_;
    std::condition_variable committed_;
    std::vector<Pending*> queue_;
    bool leading_ = false;
};

} // namespace

std::unique_ptr<Engine> open_sqlite(const std::filesystem::path& dir, const Config& config) {
    return std::make_unique<SqliteEngine>(dir, config);
}

std::string sqlite_version_string() {
    return sqlite3_libversion();
}

} // namespace epsbench
