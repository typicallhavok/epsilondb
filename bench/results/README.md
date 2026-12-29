# Benchmark results

Measured 2026-12-28 on one machine: Intel Core i5-11320H (4 cores, 8 threads),
NVMe SSD, Docker on Windows (WSL 2). Every figure is a median of 3 runs. Keys are 16
bytes, values are random bytes. Every database gets a 256 MB cache, and the data fits
in it or close to it, so these say little about data far larger than memory.

Higher is better except for the two "per byte" rows.

## Embedded: EpsilonDB, SQLite, RocksDB

Each engine linked into the same C++ program, 4 CPUs. Operations per second.
How it works and every setting: [../embedded/README.md](../embedded/README.md).

### 100 B values, 1,000,000 records

|  | EpsilonDB | SQLite | RocksDB |
|---|---|---|---|
| Inserts, one per commit | 194,813 | 21,947 | 208,003 |
| Overwrites | 183,493 | 63,832 | 202,641 |
| Durable writes, 1 thread | 1,389 | 606 | 623 |
| Durable writes, 16 threads | 8,738 | 570 | 4,436 |
| Durable writes, 16 threads, batched by the application | - | 3,758 | - |
| Point reads | 440,674 | 449,760 | 342,205 |
| Reads of missing keys | 473,071 | 513,270 | 1,499,045 |
| Range scans of 100 | 58,824 | 40,729 | 20,638 |
| Bytes written per byte stored (inserts) | 4.94 | 93.28 | 2.19 |
| Bytes on disk per byte stored | 3.02 | 1.21 | 1.00 |

### 1 KiB values, 200,000 records

|  | EpsilonDB | SQLite | RocksDB |
|---|---|---|---|
| Inserts, one per commit | 81,960 | 7,544 | 159,090 |
| Overwrites | 64,222 | 19,279 | 172,725 |
| Durable writes, 1 thread | 1,388 | 577 | 622 |
| Durable writes, 16 threads | 8,379 | 550 | 4,600 |
| Durable writes, 16 threads, batched by the application | - | 3,662 | - |
| Point reads | 336,523 | 336,857 | 327,803 |
| Reads of missing keys | 668,043 | 433,707 | 2,060,467 |
| Range scans of 100 | 16,284 | 20,287 | 11,661 |
| Bytes written per byte stored (inserts) | 4.57 | 41.08 | 3.05 |
| Bytes on disk per byte stored | 2.71 | 1.33 | 1.01 |

### 8 KiB values, 30,000 records

|  | EpsilonDB | SQLite | RocksDB |
|---|---|---|---|
| Inserts, one per commit | 19,899 | 4,861 | 51,989 |
| Overwrites | 23,920 | 8,158 | 61,332 |
| Durable writes, 1 thread | 1,284 | 530 | 585 |
| Durable writes, 16 threads | 6,799 | 511 | 3,912 |
| Durable writes, 16 threads, batched by the application | - | 3,228 | - |
| Point reads | 175,416 | 49,676 | 241,797 |
| Reads of missing keys | 2,081,697 | 55,825 | 2,110,908 |
| Range scans of 100 | 3,075 | 3,257 | 3,402 |
| Bytes written per byte stored (inserts) | 4.23 | 4.23 | 3.02 |
| Bytes on disk per byte stored | 2.52 | 1.07 | 1.01 |

## Server: EpsilonDB, PostgreSQL 17, MySQL 8.4, MongoDB 8

One server at a time in a container (4 CPUs, 2 GB), a Go client on the same Docker
network, every acknowledged write on disk. Operations per second. Method and settings:
[../server/README.md](../server/README.md).

### 100 B values, 1,000,000 records

| Workload | EpsilonDB | PostgreSQL | MySQL | MongoDB |
|---|---|---|---|---|
| load, 4 conn. | 132,699 (p99 57.3 ms) | 398,687 (p99 29.7 ms) | 207,424 (p99 101.1 ms) | 245,843 (p99 39.4 ms) |
| mixed, 16 conn. | 16,204 (p99 2.4 ms) | 17,483 (p99 2.4 ms) | 15,588 (p99 5.0 ms) | 9,117 (p99 5.5 ms) |
| mixed-read, 16 conn. | 8,095 (p99 0.4 ms) | 8,730 (p99 0.3 ms) | 7,784 (p99 0.4 ms) | 4,561 (p99 0.9 ms) |
| mixed-write, 16 conn. | 8,108 (p99 2.8 ms) | 8,706 (p99 3.2 ms) | 7,804 (p99 5.8 ms) | 4,556 (p99 6.7 ms) |
| read, 1 conn. | 14,092 (p99 0.1 ms) | 10,067 (p99 0.2 ms) | 10,917 (p99 0.2 ms) | 7,395 (p99 0.3 ms) |
| read, 16 conn. | 128,123 (p99 0.4 ms) | 85,471 (p99 0.5 ms) | 75,940 (p99 0.6 ms) | 46,375 (p99 1.6 ms) |
| read, 64 conn. | 189,053 (p99 2.7 ms) | 80,122 (p99 3.8 ms) | 78,457 (p99 4.2 ms) | 47,723 (p99 9.5 ms) |
| scan, 16 conn. | 33,604 (p99 2.2 ms) | 15,602 (p99 11.2 ms) | 24,842 (p99 2.6 ms) | 2,974 (p99 15.2 ms) |
| write, 1 conn. | 1,206 (p99 1.2 ms) | 1,120 (p99 1.4 ms) | 645 (p99 4.3 ms) | 903 (p99 2.2 ms) |
| write, 16 conn. | 8,086 (p99 2.7 ms) | 8,812 (p99 2.8 ms) | 8,436 (p99 6.1 ms) | 4,814 (p99 6.5 ms) |
| write, 64 conn. | 18,586 (p99 7.4 ms) | 26,203 (p99 5.7 ms) | 21,795 (p99 13.2 ms) | 10,576 (p99 13.7 ms) |
| Bytes written per byte stored | 5.52 | 8.41 | 14.77 | 2.37 |
| Bytes on disk per byte stored, data files | 3.06 | 1.74 | 2.17 | 1.21 |
| Same, with logs and everything else | 3.06 | 4.55 | 4.03 | 3.02 |

