#!/bin/bash
# Installs the netplay relay (nfsc-relay) on a Linux server (Ubuntu, Debian, Oracle Linux, ...): downloads its
# source from this project's release branch, builds it and runs it as a service on UDP port 40000 (or
# NFSC_RELAY_PORT). Run it on the server:
#   curl -fsSL https://raw.githubusercontent.com/pakkagames/need-for-speed-carbon-recomp/release/tools/nfsc-relay/install.sh | sudo bash
# Running it again updates the relay.
set -euo pipefail
PORT="${NFSC_RELAY_PORT:-40000}"
BASE="https://raw.githubusercontent.com/pakkagames/need-for-speed-carbon-recomp/release"

echo "== Installing the compiler"
if command -v apt-get >/dev/null; then
    apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq g++ curl >/dev/null
elif command -v dnf >/dev/null; then
    dnf install -y -q gcc-c++ curl
fi

echo "== Building nfsc-relay"
mkdir -p /opt/nfsc-relay/src/net
cd /opt/nfsc-relay/src
curl -fsSL "$BASE/runtime/net/relay_core.h" -o net/relay_core.h
curl -fsSL "$BASE/tools/nfsc-relay/main.cpp" -o main.cpp
g++ -O2 -std=c++17 -I. main.cpp -o ../nfsc-relay

echo "== Running it as a service"
id nfsc-relay >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin nfsc-relay
cat > /etc/systemd/system/nfsc-relay.service <<EOF
[Unit]
Description=Need for Speed Carbon netplay relay
After=network-online.target

[Service]
ExecStart=/opt/nfsc-relay/nfsc-relay $PORT
User=nfsc-relay
Restart=always
RestartSec=2

[Install]
WantedBy=multi-user.target
EOF
systemctl daemon-reload
systemctl enable nfsc-relay >/dev/null
systemctl restart nfsc-relay

echo "== Opening UDP port $PORT in this server's firewall"
# Oracle's Ubuntu images let only SSH in until told otherwise.
if command -v iptables >/dev/null; then
    iptables -C INPUT -p udp --dport "$PORT" -j ACCEPT 2>/dev/null || iptables -I INPUT -p udp --dport "$PORT" -j ACCEPT
    if command -v netfilter-persistent >/dev/null; then netfilter-persistent save >/dev/null 2>&1 || true; fi
fi
if command -v firewall-cmd >/dev/null; then
    firewall-cmd --permanent --add-port="$PORT/udp" >/dev/null && firewall-cmd --reload >/dev/null || true
fi

sleep 1
if systemctl is-active --quiet nfsc-relay; then
    echo "Done: nfsc-relay is running on UDP port $PORT."
    echo "Also allow UDP $PORT in your cloud provider's network settings (Oracle: the subnet's security list)."
else
    echo "nfsc-relay didn't start; see: journalctl -u nfsc-relay"
    exit 1
fi
