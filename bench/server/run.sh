#!/usr/bin/env bash
# Server benchmark: EpsilonDB against PostgreSQL, MySQL and MongoDB, all in Docker,
# one at a time with the same limits. See bench/server/README.md.
#
#   bench/server/run.sh                  the full run
#   bench/server/run.sh --smoke          a few thousand records, to check the harness
#   bench/server/run.sh --repeats 5      more repeats
#
# Settings are environment variables: DBS, SIZES, REPEATS, RECORDS_SMALL,
# RECORDS_MEDIUM, DURATION, WARMUP, OUT and the ones below.
set -uo pipefail
export MSYS_NO_PATHCONV=1     # Git Bash must not rewrite the paths inside containers
cd "$(dirname "$0")/../.."    # relative paths work for docker.exe and for Linux docker

SMOKE=0
while [ $# -gt 0 ]; do
    case $1 in
        --smoke) SMOKE=1 ;;
        --repeats) REPEATS=$2; shift ;;
        *) sed -n '2,11p' bench/server/run.sh >&2; exit 2 ;;
    esac
    shift
done

if [ $SMOKE -eq 1 ]; then
    REPEATS=${REPEATS:-1} RECORDS_SMALL=${RECORDS_SMALL:-3000} RECORDS_MEDIUM=${RECORDS_MEDIUM:-2000}
    DURATION=${DURATION:-2s} WARMUP=${WARMUP:-500ms} OUT=${OUT:-bench/results/server-smoke.json}
fi
DBS=${DBS:-"epsilondb postgres mysql mongodb"}
SIZES=${SIZES:-"small medium"}
REPEATS=${REPEATS:-3}
RECORDS_SMALL=${RECORDS_SMALL:-1000000}
RECORDS_MEDIUM=${RECORDS_MEDIUM:-200000}
DURATION=${DURATION:-10s}
WARMUP=${WARMUP:-2s}
CPUS=${CPUS:-4}
MEMORY=${MEMORY:-2g}
CACHE_MB=${CACHE_MB:-256}
BATCH=${BATCH:-1000}
LOADERS=${LOADERS:-4}
ORDER=${ORDER:-random}
READ_CONCURRENCY=${READ_CONCURRENCY:-1,16,64}
SCAN_CONCURRENCY=${SCAN_CONCURRENCY:-16}
MIXED_CONCURRENCY=${MIXED_CONCURRENCY:-16}
WRITE_CONCURRENCY=${WRITE_CONCURRENCY:-1,16,64}
MYSQL_BINLOG=${MYSQL_BINLOG:-off}
OUT=${OUT:-bench/results/server.json}
RAW=${OUT%.json}.raw.jsonl

POSTGRES_IMAGE=postgres:17
MYSQL_IMAGE=mysql:8.4
MONGO_IMAGE=mongo:8
EPSILON_IMAGE=epsbench-server-epsilondb
CLIENT_IMAGE=epsbench-server-client

# Everything this script creates, and the only things it removes.
NET=epsbench-server-net
SERVER=epsbench-server-db
CLIENT=epsbench-server-client
VOLUME=epsbench-server-data

log() { echo "[$(date +%H:%M:%S)] $*" >&2; }
die() { log "$*"; exit 1; }

remove_server() {
    docker rm -f -v "$SERVER" > /dev/null 2>&1
    docker volume rm "$VOLUME" > /dev/null 2>&1
}
cleanup() {
    docker rm -f "$CLIENT" > /dev/null 2>&1
    remove_server
    docker network rm "$NET" > /dev/null 2>&1
}

case " $DBS " in *[!a-z\ ]*) die "bad DBS: $DBS" ;; esac
docker info > /dev/null 2>&1 || die "docker is not reachable (on Windows, run this from Git Bash, not WSL)"

log "building images"
if [[ " $DBS " == *" epsilondb "* ]]; then
    docker build -q -t "$EPSILON_IMAGE" -f bench/server/Dockerfile.epsilondb . >&2 || die "EpsilonDB image failed to build"
fi
docker build -q -t "$CLIENT_IMAGE" -f bench/server/Dockerfile.client bench/server/client >&2 || die "client image failed to build"
for image in $POSTGRES_IMAGE $MYSQL_IMAGE $MONGO_IMAGE; do
    docker image inspect "$image" > /dev/null 2>&1 || docker pull -q "$image" >&2 || die "cannot pull $image"
done

cleanup # left over from an interrupted run
trap cleanup EXIT
trap 'exit 130' INT TERM
docker network create "$NET" > /dev/null || die "cannot create network"
mkdir -p "$(dirname "$OUT")"
[ -f "$RAW" ] && mv "$RAW" "$RAW.previous"

