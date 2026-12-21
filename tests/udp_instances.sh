#!/usr/bin/env bash
set -eu

# No host routes, firewall rules, account or external server are used.
for tool in unshare ip nft; do
    if ! command -v "$tool" >/dev/null; then
        echo "SKIP: $tool is unavailable"
        exit 77
    fi
done
if ! unshare --user --map-root-user --net true 2>/dev/null; then
    echo "SKIP: unprivileged network namespaces unavailable"
    exit 77
fi
exec unshare --user --map-root-user --net bash -ec '
    ip link set lo up
    nft add table inet gearup_test
    nft "add chain inet gearup_test ingress { type filter hook prerouting priority mangle; policy accept; }"
    nft "add rule inet gearup_test ingress iifname lo ip daddr { 127.0.0.2, 127.0.0.3 } udp dport { 22101, 22102 } tproxy ip to 127.0.0.1:19801 accept" || exit 77
    exec "$1" --udp-instances
' _ "$1"
