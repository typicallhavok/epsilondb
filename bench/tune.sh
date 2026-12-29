#!/usr/bin/env bash
# Sweeps the tunable limits. Results go to bench/results/*.csv.
#
#   bench/tune.sh shape                 page size x fanout, for each payload size
#   bench/tune.sh knobs small 4096 16   one knob at a time, around the given shape
#
# Data is written under $HOME so that it lands on a real disk, not tmpfs.
set -euo pipefail
cd "$(dirname "$0")/.."

BUILD=${BUILD:-build-bench}
cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DEPSILONDB_BENCH=ON -DEPSILONDB_TESTS=OFF > /dev/null
cmake --build "$BUILD" -j --target tune > /dev/null

DATA=${DATA:-$HOME/.epsilondb-tune}
HEADER=value_bytes,records,page_size,fanout,buffer_pct,cache_mb,wal_mb,bloom,load_ops,write_amp,space_amp,get_ops,miss_ops,scan_ops,durable_ops,newest_first

declare -A VALUE=([small]=100 [medium]=1024 [large]=8192)
declare -A RECORDS=([small]=1000000 [medium]=200000 [large]=30000)

run() { # payload page fanout buffer cache wal bloom [newest_first]
    local line
    if line=$("$BUILD"/tune "$DATA" "${VALUE[$1]}" "${RECORDS[$1]}" "${@:2}"); then
        echo "$line" | tee -a "$OUT"
    else
        local code=$?
        [ $code -eq 3 ] || echo "failed with $code: $*" >&2 # 3: that shape is not possible
    fi
}

mkdir -p bench/results
case ${1:-shape} in
    shape)
        OUT=bench/results/shape.csv
        echo $HEADER > $OUT
        for payload in small medium large; do
            for page in 4096 8192 16384 32768 65536; do
                for fanout in 4 8 16 32 64; do
                    run $payload $page $fanout 0 256 64 1
                done
            done
        done
        ;;
    knobs)
        payload=$2 page=$3 fanout=$4
        OUT=bench/results/knobs-$payload.csv
        echo $HEADER > $OUT
        for buffer in 0 25 40 60 75; do run $payload $page $fanout $buffer 256 64 1; done
        for cache in 16 64 1024; do run $payload $page $fanout 0 $cache 64 1; done
        for wal in 4 16 128; do run $payload $page $fanout 0 256 $wal 1; done
        run $payload $page $fanout 0 256 64 0
        # Free pages reused newest first, against the runs above (oldest first). Each
        # order is run three times, in turn, because the difference may be small.
        for round in 1 2 3; do
            run $payload $page $fanout 0 256 64 1 0
            run $payload $page $fanout 0 256 64 1 1
        done
        ;;
    *)
        echo "usage: $0 shape | knobs <small|medium|large> <page> <fanout>" >&2
        exit 2
        ;;
esac
rm -rf "$DATA"
