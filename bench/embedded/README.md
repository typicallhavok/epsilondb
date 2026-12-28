# Embedded benchmark: EpsilonDB vs SQLite vs RocksDB

Compares three index designs inside one process, with no network or server:

| engine    | index          |
|-----------|----------------|
| EpsilonDB | B-epsilon tree |
| SQLite    | B-tree         |
| RocksDB   | LSM tree       |

## Run it

From Git Bash on Windows (with Docker Desktop) or from Linux, at any directory:

```bash
bench/embedded/run.sh                                   # full run
SCALE=0.01 REPEATS=1 OUT=/tmp/s.csv RAW=/tmp/r.csv bench/embedded/run.sh   # smoke test
```

Run the full benchmark on an otherwise idle machine. Results: the medians in
`bench/results/embedded.csv`, every single run in `bench/embedded/out/raw.csv`.

Everything is built and run inside a Docker image (`epsbench-embedded`); data
lives on the named volume `epsbench-embedded-data`, not on a Windows bind mount. The
script removes the container and the volume when it ends.

| variable     | default | meaning |
|--------------|---------|---------|
| `SCALE`      | 1       | multiplies record and operation counts |
| `REPEATS`    | 3       | runs of each engine and payload; the median is reported |
| `PAYLOADS`   | `small medium large` | |
| `ENGINES`    | `epsilondb sqlite rocksdb` | |
| `CPUS`, `MEM` | 4, 4g  | container limits, the same for every engine |
| `CACHE_MB`   | 256     | each engine's own cache budget |
| `LOAD_BATCH` | 1       | records per commit during the load |
| `THREADS`    | 16      | writers in the concurrent durable phase |
| `OUT`, `RAW` | see above | output files |
| `EXTRA`      |         | more options for the program: `--verify-all`, `--sqlite-page N` |

## Data

Keys are 16 bytes (`k` and 15 digits). Values are random bytes, so they do not
compress, and compression is off anyway. Every engine gets the same keys and
values in the same order.

| payload | value  | records at `SCALE=1` | keys + values |
|---------|--------|----------------------|---------------|
| small   | 100 B  | 1,000,000            | 116 MB |
| medium  | 1 KiB  | 200,000              | 208 MB |
| large   | 8 KiB  | 30,000               | 246 MB |

## Phases

Each run is a new container and a new database. The phases run in this order,
and the database is closed and reopened between them.

| phase       | what | commits |
|-------------|------|---------|
| `load`      | insert every record once, in random order | relaxed, one per record |
| `read_hit`  | 100,000 random lookups of stored keys | |
| `read_miss` | 100,000 lookups of keys that were never stored, inside the key range | |
| `scan_100`  | 2,000 range scans of 100 records from random starts | |
| `overwrite` | as many overwrites as there are records, random keys | relaxed |
| `durable_1t`  | 500 overwrites, one thread | synced |
| `durable_16t` | 3,200 overwrites, 16 threads | synced |
| `durable_16t_app_batching` | SQLite only, see below | synced |

Before `read_hit`, 100,000 unmeasured lookups warm the engine's cache.

**Relaxed** means a commit returns once the OS has it: it survives a crash of
the process, not a power cut. **Synced** means it is on disk when the call
returns. Checkpoints, flushes and compactions sync in both modes.

## Settings

