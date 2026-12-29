# Server benchmark

EpsilonDB against PostgreSQL 19, MySQL 8.4 and MongoDB 8, measured over the
network the way an application would use them.

The images are `postgres:19`, `mysql:8.4` and `mongo:8`. Those tags move (`mongo:8`
was 8.3.18 when this was written), so the report records each image's digest and
server version.

## Running it

Needs Docker. On Windows run it from Git Bash (Docker Desktop), not from inside WSL.
Close other heavy programs first: the client and the servers share the machine.

```sh
bench/server/run.sh             # full run
bench/server/run.sh --smoke     # a few thousand records, only checks the harness
bench/server/run.sh --repeats 5
```

The full run takes a bit over an hour. It writes `bench/results/server.json` (medians, minima, maxima, settings,
versions) and `bench/results/server.raw.jsonl` (every single measurement), and prints
a summary table. A smoke run writes `server-smoke.json`; its numbers mean nothing.

| Variable | Default | Meaning |
|---|---|---|
| `DBS` | `epsilondb postgres mysql mongodb` | which servers |
| `SIZES` | `small medium` | 100 B and 1 KiB values |
| `REPEATS` | 3 | runs of each database, each from an empty volume |
| `RECORDS_SMALL` / `RECORDS_MEDIUM` | 1000000 / 200000 | records loaded |
| `DURATION` / `WARMUP` | `10s` / `2s` | per workload and concurrency |
| `CPUS` / `MEMORY` / `CACHE_MB` | 4 / `2g` / 256 | limits of the server container |
| `LOADERS` / `BATCH` | 4 / 1000 | connections and records per request while loading |
| `ORDER` | `random` | key order of the load, or `sequential` |
| `READ_CONCURRENCY`, `WRITE_CONCURRENCY` | `1,16,64` | connections |
| `SCAN_CONCURRENCY`, `MIXED_CONCURRENCY` | `16` | connections |
| `MYSQL_BINLOG` | `off` | see below |
| `OUT` | `bench/results/server.json` | report path |

## Method

One server runs at a time, with the same CPU and memory limits, no swap, and a fresh
volume. The client is a Go program in its own container on the same Docker network.
Repeats are the outer loop, so slow drift of the machine affects all databases alike.

Each run: start the server, create the table, load, checkpoint, measure disk use,
do the usual after-load housekeeping (`VACUUM ANALYZE`, `ANALYZE TABLE`), then run
reads, range scans, the 50/50 mix and single writes, in that order.

Keys are 16 bytes (`k000000000000123`), values are random bytes so that nothing
compresses. Every database sees the same load order.

| Workload | EpsilonDB | PostgreSQL / MySQL | MongoDB |
|---|---|---|---|
| load | `MSET` of 1000 pairs | prepared `INSERT` of 1000 rows | unordered `insertMany` of 1000 |
| read | `GET` | prepared `SELECT` by primary key | `findOne` by `_id` |
| write | `SET` of an existing key | prepared `UPDATE` by primary key | `updateOne` by `_id` |
| scan | `RANGE a b LIMIT 100` | `WHERE k >= a AND k < b ORDER BY k LIMIT 100` | the same on `_id` |

Workloads are closed-loop: each connection sends its next request when the previous
one is answered. A load "operation" is one record; its latency is that of a batch.

### Durability: every acknowledged write is on disk

| Server | Setting |
|---|---|
| EpsilonDB | `EPSILONDB_SYNC=yes` (fdatasync of its log, shared by concurrent writers) |
| PostgreSQL | `fsync=on`, `synchronous_commit=on`, `full_page_writes=on` |
| MySQL | `innodb_flush_log_at_trx_commit=1`, doublewrite on, **binary log off** |
| MongoDB | write concern `w=1, j=true` |

MySQL turns its binary log on by default. It exists for replication and
point-in-time recovery, not for crash safety, and none of the other three is running
its equivalent (PostgreSQL has no second log, a lone MongoDB server has no oplog).
Leaving it on would charge MySQL a second synced log for a feature nobody else is
providing, so it is off. `MYSQL_BINLOG=on` measures the other case, with
`sync_binlog=1`.

"On disk" means what Linux inside the Docker VM reports. The VM's virtual disk and
the host below it may cache; that applies to all four equally.

### Cache

PostgreSQL `shared_buffers`, InnoDB buffer pool, WiredTiger cache and EpsilonDB
`cache_mb` are each 256 MB. They are not the same thing:

- PostgreSQL and MongoDB also lean on the OS page cache, EpsilonDB reads through it
  too, and InnoDB bypasses it (`O_DIRECT`). All of it counts against the 2 GB limit.
- EpsilonDB's figure counts pages, and its decoded nodes take more memory than that.
  `memory_peak_bytes` in the report shows what each container really reached
  (page cache included).

Nothing else is tuned. PostgreSQL, MySQL and MongoDB are otherwise as their images
ship them, and EpsilonDB runs with its defaults (16 KiB pages, fanout 32, a
checkpoint every 64 MB of log, a 256 MB cache).

### Disk metrics

All are divided by user bytes (records x (16 + value size)).

- `write_amp_cgroup`: bytes the server's container sent to the disk (`wbytes` in
  cgroup `io.stat`) from just before the load until after a checkpoint and `sync -f` (syncfs) of its volume.
  Logs, checkpoints, double writes and data pages are all in it. Without the final
  checkpoint a server that postpones page writes would look better than it is.
- `write_amp_vm_disks`: the same window from `/proc/diskstats`, for every disk of
  the Docker VM. It includes filesystem journalling and anything else running, so
  it is only a cross-check.
- `space_amp_data`: table plus primary key only (`pg_total_relation_size`, the
  `.ibd` file, `storageSize + totalIndexSize`, `data.edb`).
- `space_amp_directory` and `..._growth`: everything in the data directory,
  including logs and system files, in total and relative to the empty server.
  PostgreSQL, MySQL and MongoDB preallocate or recycle log files of tens to hundreds
  of MB, which swamps a small dataset. Compare `space_amp_data` for the index.

"Checkpoint" is `SAVE`, `CHECKPOINT`, `FLUSH TABLES kv FOR EXPORT` and `fsync`.
The MySQL one flushes the table's pages, not necessarily every undo and system page.

## What this does not show

- **It is not like for like.** PostgreSQL, MySQL and MongoDB provide transactions,
  MVCC, query planning, secondary indexes, authentication and replication.
  EpsilonDB stores keys and values and does none of that, so it does less work per
  request. The wire protocols differ too (Redis protocol, two SQL protocols, BSON).
- **Different guarantees to readers.** EpsilonDB can show a write to another
  connection shortly before that write is durable. The others do not. Acknowledged
  writes are durable in all four.
- **One machine.** Client and server compete for the same processor, everything runs
  in a virtual machine, and the network is a Docker bridge. Absolute numbers will
  differ elsewhere; on a server with a fast flush, so may the ranking of writes.
- **Both datasets fit in the 256 MB cache** (about 120 MB and 210 MB of user data),
  so point reads and range scans measure CPU and protocol, not disk. They say
  nothing about how the indexes read when the data is larger than memory. Raise
  `RECORDS_*` well past the 2 GB limit to measure that.
- **Short runs.** Ten seconds does not reach the steady state of compaction,
  checkpoints, vacuum or a fragmented file.
- **Load path.** `COPY` and `LOAD DATA` would load the SQL databases faster than
  multi-row inserts. EpsilonDB's `MSET` is not atomic; the inserts are.
- **Closed loop.** A stalled server is also sent fewer requests, so p99 understates
  what clients arriving at a fixed rate would see.
