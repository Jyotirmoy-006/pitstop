#!/usr/bin/env bash
# Boot the mkqnximage x86_64 image detached, with user-mode networking (no root, no bridge).
#   host forwards:  127.0.0.1:2222 -> guest ssh (22)     127.0.0.1:8080 -> guest dashboard (8080)
# Loopback only on purpose: the dashboard API has no login and can queue AI goals that end in
# code running on the target. WSL still forwards localhost to Windows.
# Usage: qemu_run.sh start|stop|status|log
# SPDX-License-Identifier: MIT
set -euo pipefail
# QEMU processes of THIS VM only: same disk name AND working directory $VM. Other projects may
# run their own QEMU images (with the same relative disk name) on this machine; never touch those.
our_qemu() {
    for p in $(pgrep -f "qemu-system-x86_64 .*-drive file=output/disk-qemu.vmdk" || true); do
        [ "$(readlink "/proc/$p/cwd" 2>/dev/null)" = "$(cd "$VM" && pwd -P)" ] && echo "$p"
    done
    return 0
}

VM="${PITSTOP_VM:-$HOME/pitstop-vm}"
CPUS="${PITSTOP_CPUS:-4}"
RAM="${PITSTOP_RAM:-2048}"
cd "$VM"

case "${1:-status}" in
start)
    # never boot a second VM on the same disk (it skews timing and can corrupt the disk):
    # look for the process itself, not only the pid file, which can be stale
    running="$(our_qemu | head -1)"
    if [ -n "$running" ]; then
        echo "$running" > output/qemu.pid
        echo "already running (pid $running)"; exit 0
    fi
    accel=(-cpu max)
    [ -w /dev/kvm ] && accel=(--enable-kvm -cpu host)
    : > output/console.log
    setsid nohup qemu-system-x86_64 \
        "${accel[@]}" -smp "$CPUS" -m "$RAM" \
        -kernel output/ifs.bin \
        -drive file=output/disk-qemu.vmdk,if=ide,id=drv0 \
        -netdev user,id=net0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:8080-:8080 \
        -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56 \
        -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 \
        -display none -monitor none -serial file:output/console.log \
        -pidfile output/qemu.pid \
        >output/qemu.stdout 2>&1 < /dev/null &
    sleep 1
    echo "started (pid $(cat output/qemu.pid 2>/dev/null || echo '?')), accel: ${accel[0]}"
    ;;
stop)
    if [ -f output/qemu.pid ]; then kill "$(cat output/qemu.pid)" 2>/dev/null || true; rm -f output/qemu.pid; fi
    for p in $(our_qemu); do kill "$p" 2>/dev/null || true; done   # any stray instance of THIS VM
    sleep 1
    echo stopped
    ;;
status)
    if [ -f output/qemu.pid ] && kill -0 "$(cat output/qemu.pid)" 2>/dev/null; then echo "running (pid $(cat output/qemu.pid))"; else echo "not running"; exit 1; fi
    ;;
log)
    tail -n "${2:-40}" output/console.log
    ;;
*) sed -n '2,6p' "$0"; exit 1 ;;
esac