Common: a 256 MiB cache budget and a 64 MiB log limit for every engine, buffered
I/O through the OS page cache, no memory mapping, no compression, compiled with
`-O3` (the libraries are Debian trixie's packages).

**EpsilonDB**: the default shape (16 KiB pages, fanout 32) for 100 B and 1 KiB
values, the `large` profile (32 KiB, fanout 64) for 8 KiB; `cache_bytes` 256 MiB;
`sync_writes` as the phase needs; defaults otherwise (64 MiB log limit, Bloom
filters on). Changed nodes are held in memory until a checkpoint, on top of the
cache budget: see the peak memory column.

**SQLite**: `WITHOUT ROWID` table with a blob primary key, prepared statements,
`journal_mode=WAL`, `synchronous=FULL` (synced) or `NORMAL` (relaxed),
`locking_mode=EXCLUSIVE`, `cache_size` 256 MiB, `mmap_size=0`,
`wal_autocheckpoint` at 64 MiB of log (larger than SQLite's default of about
4 MiB, to match EpsilonDB). Page size 4 KiB for small, 8 KiB for medium, 4 KiB
for large values. These were chosen for where the records land: at 4 KiB a
1 KiB value does not fit beside its key and spills into a mostly empty overflow
page, while an 8 KiB value fills two overflow pages well. A small calibration
(3,000 large records, 8 MiB cache) agreed: for medium values 8 KiB pages beat 4
and 16 KiB; for large values 4 KiB pages read more slowly than 64 KiB ones (about
1.5x) but overwrite much faster (about 6x) and take less space. To check the
other choice, run with `PAYLOADS=large ENGINES=sqlite EXTRA="--sqlite-page 65536"`.

One connection is shared behind a mutex. SQLite has no group commit, so with 16
threads it syncs once per write. `durable_16t_app_batching` shows what an
application can add on top: one writer commits everything queued as a single
transaction. Compare the other engines' `durable_16t` with both SQLite rows.

**RocksDB**: leveled compaction; block cache 192 MiB and a 64 MiB memtable (the
same 256 MiB in total; a second memtable can exist briefly);
`target_file_size_base` 64 MiB, `max_bytes_for_level_base` 256 MiB,
`max_background_jobs` 4, Bloom filter of 10 bits per key,
`WriteOptions.sync` true (synced) or false (relaxed). No BlobDB.

## Columns

- `ops_per_sec`: operations over the time of the operations themselves
  (`ops_per_sec_min`/`max`: spread over the repeats). For `scan_100` one
  operation is one scan of 100 records.
- `settle_seconds`, `settled_ops_per_sec`: the time the engine then needed to
  catch up (EpsilonDB checkpoint; SQLite `wal_checkpoint(TRUNCATE)`; RocksDB
  flush and wait for compactions), and the rate with that time included. Use
  the settled rate when comparing bulk writes: it charges work put off.
- `write_amp`: `write_bytes` from `/proc/self/io` over the phase, settling and
  closing included, divided by the key and value bytes written in the phase.
- `space_amp`: disk space of the database directory after settling and closing,
  divided by the key and value bytes of the live records.
- `p50_us`, `p99_us`: latency of one operation, in microseconds.
- `peak_rss_mb`: highest resident memory of the process during the phase,
  including the benchmark's own few tens of MB.
- Empty cells: not measured for that phase.

## Limits of this benchmark

- **Reads mostly come from the OS page cache.** The data sets (116 to 246 MB)
  are larger than the 64 MiB engine caches but far smaller than RAM. The read
  figures measure the CPU and system call cost of each read path, not disk
  seeks. A lower `MEM` limit makes the page cache scarcer; this has not been
  tried.
- **The data sets are small.** LSM and B-tree write amplification both grow
  with data size; with these sizes RocksDB has few levels. Do not extrapolate.
- **One machine, virtual disk.** Docker Desktop runs in a WSL2 virtual machine
  on a virtual disk file. Sync latency there, and whether the host honours a
  flush, differ from a Linux server with its own SSD. Durable figures are the
  least portable.
- **The cache budget is not a memory cap.** EpsilonDB keeps changed nodes in
  memory beyond its budget until the next checkpoint; its Bloom filters and
  RocksDB's index and filter blocks are also outside the budget. Read
  `peak_rss_mb` next to the speeds.
- **`write_bytes` counts when a cached page first becomes dirty.** Rewriting a
  page that is still waiting for writeback is not counted again, so relaxed
  phases depend somewhat on when the kernel writes back. File system journal
  and SSD-internal writes are not counted at all.
- **Short durable phases.** A few thousand writes may not trigger a checkpoint
  or a compaction while running; the settle step adds one at the end, which
  weighs on `write_amp` of these phases. Compare `write_amp` on `load` and
  `overwrite`.
- **Reads are single threaded.** EpsilonDB holds one mutex around its tree, so
  it would not scale with reader threads as RocksDB does. This is not measured.
- **The load commits one record at a time** in all three. Larger commits would
  raise SQLite's and RocksDB's load speed a lot. With `LOAD_BATCH` above 1 the
  comparison is not equal: EpsilonDB's `put_async` still syncs whenever 64 KiB
  of log is pending, even with `sync_writes` off.
- **Three index designs, also three code bases.** Differences come from the
  quality and maturity of the implementations as much as from the trees.
