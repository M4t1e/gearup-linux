#!/usr/bin/env bash
set -euo pipefail

# Manages nftables + ip rule/route TPROXY interception for GearUP Linux.
#
# Modes:
#   routes (default): Intercepts ONLY game server subnets from GearUP's cmd=95541 route_table
#                     for ALL processes, launchers, and multi-window game instances automatically.
#   global:           Intercepts ALL non-LAN IPv4 traffic for the target user UID (all windows/apps).
#   cgroup:           Intercepts ONLY processes launched inside user cgroup2 slice `gearup.slice`.
#
# Anti-loop protection: gearup-linux sets SO_MARK=0x79 on all its own sockets, and nftables
# immediately bypasses mark 0x79 + relay_ip + RFC1918/loopback subnets in every mode.
#
# Usage:
#   sudo ./scripts/gearup-tproxy.sh up [--mode routes|global|cgroup] [--uid 1000]
#       [--routes-file /path/to/routes.txt] [--relay-ip IP] [--tcp-port 19800] [--udp-port 19801]
#   sudo ./scripts/gearup-tproxy.sh down
#   sudo ./scripts/gearup-tproxy.sh status

TABLE_NAME="gearup_linux"
FWMARK="0x78"
BYPASS_MARK="0x79"
ROUTE_TABLE="178"
STATE_DIR="/run/gearup-linux"

MODE="cgroup"
ROUTES_FILE=""
RELAY_IP=""
TCP_PORT="19800"
UDP_PORT="19801"
BLOCK_IPV6="1"
TARGET_UID="${SUDO_UID:-}"

ACTION="${1:-}"
if [[ -z "${ACTION}" ]]; then
    echo "Usage: sudo $0 <up|down|status> [--mode routes|global|cgroup] [--uid <uid>] [--routes-file FILE] [--relay-ip IP]" >&2
    exit 2
fi
shift || true

while [[ $# -gt 0 ]]; do
    case "$1" in
        --mode) MODE="$2"; shift 2 ;;
        --uid) TARGET_UID="$2"; shift 2 ;;
        --routes-file) ROUTES_FILE="$2"; shift 2 ;;
        --relay-ip) RELAY_IP="$2"; shift 2 ;;
        --tcp-port) TCP_PORT="$2"; shift 2 ;;
        --udp-port) UDP_PORT="$2"; shift 2 ;;
        --block-ipv6) BLOCK_IPV6="$2"; shift 2 ;;
        *) echo "Unknown argument: $1" >&2; exit 2 ;;
    esac
done

require_root() {
    if [[ "$(id -u)" -ne 0 ]]; then
        echo "This script must be run as root (use sudo or pkexec)." >&2
        exit 1
    fi
}

valid_ipv4() {
    [[ "$1" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]]
}

valid_cidr() {
    [[ "$1" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}/[0-9]{1,2}$ ]]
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
    rm -f "${STATE_DIR}/tproxy.nft" "${STATE_DIR}/mode"
    echo "[gearup-tproxy] cleaned up nftables table inet ${TABLE_NAME} and route table ${ROUTE_TABLE}."
}