### 1 KiB values, 200,000 records

| Workload | EpsilonDB | PostgreSQL | MySQL | MongoDB |
|---|---|---|---|---|
| load, 4 conn. | 48,574 (p99 794.7 ms) | 136,595 (p99 67.9 ms) | 34,703 (p99 412.2 ms) | 77,156 (p99 117.6 ms) |
| mixed, 16 conn. | 14,476 (p99 3.7 ms) | 16,103 (p99 3.2 ms) | 11,417 (p99 8.9 ms) | 6,704 (p99 7.7 ms) |
| mixed-read, 16 conn. | 7,197 (p99 0.6 ms) | 8,007 (p99 0.4 ms) | 5,673 (p99 1.8 ms) | 3,369 (p99 0.7 ms) |
| mixed-write, 16 conn. | 7,279 (p99 5.2 ms) | 8,096 (p99 5.1 ms) | 5,744 (p99 12.5 ms) | 3,336 (p99 8.3 ms) |
| read, 1 conn. | 13,541 (p99 0.1 ms) | 10,070 (p99 0.2 ms) | 7,629 (p99 0.4 ms) | 7,164 (p99 0.3 ms) |
| read, 16 conn. | 119,667 (p99 0.5 ms) | 83,445 (p99 0.5 ms) | 51,205 (p99 1.0 ms) | 44,616 (p99 1.7 ms) |
| read, 64 conn. | 168,037 (p99 3.1 ms) | 75,496 (p99 4.8 ms) | 47,521 (p99 17.9 ms) | 44,996 (p99 9.8 ms) |
| scan, 16 conn. | 11,991 (p99 4.5 ms) | 9,692 (p99 5.2 ms) | 7,107 (p99 6.3 ms) | 2,936 (p99 16.1 ms) |
| write, 1 conn. | 1,202 (p99 1.2 ms) | 1,070 (p99 1.6 ms) | 571 (p99 4.9 ms) | 736 (p99 2.7 ms) |
| write, 16 conn. | 7,327 (p99 3.5 ms) | 8,289 (p99 5.2 ms) | 4,606 (p99 27.6 ms) | 3,493 (p99 8.2 ms) |
| write, 64 conn. | 13,068 (p99 11.2 ms) | 20,994 (p99 8.4 ms) | 5,343 (p99 67.2 ms) | 10,194 (p99 11.3 ms) |
| Bytes written per byte stored | 4.69 | 4.65 | 11.97 | 2.10 |
| Bytes on disk per byte stored, data files | 2.70 | 1.18 | 1.88 | 1.05 |
| Same, with logs and everything else | 2.70 | 2.50 | 2.91 | 2.06 |

## What changed between runs

The server numbers before two changes (the log allocated ahead and reused, and reads
sharing the tree), from `server.raw.before-fixes.jsonl`, 100 B values:

| EpsilonDB | Before | After |
|---|---|---|
| Reads, 16 conn. | 53,609 | 128,123 |
| Reads, 64 conn. | 47,549 | 189,053 |
| Range scans | 11,517 | 33,604 |
| Durable writes, 1 conn. | 512 | 1,206 |
| Durable writes, 16 conn. | 3,749 | 8,086 |
| Bulk load | 104,510 | 132,699 |

## Tuning

`bench/tune.sh` sweeps page size, fanout, buffer, cache, log limit and Bloom filters.
The `shape*.csv` and `knobs-*.csv` files are from an **earlier version**, which decoded
every leaf it read; use them for the direction of each setting, not for its speed.

The default page size was picked after reads started searching pages in place
(medians of 3 runs, 256 MB cache, 64 MB log, measured before the two changes above):

| Values | Page / fanout | Load/s | Get/s | Scans/s | Written per byte | Disk per byte |
|---|---|---|---|---|---|---|
| 100 B | 4 KiB / 16 | 136k | 244k | 43k | 4.73 | 2.93 |
| 100 B | 16 KiB / 32 | 141k | 261k | 61k | 4.96 | 3.15 |
| 1 KiB | 4 KiB / 16 | 52k | 206k | 8k | 4.30 | 2.94 |
| 1 KiB | 16 KiB / 32 | 60k | 214k | 18k | 4.56 | 2.82 |

## Files

| File | What it holds |
|---|---|
| `embedded.csv` | Medians, minima, maxima, latencies and memory per engine and phase |
| `embedded.raw.csv` | Every repeat of the embedded benchmark |
| `batched-inserts.csv` | EpsilonDB and SQLite inserting 1,000 records per commit |
| `server.json` | Server medians with settings, versions and image digests |
| `server.raw.jsonl` | Every server measurement |
| `postgres19-100b.json`, `.raw.jsonl` | A later run of EpsilonDB and PostgreSQL 19, 100 B values |
| `server.raw.before-fixes.jsonl` | The server run before the two changes |
| `shape*.csv`, `knobs-*.csv` | Earlier tuning sweeps |

## Running them again

```sh
bench/embedded/run.sh    # about 15 minutes
bench/server/run.sh      # about 50 minutes
python bench/site_data.py        # landing page data
python bench/results_readme.py   # this file
```
