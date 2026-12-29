"""Writes tests/benchmark-results.md from bench/results/. Run it from the repository root."""
import csv
import json

from published import POSTGRES_VERSION, server_report

embedded = list(csv.DictReader(open("bench/results/embedded.csv", newline="")))
server = server_report()
meta = server["metadata"][0]
out = []


def table(head, rows):
    out.append("| " + " | ".join(head) + " |")
    out.append("|" + "---|" * len(head))
    out.extend("| " + " | ".join(row) + " |" for row in rows)
    out.append("")


def count(value):
    return "-" if value in ("", None) else f"{float(value):,.0f}"


def ratio(value):
    return "-" if value in ("", None) else f"{float(value):.2f}"


out.append(f"""# Benchmark results

Measured {meta["date"][:10]} on one machine: Intel Core i5-11320H (4 cores, 8 threads),
NVMe SSD, Docker on Windows (WSL 2). Every figure is a median of 3 runs. Keys are 16
bytes, values are random bytes. Every database gets a 256 MB cache, and the data fits
in it or close to it, so these say little about data far larger than memory.

Higher is better except for the two "per byte" rows.

## Embedded: EpsilonDB, SQLite, RocksDB

Each engine linked into the same C++ program, 4 CPUs. Operations per second.
How it works and every setting: [bench/embedded](../bench/embedded/README.md).
""")

NAMES = [("load", "Inserts, one per commit"), ("overwrite", "Overwrites"), ("durable_1t", "Durable writes, 1 thread"),
         ("durable_16t", "Durable writes, 16 threads"),
         ("durable_16t_app_batching", "Durable writes, 16 threads, batched by the application"),
         ("read_hit", "Point reads"), ("read_miss", "Reads of missing keys"), ("scan_100", "Range scans of 100")]
for payload, label in (("small", "100 B values"), ("medium", "1 KiB values"), ("large", "8 KiB values")):
    find = {(r["engine"], r["phase"]): r for r in embedded if r["payload"] == payload}
    engines = ("epsilondb", "sqlite", "rocksdb")
    records = int(find["epsilondb", "load"]["records"])
    out.append(f"### {label}, {records:,} records\n")
    rows = [[name] + [count(find.get((e, phase), {}).get("ops_per_sec")) for e in engines] for phase, name in NAMES]
    rows.append(["Bytes written per byte stored (inserts)"] + [ratio(find[e, "load"]["write_amp"]) for e in engines])
    rows.append(["Bytes on disk per byte stored"] + [ratio(find[e, "load"]["space_amp"]) for e in engines])
    table(["", "EpsilonDB", "SQLite", "RocksDB"], rows)

out.append("""## Server: EpsilonDB, PostgreSQL, MySQL 8.4, MongoDB 8

One server at a time in a container (4 CPUs, 2 GB), a Go client on the same Docker
network, every acknowledged write on disk. Operations per second. Method and settings:
[bench/server](../bench/server/README.md).

EpsilonDB and PostgreSQL 19 with 100 B values come from a later run
(`postgres19-100b.json`); the rest, including PostgreSQL 17 with 1 KiB values, from the
full run (`server.json`).
""")

SERVERS = ("epsilondb", "postgres", "mysql", "mongodb")
for size, label in (("small", "100 B values"), ("medium", "1 KiB values")):
    find = {(r["db"], r["workload"], r["concurrency"]): r for r in server["results"] if r["size"] == size}
    disk = {d["db"]: d["metrics"] for d in server["disk"] if d["size"] == size}
    out.append(f"### {label}, {meta['records_' + size]:,} records\n")
    rows = []
    for workload, concurrency in sorted({(w, c) for _, w, c in find}):
        cells = [find[e, workload, concurrency] for e in SERVERS]
        rows.append([f"{workload}, {concurrency} conn."]
                    + [f'{count(c["ops_per_sec"]["median"])} (p99 {c["p99_ms"]["median"]:.1f} ms)' for c in cells])
    for metric, name in (("write_amp_cgroup", "Bytes written per byte stored"),
                         ("space_amp_data", "Bytes on disk per byte stored, data files"),
                         ("space_amp_directory", "Same, with logs and everything else")):
        rows.append([name] + [ratio(disk[e][metric]["median"]) for e in SERVERS])
    table(["Workload", "EpsilonDB", "PostgreSQL " + POSTGRES_VERSION[size], "MySQL", "MongoDB"], rows)

