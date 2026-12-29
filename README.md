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

Two highlights, with 100 byte values that fit in memory, a 256 MB cache for every
database, medians of 3 runs on one laptop.

| Key lookups/s, 64 connections | |
|---|---|
| **EpsilonDB** | **176k** |
| MySQL 8.4 | 78k |
| PostgreSQL 19 | 73k |
| MongoDB 8 | 48k |

| Single-record inserts/s, embedded | |
|---|---|
| **EpsilonDB** | **195k** |
| SQLite | 22k |

These are its best cases. [All results](tests/benchmark-results.md), including 1 KiB and
8 KiB values, RocksDB, and where EpsilonDB loses, are in the `tests` folder with the
[commands to reproduce them](tests/README.md).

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
