#!/usr/bin/env bash
set -euo pipefail

# Manages nftables + ip rule/route TPROXY interception scoped ONLY to user cgroup2 slice `gearup.slice`.
# Processes outside `gearup.slice` (including gearup-linux itself) are completely unaffected.
#
# Usage:
#   sudo ./scripts/gearup-tproxy.sh up [--uid 1000] [--tcp-port 19800] [--udp-port 19801] [--block-ipv6 1]
#   sudo ./scripts/gearup-tproxy.sh down
#   sudo ./scripts/gearup-tproxy.sh status

TABLE_NAME="gearup_linux"
FWMARK="0x78"
ROUTE_TABLE="178"
STATE_DIR="/run/gearup-linux"

TCP_PORT="19800"
UDP_PORT="19801"
BLOCK_IPV6="1"
TARGET_UID="${SUDO_UID:-}"

ACTION="${1:-}"
if [[ -z "${ACTION}" ]]; then
    echo "Usage: sudo $0 <up|down|status> [--uid <uid>] [--tcp-port 19800] [--udp-port 19801] [--block-ipv6 0|1]" >&2
    exit 2
fi
shift || true

while [[ $# -gt 0 ]]; do
    case "$1" in
        --uid) TARGET_UID="$2"; shift 2 ;;
        --tcp-port) TCP_PORT="$2"; shift 2 ;;
        --udp-port) UDP_PORT="$2"; shift 2 ;;
        --block-ipv6) BLOCK_IPV6="$2"; shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done

require_root() {
    if [[ "$(id -u)" -ne 0 ]]; then
        echo "This script must be run as root (use sudo)." >&2
        exit 1
    fi
}

do_down() {
    require_root
    nft delete table inet "${TABLE_NAME}" 2>/dev/null || true
    while ip rule del fwmark "${FWMARK}" lookup "${ROUTE_TABLE}" 2>/dev/null; do :; done
    ip route flush table "${ROUTE_TABLE}" 2>/dev/null || true

    if [[ -f "${STATE_DIR}/prev_rp_filter_all" ]]; then
        sysctl -qw "net.ipv4.conf.all.rp_filter=$(cat "${STATE_DIR}/prev_rp_filter_all")" || true
        rm -f "${STATE_DIR}/prev_rp_filter_all"
    fi
    if [[ -f "${STATE_DIR}/prev_rp_filter_lo" ]]; then
        sysctl -qw "net.ipv4.conf.lo.rp_filter=$(cat "${STATE_DIR}/prev_rp_filter_lo")" || true
        rm -f "${STATE_DIR}/prev_rp_filter_lo"
    fi
    echo "[gearup-tproxy] cleaned up nftables table inet ${TABLE_NAME} and route table ${ROUTE_TABLE}."
}

