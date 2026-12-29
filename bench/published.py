"""The server figures shown on the landing page and in the result tables.

They come from the full run (server.json), except that EpsilonDB and PostgreSQL with
100 byte values come from a later run against PostgreSQL 19 (postgres19-100b.json).
"""
import json

POSTGRES_VERSION = {"small": "19", "medium": "17"}


def server_report():
    full = json.load(open("bench/results/server.json", encoding="utf-8"))
    later = json.load(open("bench/results/postgres19-100b.json", encoding="utf-8"))
    for part in ("results", "disk"):
        newer = {(r["db"], r["size"]) for r in later[part]}
        full[part] = [r for r in full[part] if (r["db"], r["size"]) not in newer] + later[part]
    return full
