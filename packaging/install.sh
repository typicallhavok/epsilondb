#!/usr/bin/env bash
# Builds and installs EpsilonDB on Linux. Run with --help for what it does.
set -euo pipefail

REPO=https://github.com/typicallhavok/epsilondb.git
REF=main
PREFIX=/usr/local
INSTALL_DEPS=yes
SERVICE=yes

SERVICE_USER=epsilondb
DATA_DIR=/var/lib/epsilondb
CONF_DIR=/etc/epsilondb
CONF=$CONF_DIR/epsilondb.conf
UNIT=/etc/systemd/system/epsilondb.service

usage() {
    cat <<EOF
Installs EpsilonDB: builds it from source and sets it up as a system service.

Usage: sudo bash install.sh [options]

Run from a copy of the source, it builds that copy. Run on its own, it first
downloads the source from GitHub.

  --prefix DIR   where to install the program            [$PREFIX]
  --repo URL     repository to clone when run on its own [$REPO]
  --ref NAME     branch or tag to clone                  [$REF]
  --no-deps      do not install packages
  --no-service   do not set up the systemd service
  --help         show this

It creates:
  PREFIX/bin/epsilondb            the server and client
  $CONF   settings (kept if it already exists)
  $DATA_DIR              data, owned by the '$SERVICE_USER' system user
  $UNIT

Safe to run again, for example to upgrade. Remove with uninstall.sh.
EOF
}

say() { printf '==> %s\n' "$*"; }
die() {
    printf 'install.sh: %s\n' "$*" >&2
    exit 1
}