do_up() {
    require_root
    if [[ -z "${TARGET_UID}" || "${TARGET_UID}" == "0" ]]; then
        echo "Specify your non-root gaming user UID via SUDO_UID or --uid <uid> (e.g. --uid 1000)." >&2
        exit 1
    fi

    modprobe nft_tproxy 2>/dev/null || true

    local cgroup_path="user.slice/user-${TARGET_UID}.slice/user@${TARGET_UID}.service/gearup.slice"
    local cgroup_fs="/sys/fs/cgroup/${cgroup_path}"
    local cgroup_level=4

    if [[ ! -d "${cgroup_fs}" ]]; then
        local user_name
        user_name="$(id -nu "${TARGET_UID}")"
        if [[ -d "/run/user/${TARGET_UID}" ]]; then
            su -s /bin/sh "${user_name}" -c \
                "XDG_RUNTIME_DIR=/run/user/${TARGET_UID} DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/${TARGET_UID}/bus systemd-run --user --scope --slice=gearup.slice -- true" \
                >/dev/null 2>&1 || true
        fi
        if [[ ! -d "${cgroup_fs}" ]]; then
            mkdir -p "${cgroup_fs}" 2>/dev/null || true
        fi
    fi

    if [[ ! -d "${cgroup_fs}" ]]; then
        echo "Error: cgroup2 directory ${cgroup_fs} does not exist." >&2
        echo "Run as your normal user: systemd-run --user --scope --slice=gearup.slice -- true" >&2
        exit 1
    fi

    mkdir -p "${STATE_DIR}"

    if [[ ! -f "${STATE_DIR}/prev_rp_filter_all" ]]; then
        sysctl -n net.ipv4.conf.all.rp_filter > "${STATE_DIR}/prev_rp_filter_all"
    fi
    if [[ ! -f "${STATE_DIR}/prev_rp_filter_lo" ]]; then
        sysctl -n net.ipv4.conf.lo.rp_filter > "${STATE_DIR}/prev_rp_filter_lo"
    fi
    sysctl -qw net.ipv4.conf.all.rp_filter=2
    sysctl -qw net.ipv4.conf.lo.rp_filter=2

    local ipv6_rule=""
    if [[ "${BLOCK_IPV6}" == "1" ]]; then
        ipv6_rule="        ip6 daddr != ::1 reject with icmpv6 admin-prohibited"
    fi

    local nft_file="${STATE_DIR}/tproxy.nft"
    cat > "${nft_file}" <<EOF
table inet ${TABLE_NAME} {
    chain output {
        type route hook output priority mangle; policy accept;
        socket cgroupv2 level ${cgroup_level} != "${cgroup_path}" return
        ip daddr { 127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16, 224.0.0.0/4, 255.255.255.255 } return
${ipv6_rule}
        meta nfproto ipv4 meta l4proto { tcp, udp } meta mark set ${FWMARK}
    }

    chain prerouting {
        type filter hook prerouting priority mangle; policy accept;
        iifname "lo" meta nfproto ipv4 meta mark ${FWMARK} meta l4proto tcp tproxy ip to 127.0.0.1:${TCP_PORT} accept
        iifname "lo" meta nfproto ipv4 meta mark ${FWMARK} meta l4proto udp tproxy ip to 127.0.0.1:${UDP_PORT} accept
    }
}
EOF

    nft -c -f "${nft_file}"
    nft delete table inet "${TABLE_NAME}" 2>/dev/null || true
    nft -f "${nft_file}"

    while ip rule del fwmark "${FWMARK}" lookup "${ROUTE_TABLE}" 2>/dev/null; do :; done
    ip rule add fwmark "${FWMARK}" lookup "${ROUTE_TABLE}" priority 178
    ip route replace local 0.0.0.0/0 dev lo table "${ROUTE_TABLE}"

    echo "[gearup-tproxy] active for cgroupv2 level ${cgroup_level} \"${cgroup_path}\""
    echo "[gearup-tproxy] redirecting IPv4 TCP -> 127.0.0.1:${TCP_PORT}, UDP -> 127.0.0.1:${UDP_PORT}"
}

do_status() {
    echo "=== nftables inet ${TABLE_NAME} ==="
    nft list table inet "${TABLE_NAME}" 2>/dev/null || echo "(not loaded)"
    echo "=== ip rule ==="
    ip rule show | grep -E "fwmark ${FWMARK}|lookup ${ROUTE_TABLE}" || echo "(no rule)"
    echo "=== ip route table ${ROUTE_TABLE} ==="
    ip route show table "${ROUTE_TABLE}" 2>/dev/null || echo "(empty)"
    echo "=== sysctl rp_filter ==="
    echo "all=$(sysctl -n net.ipv4.conf.all.rp_filter) lo=$(sysctl -n net.ipv4.conf.lo.rp_filter)"
}

case "${ACTION}" in
    up) do_up ;;
    down) do_down ;;
    status) do_status ;;
    *)
        echo "Unknown action: ${ACTION} (expected up|down|status)" >&2
        exit 2
        ;;
esac
