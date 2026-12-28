#!/usr/bin/env bash
# Removes what install.sh installed. Run with --help for what it does.
set -euo pipefail

PREFIX=/usr/local
PURGE=no

SERVICE_USER=epsilondb
DATA_DIR=/var/lib/epsilondb
CONF_DIR=/etc/epsilondb
UNIT=/etc/systemd/system/epsilondb.service

usage() {
    cat <<EOF
Removes EpsilonDB: the service and the program. Your data and settings are kept,
so that installing again picks up where you left off.

Usage: sudo bash uninstall.sh [options]

  --prefix DIR   the --prefix given to install.sh  [$PREFIX]
  --purge        ALSO DELETE the data ($DATA_DIR),
                 the settings ($CONF_DIR) and the '$SERVICE_USER' user
  --help         show this
EOF
}

say() { printf '==> %s\n' "$*"; }
die() {
    printf 'uninstall.sh: %s\n' "$*" >&2
    exit 1
}

main() {
    while [[ $# -gt 0 ]]; do
        case $1 in
            --prefix)
                [[ $# -ge 2 ]] || die "--prefix needs a value"
                PREFIX=$2
                shift 2
                ;;
            --purge) PURGE=yes && shift ;;
            -h | --help)
                usage
                exit 0
                ;;
            *) die "unknown option: $1 (see --help)" ;;
        esac
    done
    [[ $(id -u) == 0 ]] || die "run as root, for example: sudo bash uninstall.sh"

    if command -v systemctl >/dev/null && [[ -e $UNIT ]]; then
        say "Removing the service"
        if [[ -d /run/systemd/system ]]; then
            systemctl stop epsilondb || die "could not stop the service"
        fi
        systemctl disable epsilondb >/dev/null 2>&1 || true
    fi
    rm -f "$UNIT"
    if command -v systemctl >/dev/null && [[ -d /run/systemd/system ]]; then
        systemctl daemon-reload
    fi

    say "Removing $PREFIX/bin/epsilondb"
    rm -f "$PREFIX/bin/epsilondb"

    if [[ $PURGE == no ]]; then
        say "Kept your data in $DATA_DIR and settings in $CONF_DIR (--purge deletes them)"
        return
    fi

    say "Deleting $DATA_DIR and $CONF_DIR"
    rm -rf "$DATA_DIR" "$CONF_DIR"
    if id "$SERVICE_USER" >/dev/null 2>&1; then
        userdel "$SERVICE_USER" ||
            die "could not remove the '$SERVICE_USER' user; stop any server still running as it, then run this again"
    fi
    if getent group "$SERVICE_USER" >/dev/null; then
        groupdel "$SERVICE_USER"
    fi
}

main "$@"