json() { local text=${1//\\/\\\\}; printf '"%s"' "${text//\"/\\\"}"; }

# ---- per database: image, port, data directory, settings ----
describe() { # db
    ENVS=() ARGS=()
    case $1 in
        epsilondb)
            IMAGE=$EPSILON_IMAGE PORT=7379 DATADIR=/data DATAFILE=/data/data.edb
            ENVS=(EPSILONDB_DIR=/data EPSILONDB_HOST=0.0.0.0 EPSILONDB_CACHE_MB="$CACHE_MB"
                  EPSILONDB_SYNC=yes) ;; # the default tree shape takes both value sizes
        postgres)
            IMAGE=$POSTGRES_IMAGE PORT=5432 DATADIR=/var/lib/postgresql/data DATAFILE=
            ENVS=(POSTGRES_PASSWORD=epsbench)
            ARGS=(-c shared_buffers="${CACHE_MB}MB" -c fsync=on -c synchronous_commit=on
                  -c full_page_writes=on -c max_connections=200) ;;
        mysql)
            IMAGE=$MYSQL_IMAGE PORT=3306 DATADIR=/var/lib/mysql DATAFILE=/var/lib/mysql/bench/kv.ibd
            ENVS=(MYSQL_ROOT_PASSWORD=epsbench MYSQL_DATABASE=bench)
            ARGS=(--innodb-buffer-pool-size="${CACHE_MB}M" --innodb-flush-log-at-trx-commit=1
                  --innodb-doublewrite=ON --max-connections=200)
            if [ "$MYSQL_BINLOG" = on ]; then ARGS+=(--sync-binlog=1); else ARGS+=(--skip-log-bin); fi ;;
        mongodb)
            IMAGE=$MONGO_IMAGE PORT=27017 DATADIR=/data/db DATAFILE=
            ARGS=(--wiredTigerCacheSizeGB "$(awk "BEGIN{print $CACHE_MB/1024}")" --bind_ip_all) ;;
        *) die "unknown database $1" ;;
    esac
}

client() { # command [flags...]
    local command=$1; shift
    docker run --rm --name "$CLIENT" --network "$NET" "$CLIENT_IMAGE" "$command" \
        -db "$db" -addr "$SERVER:$PORT" -size "$size" -repeat "$repeat" "$@"
}

in_server() { docker exec "$SERVER" "$@"; }

# Bytes the server's cgroup has sent to disk, or -1 if the kernel does not say.
cgroup_wbytes() {
    in_server cat /sys/fs/cgroup/io.stat 2>/dev/null |
        awk '{ for (i = 2; i <= NF; i++) if (split($i, f, "=") == 2 && f[1] == "wbytes") { sum += f[2]; seen = 1 } }
             END { printf "%.0f", seen ? sum : -1 }'
}
device_wbytes() {
    in_server cat /proc/diskstats |
        awk '$3 ~ /^(sd[a-z]+|vd[a-z]+|nvme[0-9]+n[0-9]+)$/ { sum += $10 * 512 } END { printf "%.0f", sum }'
}
allocated_bytes() { in_server du -sk "$1" | awk '{ printf "%.0f", $1 * 1024 }'; }

# Flush the filesystem cache, so that pages a server has not forced out count too.
# Only that filesystem (syncfs): a global sync can hang on an unrelated, stuck mount.
sync_and_wait() { in_server sync -f "$DATADIR" && sleep 3 && in_server sync -f "$DATADIR"; }

