"""Writes site/data.js from bench/results/. Run it from the repository root."""
import csv
import json

from published import POSTGRES_VERSION, server_report

rows = list(csv.DictReader(open("bench/results/embedded.csv", newline="")))
report = server_report()

SIZES = {"small": 100, "medium": 1024, "large": 8192}


def number(value, digits=0):
    return None if value in ("", None) else round(float(value), digits)


def version_of(engine):
    return next(r["engine_version"] for r in rows if r["engine"] == engine)


def embedded_run(payload):
    def row(engine, phase):
        return next((r for r in rows if (r["engine"], r["payload"], r["phase"]) == (engine, payload, phase)), None)

    results = {}
    for engine in ("epsilondb", "sqlite", "rocksdb"):
        load = row(engine, "load")
        # SQLite gets its best figure: concurrent commits combined by the application.
        durable = row(engine, "durable_16t_app_batching") or row(engine, "durable_16t")
        results[engine] = {
            "loadPerSec": number(load["ops_per_sec"]),
            "overwritesPerSec": number(row(engine, "overwrite")["ops_per_sec"]),
            "durablePerSec": number(durable["ops_per_sec"]),
            "readsPerSec": number(row(engine, "read_hit")["ops_per_sec"]),
            "missesPerSec": number(row(engine, "read_miss")["ops_per_sec"]),
            "rangeScansPerSec": number(row(engine, "scan_100")["ops_per_sec"]),
            "writeAmp": number(load["write_amp"], 2),
            "spaceAmp": number(load["space_amp"], 2),
        }
    return {"valueBytes": SIZES[payload], "keyBytes": 16,
            "records": int(row("epsilondb", "load")["records"]), "results": results}


def server_run(size):
    def median(engine, workload, concurrency):
        return next(r["ops_per_sec"]["median"] for r in report["results"]
                    if (r["db"], r["size"], r["workload"], r["concurrency"]) == (engine, size, workload, concurrency))

    def disk(engine, metric):
        return next(d["metrics"][metric]["median"] for d in report["disk"]
                    if (d["db"], d["size"]) == (engine, size))

    results = {}
    for engine, name in (("epsilondb", "epsilondb"), ("postgres", "postgresql"),
                         ("mysql", "mysql"), ("mongodb", "mongodb")):
        results[name] = {
            "loadPerSec": round(median(engine, "load", 4)),
            "reads1": round(median(engine, "read", 1)),
            "reads16": round(median(engine, "read", 16)),
            "reads64": round(median(engine, "read", 64)),
            "rangeScansPerSec": round(median(engine, "scan", 16)),
            "writes16": round(median(engine, "write", 16)),
            "writes64": round(median(engine, "write", 64)),
            "writeAmp": round(disk(engine, "write_amp_cgroup"), 2),
            "spaceAmp": round(disk(engine, "space_amp_data"), 2),
        }
    metadata = report["metadata"][0]
    return {"valueBytes": SIZES[size], "keyBytes": 16,
            "records": metadata["records_" + size], "note": "PostgreSQL " + POSTGRES_VERSION[size], "results": results}


def metric(id, label, better="higher", unit="/s"):
    return {"id": id, "label": label, "better": better, "unit": unit}


data = {
    "meta": {
        "date": report["metadata"][0]["date"][:10],
        "machine": "Intel Core i5-11320H, NVMe SSD, Docker on Windows (WSL 2)",
    },
    "embedded": {
        "method": "Each engine linked into one C++ program. 256 MiB cache and 64 MiB log limit each, "
                  "4 CPUs, 3 repeats, median. Inserts, overwrites and reads use one thread; inserts and overwrites commit "
                  "one record at a time without syncing. Durable writes use 16 threads; SQLite's figure has them combined into "
                  "transactions by the application. Scans read 100 records. Amplification is from the inserts.",
        "engines": [{"id": "epsilondb", "name": "EpsilonDB", "version": "1.0.0"},
                    {"id": "sqlite", "name": "SQLite", "version": version_of("sqlite")},
                    {"id": "rocksdb", "name": "RocksDB", "version": version_of("rocksdb")}],
        "metrics": [metric("loadPerSec", "Inserts, one per commit"), metric("overwritesPerSec", "Overwrites"),
                    metric("durablePerSec", "Durable writes, 16 threads"), metric("readsPerSec", "Point reads"),
                    metric("missesPerSec", "Reads of missing keys"), metric("rangeScansPerSec", "Range scans"),
                    metric("writeAmp", "Write amplification", "lower", "×"),
                    metric("spaceAmp", "Space amplification", "lower", "×")],
        "runs": [embedded_run(p) for p in ("small", "medium", "large")],
    },
    "server": {
        "method": "One server at a time in a container with 4 CPUs, 2 GB and a 256 MB cache; a Go client on "
                  "the same Docker network; every acknowledged write on disk; 3 repeats, median. Scans "
                  "(16 connections) return 100 records. Space is data files only, without logs. "
                  "EpsilonDB and PostgreSQL with 100 B values are from a later run.",
        "engines": [{"id": "epsilondb", "name": "EpsilonDB", "version": "1.0.0"},
                    {"id": "postgresql", "name": "PostgreSQL", "version": ""},
                    {"id": "mysql", "name": "MySQL", "version": "8.4"},
                    {"id": "mongodb", "name": "MongoDB", "version": "8"}],
        "metrics": [metric("loadPerSec", "Bulk load, records"), metric("reads1", "Reads, 1 connection"),
                    metric("reads16", "Reads, 16 connections"), metric("reads64", "Reads, 64 connections"),
                    metric("rangeScansPerSec", "Range scans"), metric("writes16", "Durable writes, 16 connections"),
                    metric("writes64", "Durable writes, 64 connections"),
                    metric("writeAmp", "Write amplification", "lower", "×"),
                    metric("spaceAmp", "Space amplification", "lower", "×")],
        "runs": [server_run(s) for s in ("small", "medium")],
    },
}

HEADER = """// Benchmark results for the landing page, written by bench/site_data.py from
// bench/results/. Only measured numbers go here.
//
// window.EPSILON_BENCH = { meta: {date, machine}, embedded: section, server: section }
// section: { method, engines: [{id, name, version}], metrics: [{id, label, better, unit}],
//            runs: [{valueBytes, keyBytes, records, results: {engine id: {metric id: number}}}] }
"""

with open("site/data.js", "w", encoding="utf-8", newline="\n") as out:
    out.write(HEADER + "\nwindow.EPSILON_BENCH = " + json.dumps(data, indent=2, ensure_ascii=False) + ";\n")
