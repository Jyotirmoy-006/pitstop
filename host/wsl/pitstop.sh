#!/usr/bin/env bash
# PitStop host helper (WSL2 Ubuntu / Ubuntu). Usage:
#   host/wsl/pitstop.sh build      cross-compile everything with qcc (QNX SDP 8.0)
#   host/wsl/pitstop.sh image      create the QNX 8.0 x86_64 QEMU image with mkqnximage
#   host/wsl/pitstop.sh up         boot the image (KVM, 4 CPUs); ssh -> :2222, dashboard -> :8080
#   host/wsl/pitstop.sh deploy     copy binaries + dashboard to /data/pitstop and start the demo
#   host/wsl/pitstop.sh ssh [cmd]  shell (or one command) on the target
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
PORT=2222

env_sdp() {
    # shellcheck disable=SC1091
    source "$SDP/qnxsdp-env.sh" >/dev/null
}

tssh() { ssh "${SSH_OPTS[@]}" -p "$PORT" root@127.0.0.1 "$@"; }

wait_ssh() {
    for _ in $(seq 1 60); do
        if tssh -o ConnectTimeout=3 true 2>/dev/null; then return 0; fi
        sleep 2
    done
    echo "target did not answer on ssh :$PORT; console log:"; bash "$REPO/host/wsl/qemu_run.sh" log 30
    return 1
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
    bash "$REPO/host/wsl/qemu_run.sh" start
    wait_ssh
    echo "QNX target is up: ssh -p $PORT root@127.0.0.1   dashboard: http://localhost:8080"
}

cmd_deploy() {
    # running binaries can't be overwritten: stop the demo first
    tssh "for p in hog telemd pitstopd plantd balance_v1 balance_v2 v3_crash v3_slow v3_signflip v3_timebomb; do slay -9 -f -Q \$p >/dev/null 2>&1; done; sleep 1; mkdir -p /data/pitstop/bin /data/pitstop/www"
    scp "${SSH_OPTS[@]}" -P "$PORT" "$REPO/build/$ARCH/"* "root@127.0.0.1:/data/pitstop/bin/"
    scp "${SSH_OPTS[@]}" -P "$PORT" "$REPO/web/index.html" "root@127.0.0.1:/data/pitstop/www/"
    scp "${SSH_OPTS[@]}" -P "$PORT" "$REPO/qnx/scripts/start.sh" "root@127.0.0.1:/data/pitstop/"
    tssh "chmod 755 /data/pitstop/bin/*; sh /data/pitstop/start.sh"
}

cmd_down() {
    bash "$REPO/host/wsl/qemu_run.sh" stop
}

case "${1:-}" in
    build) cmd_build ;;
    image) cmd_image ;;
    up) cmd_up ;;
    deploy) cmd_deploy ;;
    ssh) shift; tssh "$@" ;;
    down) cmd_down ;;
    all) cmd_build; cmd_image; cmd_up; cmd_deploy ;;
    *) sed -n '2,10p' "$0"; exit 1 ;;
esac