run_one() { # uses db, size, repeat
    describe "$db"
    local value_size records
    case $size in
        small) value_size=100 records=$RECORDS_SMALL ;;
        medium) value_size=1024 records=$RECORDS_MEDIUM ;;
        *) die "unknown size $size" ;;
    esac

    local env_flags=() e
    for e in ${ENVS[@]+"${ENVS[@]}"}; do env_flags+=(-e "$e"); done
    docker volume create "$VOLUME" > /dev/null || return 1
    docker run -d --name "$SERVER" --network "$NET" --cpus "$CPUS" --memory "$MEMORY" --memory-swap "$MEMORY" \
        --shm-size 256m -v "$VOLUME:$DATADIR" ${env_flags[@]+"${env_flags[@]}"} "$IMAGE" ${ARGS[@]+"${ARGS[@]}"} > /dev/null || return 1

    client wait || return 1
    client setup || return 1
    local version
    version=$(client version) || return 1
    echo "{\"type\":\"version\",\"db\":\"$db\",\"size\":\"$size\",\"repeat\":$repeat,\"version\":$(json "$version")}" >> "$RAW"

    client checkpoint || return 1
    sync_and_wait || return 1
    local cgroup_before device_before dir_before
    cgroup_before=$(cgroup_wbytes) device_before=$(device_wbytes) dir_before=$(allocated_bytes "$DATADIR")

    client load -records "$records" -value-size "$value_size" -batch "$BATCH" -loaders "$LOADERS" \
        -order "$ORDER" >> "$RAW" || return 1
    client checkpoint || return 1
    sync_and_wait || return 1

    local cgroup_after device_after dir_after data_bytes
    cgroup_after=$(cgroup_wbytes) device_after=$(device_wbytes) dir_after=$(allocated_bytes "$DATADIR")
    data_bytes=$(client datasize) || return 1
    [ "$data_bytes" = -1 ] && data_bytes=$(allocated_bytes "$DATAFILE")
    echo "{\"type\":\"disk\",\"db\":\"$db\",\"size\":\"$size\",\"repeat\":$repeat,\"records\":$records," \
        "\"user_bytes\":$((records * (16 + value_size)))," \
        "\"cgroup_wbytes_before\":$cgroup_before,\"cgroup_wbytes_after\":$cgroup_after," \
        "\"device_wbytes_before\":$device_before,\"device_wbytes_after\":$device_after," \
        "\"dir_bytes_before\":$dir_before,\"dir_bytes_after\":$dir_after,\"data_bytes\":$data_bytes}" >> "$RAW"

    client settle || return 1
    client run -records "$records" -value-size "$value_size" -duration "$DURATION" -warmup "$WARMUP" \
        -read-concurrency "$READ_CONCURRENCY" -scan-concurrency "$SCAN_CONCURRENCY" \
        -mixed-concurrency "$MIXED_CONCURRENCY" -write-concurrency "$WRITE_CONCURRENCY" >> "$RAW" || return 1

    local peak
    peak=$(in_server cat /sys/fs/cgroup/memory.peak 2>/dev/null) || peak=-1
    echo "{\"type\":\"memory\",\"db\":\"$db\",\"size\":\"$size\",\"repeat\":$repeat,\"cgroup_peak_bytes\":${peak:--1}}" >> "$RAW"
}

write_report() {
    docker run -i --rm --name "$CLIENT" --network none "$CLIENT_IMAGE" merge < "$RAW" > "$OUT.tmp" &&
        mv "$OUT.tmp" "$OUT"
}

# ---- what the results were measured with ----
commit=$(git rev-parse --short HEAD 2>/dev/null || echo unknown)
[ -n "$(git status --porcelain 2>/dev/null)" ] && commit="$commit+uncommitted"
# What the server was built from, committed or not.
sources=$(cat CMakeLists.txt main.cpp {codec,core,db,server,storage,utils,wal}/*.hpp | sha256sum | cut -c1-16)
{
    echo "{\"type\":\"run\",\"date\":\"$(date -u +%Y-%m-%dT%H:%M:%SZ)\",\"epsilondb_commit\":\"$commit\",\"epsilondb_sources\":\"$sources\"," \
        "\"docker\":$(json "$(docker version --format '{{.Server.Version}}')")," \
        "\"host\":$(json "$(docker info --format '{{.OperatingSystem}}, kernel {{.KernelVersion}}, {{.NCPU}} CPUs, {{.MemTotal}} bytes, cgroup v{{.CgroupVersion}}')")," \
        "\"cpus\":$CPUS,\"memory\":\"$MEMORY\",\"cache_mb\":$CACHE_MB,\"records_small\":$RECORDS_SMALL," \
        "\"records_medium\":$RECORDS_MEDIUM,\"key_bytes\":16,\"repeats\":$REPEATS,\"duration\":\"$DURATION\"," \
        "\"warmup\":\"$WARMUP\",\"batch\":$BATCH,\"loaders\":$LOADERS,\"load_order\":\"$ORDER\",\"mysql_binlog\":\"$MYSQL_BINLOG\"}"
    for db in $DBS; do
        describe "$db"
        digest=$(docker image inspect -f '{{if .RepoDigests}}{{index .RepoDigests 0}}{{else}}{{.Id}}{{end}}' "$IMAGE")
        echo "{\"type\":\"settings\",\"db\":\"$db\",\"image\":$(json "$digest")," \
            "\"env\":$(json "${ENVS[*]-}"),\"args\":$(json "${ARGS[*]-}")}"
    done
} > "$RAW"

# Repeats are the outer loop, so that slow drift of the machine hits every database alike.
failed=0
for repeat in $(seq 1 "$REPEATS"); do
    for size in $SIZES; do
        for db in $DBS; do
            log "repeat $repeat/$REPEATS: $db, $size values"
            if ! run_one; then
                failed=1
                log "FAILED: $db $size, repeat $repeat. Last lines of the server log:"
                docker logs --tail 30 "$SERVER" >&2 2>&1
                oom=$(docker inspect -f '{{.State.OOMKilled}}' "$SERVER" 2>/dev/null)
                echo "{\"type\":\"error\",\"db\":\"$db\",\"size\":\"$size\",\"repeat\":$repeat,\"oom_killed\":${oom:-false}}" >> "$RAW"
            fi
            remove_server
            write_report 2> /dev/null # so that an interrupted run still leaves a report
        done
    done
done

write_report || die "could not write $OUT; the raw results are in $RAW"
log "results: $OUT"
exit $failed
