#!/usr/bin/env bash
# Builds the image and runs the whole comparison. Works from Git Bash (Docker
# Desktop) or Linux. Settings are environment variables, for example:
#
#   bench/embedded/run.sh                                the full run
#   SCALE=0.01 REPEATS=1 OUT=/tmp/smoke.csv bench/embedded/run.sh
#
# Run it on an otherwise idle machine.
set -euo pipefail
export MSYS_NO_PATHCONV=1 # keep Git Bash from rewriting the paths given to docker
cd "$(dirname "$0")/../.."

SCALE=${SCALE:-1}           # multiplies record and operation counts
REPEATS=${REPEATS:-3}       # the summary reports the median
PAYLOADS=${PAYLOADS:-"small medium large"}
ENGINES=${ENGINES:-"epsilondb sqlite rocksdb"}
CPUS=${CPUS:-4}
MEM=${MEM:-4g}              # container limit; the OS page cache counts against it
CACHE_MB=${CACHE_MB:-256}   # each engine's own cache budget
LOAD_BATCH=${LOAD_BATCH:-1} # records per commit during the load
THREADS=${THREADS:-16}
OUT=${OUT:-bench/results/embedded.csv}
RAW=${RAW:-bench/embedded/out/raw.csv}
EXTRA=${EXTRA:-}            # more options for `epsbench run`, e.g. --verify-all

IMAGE=epsbench-embedded
VOLUME=epsbench-embedded-data
CONTAINER=epsbench-embedded-run

command -v docker > /dev/null || {
    echo "docker not found (on Windows use Git Bash or PowerShell's bash, not WSL)" >&2
    exit 1
}

# Which code was measured: the commit plus a hash of the sources, which may be uncommitted.
SOURCE="$(git rev-parse --short HEAD 2> /dev/null || echo nogit)-$(
    cat core/*.hpp db/*.hpp storage/*.hpp wal/*.hpp codec/*.hpp utils/*.hpp bench/embedded/*.cpp bench/embedded/*.hpp |
        tr -d '\r' | sha256sum | cut -c1-10
)"

echo "building $IMAGE (source $SOURCE)" >&2
docker build -f bench/embedded/Dockerfile -t "$IMAGE" .

cleanup() {
    docker rm -f "$CONTAINER" > /dev/null 2>&1 || true
    docker volume rm "$VOLUME" > /dev/null 2>&1 || true
}
trap cleanup EXIT
trap 'exit 130' INT TERM
cleanup
docker volume create "$VOLUME" > /dev/null

mkdir -p "$(dirname "$RAW")" "$(dirname "$OUT")"
docker run --rm --name "$CONTAINER" "$IMAGE" header > "$RAW"

failed=0
started=$SECONDS
for ((repeat = 1; repeat <= REPEATS; repeat++)); do
    for payload in $PAYLOADS; do
        for engine in $ENGINES; do
            echo "[$((SECONDS - started)) s] repeat $repeat/$REPEATS: $engine, $payload" >&2
            # One container per run: fresh process, same limits for every engine.
            # shellcheck disable=SC2086
            docker run --rm --name "$CONTAINER" \
                --cpus "$CPUS" --memory "$MEM" --memory-swap "$MEM" \
                -v "$VOLUME:/data" \
                -e "EPSBENCH_SOURCE=$SOURCE" -e "EPSBENCH_CPUS=$CPUS" -e "EPSBENCH_MEM=$MEM" \
                "$IMAGE" run --dir /data --engine "$engine" --payload "$payload" --repeat "$repeat" \
                --scale "$SCALE" --cache-mb "$CACHE_MB" --load-batch "$LOAD_BATCH" --threads "$THREADS" \
                $EXTRA >> "$RAW" || {
                echo "FAILED: $engine, $payload, repeat $repeat" >&2
                failed=1
            }
        done
    done
done

docker run --rm -i --name "$CONTAINER" "$IMAGE" summarize < "$RAW" > "$OUT"
echo "done in $((SECONDS - started)) s: $OUT (every repeat: $RAW)" >&2
exit $failed
