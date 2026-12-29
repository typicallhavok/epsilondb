# EpsilonDB

A key-value database written from scratch in C++20. Its index is a **Bε-tree**, which
buffers writes inside the tree and moves them down in batches. It runs as a server
that speaks the Redis protocol, so `redis-cli` and Redis client libraries work with it.

- Bε-tree on copy-on-write pages with two checksummed superblocks
- Write-ahead log with group commit: concurrent writers share disk syncs
- Acknowledged writes are on disk (or, with `--sync no`, handed to the OS)
- Range scans, node cache, Bloom filters, free page reuse
- One dependency, zlib; Linux

## Quick start

### Docker

```sh
docker run -d --name epsilondb -p 127.0.0.1:7379:7379 \
    -v epsilondb-data:/data typicallhavok/epsilondb
docker exec -it epsilondb epsilondb cli
```

Or from a copy of the source, `docker compose up -d`.

### Linux (Debian, Ubuntu, Fedora, Arch)

```sh
git clone https://github.com/typicallhavok/epsilondb
cd epsilondb
sudo bash packaging/install.sh
epsilondb cli
```

This builds it, installs `/usr/local/bin/epsilondb`, and starts a systemd service that
listens on this machine only. Settings are in `/etc/epsilondb/epsilondb.conf`.
`sudo bash packaging/uninstall.sh` removes it and keeps your data.

### From source

Needs CMake 3.20, a C++20 compiler and zlib.

```sh
cmake -S . -B build && cmake --build build -j
ctest --test-dir build
./build/epsilondb server --dir ./data
```

## Using it

```
127.0.0.1:7379> SET user:1 alice
OK
127.0.0.1:7379> GET user:1
"alice"
127.0.0.1:7379> RANGE user: user;
1) "user:1"
2) "alice"
```

| Command | |
|---|---|
| `GET` `SET` `DEL` `EXISTS` | single keys; `DEL` and `EXISTS` take several |
| `MSET` `MGET` | many keys in one request |
| `RANGE start end [LIMIT n]` | keys and values in order, `end` excluded; `-` and `+` are the ends; 1,000 pairs unless given, at most 10,000 |
| `PING` `ECHO` `INFO` | health and statistics |
| `SAVE` | checkpoint now |
| `AUTH` | password, when the server has one |

Only these commands exist. There are no expiry times, data types or transactions.

The library can also be used inside a C++ program:

```cpp
#include "db/db.hpp"

DB db("./data");
db.put("user:1", "alice");              // durable when it returns
auto value = db.get("user:1");          // std::optional<Bytes>
db.range_scan(to_bytes("a"), to_bytes("z"), 100);
db.del("user:1");
```

## Configuration

Each flag can also be set as an environment variable: `--cache-mb` is
`EPSILONDB_CACHE_MB`. `epsilondb --help` lists them all. Set a password before
listening on anything but `127.0.0.1`; there is no TLS.

| Setting | Default | |
|---|---|---|
| `--cache-mb` | 256 | memory for cached nodes |
| `--wal-mb` | 64 | log size that triggers a checkpoint |
| `--sync` | yes | wait for the disk on every write |
| `--bloom` | yes | Bloom filters for missing keys |

The shape of the tree is chosen when a database is created, by the size of your values:

| `--profile` | Values up to | Page | Fanout |
|---|---|---|---|
| `small` | 1 KiB | 4 KiB | 16 |
| `medium` (default) | 4 KiB | 16 KiB | 32 |
| `large` | 8 KiB | 32 KiB | 64 |

For values up to 16 KiB use `--page-size 65536 --fanout 64`. Keys are at most
page size / 32 bytes, never more than 256.

These were picked by measurement (`bench/tune.sh`, 16 byte keys, about 100 to 200 MB
of data, one machine):

- The default scans ranges 1.5 to 2 times faster than 4 KiB pages and reads single
  keys about as fast.
- A 256 MiB cache read about 1.8 times faster than 64 MiB; 1 GiB added little.
- A 64 MiB log limit wrote 4.7 bytes to disk per byte stored, against 8.4 at 16 MiB.
- Reusing the free page freed first or the one freed last made no measurable difference.

## How it works

A write is logged, then added as a message to the root of the tree. When a node's
buffer fills, the messages for one child move down together, so one page write carries
many changes. A read checks the buffers on its way down. Checkpoints write changed
nodes to new pages and then switch a superblock, so a crash always leaves a complete
tree. More in [docs/architecture.md](docs/architecture.md).

## Benchmarks

Medians of 3 runs on one machine (i5-11320H, NVMe SSD, Docker on WSL 2), 100 byte
values, a 256 MB cache for every database. All results, including 1 KiB and 8 KiB
values, are on the landing page (`site/`) and in `bench/results/`.

### As an embedded library

| | EpsilonDB | SQLite | RocksDB |
|---|---|---|---|
| Inserts/s, one per commit | 195k | 22k | 208k |
| Overwrites/s | 183k | 64k | 203k |
| Durable writes/s, 1 thread | 1.4k | 0.6k | 0.6k |
| Durable writes/s, 16 threads | 8.7k | 3.8k | 4.4k |
| Point reads/s | 441k | 450k | 342k |
| Range scans of 100/s | 59k | 41k | 21k |
| Reads of missing keys/s | 473k | 513k | 1,499k |
| Bytes written per byte stored | 4.9 | 93 | 2.2 |
| Bytes on disk per byte stored | 3.0 | 1.2 | 1.0 |

SQLite's 16 thread figure has the application combine writes into transactions. Log
settings are each library's defaults. With 1 KiB values point reads are level with
SQLite's and range scans are 20% slower.

### As a server

| | EpsilonDB | PostgreSQL 19 | MySQL 8.4 | MongoDB 8 |
|---|---|---|---|---|
| Reads/s, 1 connection | 13k | 9.4k | 11k | 7.4k |
| Reads/s, 16 connections | 119k | 81k | 76k | 46k |
| Reads/s, 64 connections | 176k | 73k | 78k | 48k |
| Range scans/s | 31k | 15k | 25k | 3.0k |
| Durable writes/s, 1 connection | 1.2k | 1.1k | 0.6k | 0.9k |
| Durable writes/s, 16 connections | 8.0k | 8.7k | 8.4k | 4.8k |
| Durable writes/s, 64 connections | 18k | 25k | 22k | 11k |
| Bulk load, records/s | 122k | 369k | 207k | 246k |
| Bytes written per byte stored | 5.5 | 8.4 | 14.8 | 2.4 |
| Bytes on disk per byte stored, data files | 3.1 | 1.7 | 2.2 | 1.2 |

The data fits in memory, and EpsilonDB answers a plain key lookup where the others
also run a query layer and transactions. Durable writes trail PostgreSQL at high
concurrency, bulk load is the slowest of the four, and the data takes the most space.

## Tests

```sh
ctest --test-dir build
cmake -S . -B build-asan -DEPSILONDB_SANITIZE=address,undefined   # or thread
```

The tests cover the tree against `std::map` across page shapes, recovery after
`kill -9`, torn and damaged files, a full disk, concurrent clients and bad requests.

To run them in Docker, or to reproduce the comparisons with other databases, see
[tests/README.md](tests/README.md).

## Limits

- Reads run in parallel, but one write at a time works in the tree.
- No transactions, replication, TLS or compression.
- Nodes are not merged after deletes, and the data file does not shrink.
- A checkpoint pauses writes while it runs.
- After a failed disk write the database refuses requests until it is reopened.

## License

[Apache 2.0](LICENSE). Copyright notice in [NOTICE](NOTICE).
