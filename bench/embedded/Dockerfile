# Build context: the repository root (run.sh does this).
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ librocksdb-dev libsqlite3-dev zlib1g-dev
WORKDIR /src
COPY core core
COPY db db
COPY storage storage
COPY wal wal
COPY codec codec
COPY utils utils
COPY bench/embedded bench/embedded
RUN g++ -std=c++20 -O3 -DNDEBUG -Wall -Wextra -I. \
    bench/embedded/bench.cpp \
    bench/embedded/engine_epsilondb.cpp \
    bench/embedded/engine_sqlite.cpp \
    bench/embedded/engine_rocksdb.cpp \
    -o /usr/local/bin/epsbench -lrocksdb -lsqlite3 -lz -pthread
ENTRYPOINT ["/usr/local/bin/epsbench"]