parse_args() {
    while [[ $# -gt 0 ]]; do
        case $1 in
            --prefix | --repo | --ref)
                [[ $# -ge 2 ]] || die "$1 needs a value"
                case $1 in
                    --prefix) PREFIX=$2 ;;
                    --repo) REPO=$2 ;;
                    --ref) REF=$2 ;;
                esac
                shift 2
                ;;
            --no-deps) INSTALL_DEPS=no && shift ;;
            --no-service) SERVICE=no && shift ;;
            -h | --help)
                usage
                exit 0
                ;;
            *) die "unknown option: $1 (see --help)" ;;
        esac
    done
    [[ $PREFIX == /* ]] || die "--prefix must be an absolute path"
}

# The source tree this script sits in, or nothing when it was run on its own.
local_source() {
    local script=${BASH_SOURCE[0]:-} dir
    [[ -n $script && -f $script ]] || return 0
    dir=$(cd "$(dirname "$script")/.." && pwd)
    if [[ -f $dir/CMakeLists.txt && -f $dir/main.cpp ]]; then
        printf '%s\n' "$dir"
    fi
}

cmake_ok() {
    command -v cmake >/dev/null || return 1
    local version
    version=$(cmake --version)
    version=${version#cmake version }
    version=${version%%[!0-9.]*}
    [[ $(printf '%s\n3.20\n' "$version" | sort -V | head -n 1) == 3.20 ]]
}

# A C++20 compiler that can also find and link zlib.
compiler_ok() {
    command -v "${CXX:-c++}" >/dev/null || return 1
    printf '#include <ranges>\n#include <zlib.h>\nint main() { return zlibVersion() == nullptr; }\n' |
        "${CXX:-c++}" -std=c++20 -x c++ - -o "$WORK/probe" -lz >/dev/null 2>&1
}

deps_ok() {
    command -v make >/dev/null && command -v runuser >/dev/null && cmake_ok && compiler_ok &&
        { [[ $1 == no ]] || command -v git >/dev/null; }
}

# $1: yes if git is needed too.
install_deps() {
    local extra=()
    [[ $1 == yes ]] && extra=(git ca-certificates)
    # Used to run the server as its own user; some minimal images leave it out.
    command -v runuser >/dev/null || extra+=(util-linux)

    if deps_ok "$1"; then
        say "Build tools are already installed"
        return
    fi
    [[ $INSTALL_DEPS == yes ]] ||
        die "missing tools: need a C++20 compiler, CMake 3.20 or newer, make, zlib headers and runuser"

    # </dev/null: with `curl ... | bash` the script itself arrives on stdin.
    if command -v apt-get >/dev/null; then
        say "Installing build tools with apt"
        apt-get update </dev/null
        DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
            g++ cmake make zlib1g-dev ${extra[@]+"${extra[@]}"} </dev/null
    elif command -v dnf >/dev/null; then
        say "Installing build tools with dnf"
        dnf install -y gcc-c++ cmake make zlib-devel ${extra[@]+"${extra[@]}"} </dev/null
    elif command -v pacman >/dev/null; then
        say "Installing build tools with pacman"
        local packages=(gcc cmake make zlib ${extra[@]+"${extra[@]}"})
        # Arch does not support installing against a stale package list, and upgrading
        # the whole system is for its owner to decide.
        pacman -S --needed --noconfirm "${packages[@]}" </dev/null ||
            die "could not install the build tools; run 'sudo pacman -Syu' and then this script again"
    else
        die "unsupported system: install a C++20 compiler, CMake 3.20+, make and zlib headers, then use --no-deps"
    fi

    cmake_ok || die "CMake 3.20 or newer is needed; this system's package is too old"
    compiler_ok || die "a C++20 compiler with zlib is needed; this system's compiler is too old"
}

create_user() {
    if id "$SERVICE_USER" >/dev/null 2>&1; then
        return
    fi
    say "Creating the '$SERVICE_USER' system user"
    local shell
    shell=$(command -v nologin || echo /bin/false)
    local group=(--user-group)
    getent group "$SERVICE_USER" >/dev/null && group=(--gid "$SERVICE_USER")
    useradd --system "${group[@]}" --home-dir "$DATA_DIR" --no-create-home --shell "$shell" "$SERVICE_USER"
}

# Runs the client with the settings the server was given.
client() (
    unset "${!EPSILONDB_@}"
    set -a
    # shellcheck disable=SC1090
    . "$CONF"
    exec "$PREFIX/bin/epsilondb" cli "$@"
)

start_service() {
    say "Starting the service"
    systemctl daemon-reload
    systemctl enable epsilondb >/dev/null 2>&1 || die "could not enable the service"
    systemctl restart epsilondb || true
    for _ in {1..30}; do
        sleep 1
        if systemctl is-active --quiet epsilondb && client ping >/dev/null 2>&1; then
            say "EpsilonDB is running. Try: epsilondb cli"
            return
        fi
    done
    systemctl status epsilondb --no-pager >&2 || true
    journalctl -u epsilondb -n 20 --no-pager >&2 || true
    die "the service did not answer; see the log above"
}

print_manual_start() {
    cat <<EOF
Start the server by hand with:

  sudo runuser -u $SERVICE_USER -- sh -c 'set -a; . $CONF; exec $PREFIX/bin/epsilondb server'
EOF
}

main() {
    parse_args "$@"
    [[ $(uname -s) == Linux ]] || die "this installer is for Linux"
    [[ $(id -u) == 0 ]] || die "run as root, for example: sudo bash install.sh"

    WORK=$(mktemp -d)
    trap 'rm -rf "$WORK"' EXIT

    local source need_git=no
    source=$(local_source)
    [[ -n $source ]] || need_git=yes
    install_deps "$need_git"

    if [[ -z $source ]]; then
        say "Downloading $REPO ($REF)"
        GIT_TERMINAL_PROMPT=0 git clone --quiet --depth 1 --branch "$REF" "$REPO" "$WORK/source" </dev/null ||
            die "could not download $REF of $REPO; check that it exists and is public, or run install.sh from a copy of the source"
        source=$WORK/source
        [[ -f $source/CMakeLists.txt && -f $source/packaging/epsilondb.service ]] ||
            die "$REF of $REPO does not contain the files to install"
    fi

    say "Building from $source"
    # Built in a temporary directory, so the source tree gets no root-owned files.
    if ! { cmake -S "$source" -B "$WORK/build" -DCMAKE_BUILD_TYPE=Release -DEPSILONDB_TESTS=OFF &&
        cmake --build "$WORK/build" --parallel "$(nproc)"; } >"$WORK/log" 2>&1; then
        cat "$WORK/log" >&2
        die "the build failed"
    fi

    say "Installing $PREFIX/bin/epsilondb"
    mkdir -p "$PREFIX/bin"
    # Renamed into place: a running server keeps its old copy until it restarts.
    install -m 0755 "$WORK/build/epsilondb" "$PREFIX/bin/.epsilondb.new"
    strip "$PREFIX/bin/.epsilondb.new" 2>/dev/null || true
    mv -f "$PREFIX/bin/.epsilondb.new" "$PREFIX/bin/epsilondb"

    create_user
    install -d -m 0750 -o "$SERVICE_USER" -g "$SERVICE_USER" "$DATA_DIR"
    chown -R "$SERVICE_USER:$SERVICE_USER" "$DATA_DIR"

    install -d -m 0755 "$CONF_DIR"
    if [[ -e $CONF ]]; then
        say "Keeping the existing $CONF"
    else
        say "Writing $CONF"
        # It can hold the password: readable by root and the service only.
        install -m 0640 -o root -g "$SERVICE_USER" "$source/packaging/epsilondb.conf" "$CONF"
    fi

    if [[ $SERVICE == no ]] || ! command -v systemctl >/dev/null; then
        say "Installed $("$PREFIX/bin/epsilondb" --version), without a service"
        print_manual_start
        return
    fi

    say "Writing $UNIT"
    mkdir -p "$(dirname "$UNIT")"
    local unit_text
    unit_text=$(<"$source/packaging/epsilondb.service")
    printf '%s\n' "${unit_text//\/usr\/local\/bin\/epsilondb/$PREFIX/bin/epsilondb}" >"$UNIT"
    chmod 0644 "$UNIT"

    if [[ -d /run/systemd/system ]]; then
        start_service
    else
        systemctl enable epsilondb >/dev/null 2>&1 || true
        say "Installed $("$PREFIX/bin/epsilondb" --version). systemd is not running here, so nothing was started"
        echo "(under WSL, add 'systemd=true' below '[boot]' in /etc/wsl.conf and restart WSL)"
        print_manual_start
    fi
}

# Everything runs from here, so a half-downloaded script does nothing.
main "$@"
