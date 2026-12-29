# Testing EpsilonDB and reproducing the benchmarks

Run every command from the repository root.

You need Docker and Git. On Linux, any shell with `bash` works. On Windows, use
**Git Bash** with Docker Desktop (not WSL). The benchmarks download the official
`postgres:19`, `mysql:8.4` and `mongo:8` images and build the rest themselves.

## 1. The tests

With Docker, nothing else to install:

```sh
docker build --build-arg RUN_TESTS=1 --progress=plain -t epsilondb-test .
```

The build fails if a test fails. Add `--no-cache` to run them again.

Or natively on Linux (C++20 compiler, CMake 3.20+, zlib headers):

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

With the memory and undefined behaviour checkers, or the race checker:

```sh
cmake -S . -B build-asan -DEPSILONDB_SANITIZE=address,undefined
cmake --build build-asan -j && ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -DEPSILONDB_SANITIZE=thread
cmake --build build-tsan -j && ctest --test-dir build-tsan --output-on-failure
```

## 2. Against SQLite and RocksDB (embedded)

A quick check that everything works, about two minutes. Its numbers mean nothing:

```sh
SCALE=0.01 REPEATS=1 OUT=bench/results/local/embedded-smoke.csv bench/embedded/run.sh
```

The full comparison, about 15 minutes:

```sh
OUT=bench/results/local/embedded.csv bench/embedded/run.sh
```

Only some of it, here 100 byte values against SQLite:

```sh
ENGINES="epsilondb sqlite" PAYLOADS=small OUT=bench/results/local/sqlite.csv bench/embedded/run.sh
```

`PAYLOADS` is `small` (100 B), `medium` (1 KiB) and `large` (8 KiB). All settings:
[bench/embedded/README.md](../bench/embedded/README.md).

## 3. Against PostgreSQL, MySQL and MongoDB (server)

A quick check, a few minutes:

```sh
OUT=bench/results/local/server-smoke.json bench/server/run.sh --smoke
```

The full comparison, about 50 minutes:

```sh
OUT=bench/results/local/server.json bench/server/run.sh
```

Only some of it, here one round against PostgreSQL with 100 byte values:

```sh
DBS="epsilondb postgres" SIZES=small REPEATS=1 OUT=bench/results/local/postgres.json bench/server/run.sh
```

`SIZES` is `small` (100 B) and `medium` (1 KiB). The script prints a table at the
end. All settings: [bench/server/README.md](../bench/server/README.md).

The commands behind the headline figures are in
[headline-results.md](headline-results.md).

## Comparing your results

The published numbers and the machine they came from are in
[bench/results/README.md](../bench/results/README.md). Your absolute numbers will
differ; the ratios between databases are what to compare. For a fair run, close
other heavy programs, keep the laptop plugged in, and leave every database the same
`CACHE_MB` (256 by default).

Results written to `bench/results/local/` are ignored by Git, so they never
overwrite the published ones.