do_up() {
    require_root
    modprobe nft_tproxy 2>/dev/null || true
    mkdir -p "${STATE_DIR}"

    if [[ ! -f "${STATE_DIR}/prev_rp_filter_all" ]]; then
        sysctl -n net.ipv4.conf.all.rp_filter > "${STATE_DIR}/prev_rp_filter_all"
    fi
    if [[ ! -f "${STATE_DIR}/prev_rp_filter_lo" ]]; then
        sysctl -n net.ipv4.conf.lo.rp_filter > "${STATE_DIR}/prev_rp_filter_lo"
    fi
    sysctl -qw net.ipv4.conf.all.rp_filter=2
    sysctl -qw net.ipv4.conf.lo.rp_filter=2

    local relay_bypass_rule=""
    if [[ -n "${RELAY_IP}" ]]; then
        if ! valid_ipv4 "${RELAY_IP}"; then
            echo "Invalid --relay-ip: ${RELAY_IP}" >&2
            exit 2
        fi
        relay_bypass_rule="        ip daddr ${RELAY_IP} return"
    fi

    local nft_file="${STATE_DIR}/tproxy.nft"

    if [[ "${MODE}" == "routes" ]]; then
        if [[ -z "${ROUTES_FILE}" || ! -r "${ROUTES_FILE}" ]]; then
            echo "Mode 'routes' requires readable --routes-file." >&2
            exit 1
        fi

        local vpn_list=()
        local bypass_list=()
        while IFS=' ' read -r kind cidr _; do
            [[ -z "${kind}" || "${kind}" == \#* ]] && continue
            if ! valid_cidr "${cidr}"; then
                continue
            fi
            if [[ "${kind}" == "vpn" ]]; then
                vpn_list+=("${cidr}")
            elif [[ "${kind}" == "bypass" ]]; then
                bypass_list+=("${cidr}")
            fi
        done < "${ROUTES_FILE}"

        if [[ "${#vpn_list[@]}" -eq 0 ]]; then
            echo "No valid game route CIDRs found in ${ROUTES_FILE}." >&2
            exit 1
        fi

        local vpn_joined
        vpn_joined="$(IFS=,; echo "${vpn_list[*]}")"
        local bypass_set_block=""
        local bypass_rule=""
        if [[ "${#bypass_list[@]}" -gt 0 ]]; then
            local bypass_joined
            bypass_joined="$(IFS=,; echo "${bypass_list[*]}")"
            bypass_set_block="    set bypass_routes {
        type ipv4_addr
        flags interval
        auto-merge
        elements = { ${bypass_joined} }
    }"
            bypass_rule="        ip daddr @bypass_routes return"
        fi

        cat > "${nft_file}" <<EOF
table inet ${TABLE_NAME} {
    set game_routes {
        type ipv4_addr
        flags interval
        auto-merge
        elements = { ${vpn_joined} }
    }
${bypass_set_block}

    chain output {
        type route hook output priority mangle; policy accept;
        meta mark ${BYPASS_MARK} return
        ip daddr { 127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16, 224.0.0.0/4, 255.255.255.255 } return
${relay_bypass_rule}
${bypass_rule}
        ip daddr @game_routes meta l4proto { tcp, udp } meta mark set ${FWMARK}
    }

    chain prerouting {
        type filter hook prerouting priority mangle; policy accept;
        iifname "lo" meta nfproto ipv4 meta mark ${FWMARK} meta l4proto tcp tproxy ip to 127.0.0.1:${TCP_PORT} accept
        iifname "lo" meta nfproto ipv4 meta mark ${FWMARK} meta l4proto udp tproxy ip to 127.0.0.1:${UDP_PORT} accept
    }
}
EOF
        echo "[gearup-tproxy] mode=routes (${#vpn_list[@]} game subnets, ${#bypass_list[@]} bypass subnets; multi-window & all launchers auto-boosted)"

    elif [[ "${MODE}" == "global" ]]; then
        if [[ -z "${TARGET_UID}" || "${TARGET_UID}" == "0" ]]; then
            echo "Mode 'global' requires non-root --uid <uid>." >&2
            exit 1
        fi

        # Resolve Control Plane IPv4 addresses so GUI stays responsive even in global mode
        local ctrl_ips=()
        while IFS= read -r ip_line; do
            if valid_ipv4 "${ip_line}"; then
                ctrl_ips+=("${ip_line}")
            fi
        done < <(getent ahostsv4 glg.booster.gearupportal.com win.booster.gearupportal.com 2>/dev/null | awk '{print $1}' | sort -u)

        local ctrl_bypass_rule=""
        if [[ "${#ctrl_ips[@]}" -gt 0 ]]; then
            local ctrl_joined
            ctrl_joined="$(IFS=,; echo "${ctrl_ips[*]}")"
            ctrl_bypass_rule="        ip daddr { ${ctrl_joined} } return"
        fi

        local ipv6_rule=""
        if [[ "${BLOCK_IPV6}" == "1" ]]; then
            ipv6_rule="        ip6 daddr != ::1 reject with icmpv6 admin-prohibited"
        fi

        cat > "${nft_file}" <<EOF
table inet ${TABLE_NAME} {
    chain output {
        type route hook output priority mangle; policy accept;
        meta mark ${BYPASS_MARK} return
        meta skuid != ${TARGET_UID} return
        ip daddr { 127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16, 224.0.0.0/4, 255.255.255.255 } return
${relay_bypass_rule}
${ctrl_bypass_rule}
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
        echo "[gearup-tproxy] mode=global (all IPv4 windows & apps of uid=${TARGET_UID})"

    elif [[ "${MODE}" == "cgroup" ]]; then
        if [[ -z "${TARGET_UID}" || "${TARGET_UID}" == "0" ]]; then
            echo "Specify your non-root gaming user UID via SUDO_UID or --uid <uid> (e.g. --uid 1000)." >&2
            exit 1
        fi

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
            exit 1
        fi

        local ipv6_rule=""
        if [[ "${BLOCK_IPV6}" == "1" ]]; then
            ipv6_rule="        ip6 daddr != ::1 reject with icmpv6 admin-prohibited"
        fi

        cat > "${nft_file}" <<EOF
table inet ${TABLE_NAME} {
    chain output {
        type route hook output priority mangle; policy accept;
        meta mark ${BYPASS_MARK} return
        socket cgroupv2 level ${cgroup_level} != "${cgroup_path}" return
        ip daddr { 127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16, 224.0.0.0/4, 255.255.255.255 } return
${relay_bypass_rule}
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
        echo "[gearup-tproxy] mode=cgroup (level ${cgroup_level} \"${cgroup_path}\")"
    else
        echo "Unknown --mode '${MODE}' (expected routes|global|cgroup)" >&2
        exit 2
    fi

    nft -c -f "${nft_file}"
    nft delete table inet "${TABLE_NAME}" 2>/dev/null || true
    nft -f "${nft_file}"

    while ip rule del fwmark "${FWMARK}" lookup "${ROUTE_TABLE}" 2>/dev/null; do :; done
    ip rule add fwmark "${FWMARK}" lookup "${ROUTE_TABLE}" priority 178
    ip route replace local 0.0.0.0/0 dev lo table "${ROUTE_TABLE}"
    echo "${MODE}" > "${STATE_DIR}/mode"

    echo "[gearup-tproxy] redirecting IPv4 TCP -> 127.0.0.1:${TCP_PORT}, UDP -> 127.0.0.1:${UDP_PORT}"
}

do_status() {
    echo "=== mode ==="
    cat "${STATE_DIR}/mode" 2>/dev/null || echo "(inactive)"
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
