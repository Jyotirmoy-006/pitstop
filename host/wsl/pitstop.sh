#!/usr/bin/env bash
# PitStop host helper (WSL2 Ubuntu / Ubuntu). Usage:
#   host/wsl/pitstop.sh build      cross-compile everything with qcc (QNX SDP 8.0)
#   host/wsl/pitstop.sh image      create the QNX 8.0 x86_64 QEMU image with mkqnximage
#   host/wsl/pitstop.sh up         boot the image headless and forward the dashboard to :8080
#   host/wsl/pitstop.sh deploy     copy binaries + dashboard to /data/pitstop and start the demo
#   host/wsl/pitstop.sh ssh        shell on the target
#   host/wsl/pitstop.sh down       stop the image
#   host/wsl/pitstop.sh all        build + image + up + deploy
# SPDX-License-Identifier: MIT
set -euo pipefail

REPO="$(cd "$(dirname "$0")/../.." && pwd)"
SDP="${QNX_SDP:-$HOME/qnx800}"
VM="${PITSTOP_VM:-$HOME/pitstop-vm}"
ARCH="${ARCH:-x86_64}"
KEY="$HOME/.ssh/id_ed25519"
SSH_OPTS=(-i "$KEY" -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)

env_sdp() {
    # shellcheck disable=SC1091
    source "$SDP/qnxsdp-env.sh" >/dev/null
}

target_ip() {
    (cd "$VM" && env_sdp && mkqnximage --getip)
}

cmd_build() {
    env_sdp
    make -C "$REPO/qnx" ARCH="$ARCH"
    echo "built: $REPO/build/$ARCH"
    file "$REPO/build/$ARCH/pitstopd" || true
}

cmd_image() {
    env_sdp
    mkdir -p "$VM"
    cd "$VM"
    mkqnximage --type=qemu --arch="$ARCH" --hostname=pitstop --ssh-ident="$KEY.pub" --build
}

cmd_up() {
    cd "$VM"
    env_sdp
    mkqnximage --run=-h
    local ip
    ip="$(mkqnximage --getip)"
    echo "QNX target is up at $ip"
    pkill -f "socat TCP-LISTEN:8080" 2>/dev/null || true
    nohup socat TCP-LISTEN:8080,fork,reuseaddr "TCP:$ip:8080" >/dev/null 2>&1 &
    echo "Dashboard (once deployed): http://localhost:8080  (WSL forwards localhost to Windows)"
}

cmd_deploy() {
    local ip
    ip="$(target_ip)"
    ssh "${SSH_OPTS[@]}" "root@$ip" "mkdir -p /data/pitstop/bin /data/pitstop/www"
    scp "${SSH_OPTS[@]}" "$REPO/build/$ARCH/"* "root@$ip:/data/pitstop/bin/"
    scp "${SSH_OPTS[@]}" "$REPO/web/index.html" "root@$ip:/data/pitstop/www/"
    scp "${SSH_OPTS[@]}" "$REPO/qnx/scripts/start.sh" "root@$ip:/data/pitstop/"
    ssh "${SSH_OPTS[@]}" "root@$ip" "chmod 755 /data/pitstop/bin/*; sh /data/pitstop/start.sh"
}

cmd_ssh() {
    ssh "${SSH_OPTS[@]}" "root@$(target_ip)"
}

cmd_down() {
    pkill -f "socat TCP-LISTEN:8080" 2>/dev/null || true
    (cd "$VM" && env_sdp && mkqnximage --stop)
}

case "${1:-}" in
    build) cmd_build ;;
    image) cmd_image ;;
    up) cmd_up ;;
    deploy) cmd_deploy ;;
    ssh) cmd_ssh ;;
    down) cmd_down ;;
    all) cmd_build; cmd_image; cmd_up; sleep 5; cmd_deploy ;;
    *) sed -n '2,10p' "$0"; exit 1 ;;
esac