out.append("""## What changed between runs

The server numbers before two changes (the log allocated ahead and reused, and reads
sharing the tree), from `server.raw.before-fixes.jsonl`, 100 B values:
""")

import statistics

before = [json.loads(line) for line in open("bench/results/server.raw.before-fixes.jsonl", encoding="utf-8")]
rows = []
for workload, concurrency, name in (("read", 16, "Reads, 16 conn."), ("read", 64, "Reads, 64 conn."),
                                    ("scan", 16, "Range scans"), ("write", 1, "Durable writes, 1 conn."),
                                    ("write", 16, "Durable writes, 16 conn."), ("load", 4, "Bulk load")):
    old = [r["ops_per_sec"] for r in before if r["type"] == "measure" and
           (r["db"], r["size"], r["workload"], r["concurrency"]) == ("epsilondb", "small", workload, concurrency)]
    new = next(r["ops_per_sec"]["median"] for r in server["results"]
               if (r["db"], r["size"], r["workload"], r["concurrency"]) == ("epsilondb", "small", workload, concurrency))
    rows.append([name, count(statistics.median(old)), count(new)])
table(["EpsilonDB", "Before", "After"], rows)

out.append("""## Tuning

`bench/tune.sh` sweeps page size, fanout, buffer, cache, log limit and Bloom filters.
`shape.csv` and `knobs-*.csv` hold one run per setting on the current code, around a
256 MB cache and a 64 MB log. Identical settings differed by as much as 1.8x in speed on
this laptop, so only large gaps between them mean anything. `shape-4k-values.csv` is from
an earlier version.

Reusing free pages newest first or oldest first made no measurable difference: disk use
was the same and speeds were within that spread.

The default page size was picked after reads started searching pages in place
(medians of 3 runs, 256 MB cache, 64 MB log, measured before the two changes above):

| Values | Page / fanout | Load/s | Get/s | Scans/s | Written per byte | Disk per byte |
|---|---|---|---|---|---|---|
| 100 B | 4 KiB / 16 | 136k | 244k | 43k | 4.73 | 2.93 |
| 100 B | 16 KiB / 32 | 141k | 261k | 61k | 4.96 | 3.15 |
| 1 KiB | 4 KiB / 16 | 52k | 206k | 8k | 4.30 | 2.94 |
| 1 KiB | 16 KiB / 32 | 60k | 214k | 18k | 4.56 | 2.82 |

## Files

The raw results are in [bench/results](../bench/results/).

| File | What it holds |
|---|---|
| `embedded.csv` | Medians, minima, maxima, latencies and memory per engine and phase |
| `embedded.raw.csv` | Every repeat of the embedded benchmark |
| `batched-inserts.csv` | EpsilonDB and SQLite inserting 1,000 records per commit |
| `server.json` | Server medians with settings, versions and image digests |
| `server.raw.jsonl` | Every server measurement |
| `postgres19-100b.json`, `.raw.jsonl` | A later run of EpsilonDB and PostgreSQL 19, 100 B values |
| `server.raw.before-fixes.jsonl` | The server run before the two changes |
| `shape*.csv`, `knobs-*.csv` | Tuning sweeps |

## Running them again

```sh
bench/embedded/run.sh    # about 15 minutes
bench/server/run.sh      # about 50 minutes
python bench/site_data.py        # landing page data
python bench/results_readme.py   # this file
```
""")

open("tests/benchmark-results.md", "w", encoding="utf-8", newline="\n").write("\n".join(out))
