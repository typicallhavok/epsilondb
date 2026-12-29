# Reproducing the headline results

Run from the repository root, on Linux or in Git Bash on Windows, with Docker. Close
other programs first. See [README.md](README.md) for the rest of the tests.

All figures: 100 byte values, 16 byte keys, 1,000,000 records, a 256 MB cache for each
database (the data fits in it), medians of 3 runs on an i5-11320H laptop with an NVMe SSD.

## Single-record inserts against SQLite

```sh
ENGINES="epsilondb sqlite" PAYLOADS=small OUT=bench/results/local/inserts.csv bench/embedded/run.sh
```

Read the `load` rows: `ops_per_sec` and `write_amp`. About 6 minutes.

| Run | EpsilonDB | SQLite | Ratio |
|---|---|---|---|
| `bench/results/embedded.csv` | 195k/s | 22k/s | 8.9x |
| A later rerun | 165k/s | 20k/s | 8.2x |

EpsilonDB writes 4.9 bytes to disk per byte stored, SQLite 93. Each insert is its own
commit and neither database syncs it (SQLite in WAL mode with `synchronous=NORMAL`).
Keys arrive in random order; sorted keys would suit SQLite's B-tree much better.

With 1,000 inserts per transaction (`bench/results/batched-inserts.csv`) the lead is much
smaller: 163k/s against 49k/s, 3.3x. SQLite's runs ranged from 35k/s to 55k/s.

```sh
LOAD_BATCH=1000 ENGINES="epsilondb sqlite" PAYLOADS=small OUT=bench/results/local/batched.csv bench/embedded/run.sh
```

## Key lookups against PostgreSQL

```sh
DBS="epsilondb postgres" SIZES=small OUT=bench/results/local/postgres.json bench/server/run.sh
```

Read the `read` rows. About 12 minutes.

| Connections | EpsilonDB | PostgreSQL 19 |
|---|---|---|
| 1 | 13k/s | 9.4k/s |
| 16 | 119k/s | 81k/s |
| 64 | 176k/s | 73k/s |

This run is `bench/results/postgres19-100b.json`. An earlier full run against
PostgreSQL 17 gave the same 2.4x at 64 connections (189k/s against 80k/s).

PostgreSQL does more for each lookup: it parses and plans SQL and keeps row versions
for transactions. It runs with default settings apart from `shared_buffers`.

## Concurrent reads and the allocated log, before and after

`before-fixes.patch` switches both off again: reads take the tree one at a time, and
the log is neither allocated ahead nor recycled.

```sh
git apply --ignore-whitespace tests/before-fixes.patch
DBS=epsilondb SIZES=small OUT=bench/results/local/before.json bench/server/run.sh
git apply -R --ignore-whitespace tests/before-fixes.patch
DBS=epsilondb SIZES=small OUT=bench/results/local/after.json bench/server/run.sh
```

| 16 connections | Before | After |
|---|---|---|
| Reads | 54k/s | 119k/s (128k/s in an earlier run) |
| Durable writes | 3.7k/s | 8.0k/s (8.1k/s in an earlier run) |

The "before" figures were measured on the code as it was then
(`bench/results/server.raw.before-fixes.jsonl`). The patch recreates it closely but
not exactly, so expect similar figures, not the same ones. The write gain comes from
allocating the log ahead; recycling keeps it after a checkpoint without filling the
file with zeros again.

## Crash safety

```sh
docker build --no-cache --build-arg RUN_TESTS=1 --progress=plain -t epsilondb-test .
```

`test_db.cpp` kills a writing process and checks every acknowledged write, fills the
disk, and damages files; `test_wal.cpp` covers torn and recycled logs. The memory and
race checker commands are in [README.md](README.md).
