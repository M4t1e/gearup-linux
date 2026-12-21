#!/usr/bin/env bash
set -euo pipefail

# Root helper launched by gearup-linux-gui via pkexec.
# Brings up nftables TPROXY for the user's gearup.slice, runs gearup-linux boost
# with --exit-on-stdin-eof, and ALWAYS tears down nftables on exit (zero second password prompt).

TARGET_UID=""
SESSION_FILE=""
GEARUP_BIN=""
TPROXY_SCRIPT=""
GID_VAL=""
SID_VAL=""
NODE_INDEX="0"
TCP_PORT="19800"
UDP_PORT="19801"
VERBOSE="0"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --uid) TARGET_UID="$2"; shift 2 ;;
        --session-file) SESSION_FILE="$2"; shift 2 ;;
        --bin) GEARUP_BIN="$2"; shift 2 ;;
        --tproxy) TPROXY_SCRIPT="$2"; shift 2 ;;
        --gid) GID_VAL="$2"; shift 2 ;;
        --sid) SID_VAL="$2"; shift 2 ;;
        --node-index) NODE_INDEX="$2"; shift 2 ;;
        --tcp-port) TCP_PORT="$2"; shift 2 ;;
        --udp-port) UDP_PORT="$2"; shift 2 ;;
        --verbose) VERBOSE="1"; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [[ "$(id -u)" -ne 0 ]]; then
    echo "Must be run as root (via pkexec or sudo)." >&2
    exit 1
fi

if [[ -z "${TARGET_UID}" || -z "${GEARUP_BIN}" || -z "${TPROXY_SCRIPT}" || -z "${GID_VAL}" || -z "${SID_VAL}" ]]; then
    echo "Missing required arguments." >&2
    exit 2
fi

if [[ ! -x "${GEARUP_BIN}" || ! -x "${TPROXY_SCRIPT}" ]]; then
    echo "Helper binary/script not executable: bin=${GEARUP_BIN} tproxy=${TPROXY_SCRIPT}" >&2
    exit 1
fi

TPROXY_UP="0"
cleanup() {
    if [[ "${TPROXY_UP}" == "1" ]]; then
        "${TPROXY_SCRIPT}" down || true
        TPROXY_UP="0"
    fi
}
trap cleanup EXIT INT TERM HUP

"${TPROXY_SCRIPT}" up --uid "${TARGET_UID}" --tcp-port "${TCP_PORT}" --udp-port "${UDP_PORT}"
TPROXY_UP="1"

ARGS=(
    boost
    --gid "${GID_VAL}"
    --sid "${SID_VAL}"
    --node-index "${NODE_INDEX}"
    --listen-tcp "${TCP_PORT}"
    --listen-udp "${UDP_PORT}"
    --exit-on-stdin-eof
)
if [[ -n "${SESSION_FILE}" ]]; then
    ARGS+=(--session-file "${SESSION_FILE}")
fi
if [[ "${VERBOSE}" == "1" ]]; then
    ARGS+=(--verbose)
fi

# Run in foreground (do NOT exec) so EXIT trap always cleans up nftables rules!
"${GEARUP_BIN}" "${ARGS[@]}"
