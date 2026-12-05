#!/usr/bin/env bash
# One-time host setup inside WSL2 Ubuntu (Windows 11) or native Ubuntu 22.04/24.04.
# SPDX-License-Identifier: MIT
set -euo pipefail

sudo apt-get update
sudo apt-get install -y make qemu-system-x86 qemu-utils bridge-utils net-tools socat openssh-client

if [ -e /dev/kvm ]; then
    echo "KVM available: QEMU will run QNX with hardware acceleration."
    sudo usermod -aG kvm "$USER" || true
else
    echo "WARNING: /dev/kvm missing. QEMU falls back to TCG emulation (slower, more jitter)."
    echo "On Windows 11 enable 'Virtual Machine Platform' and make sure nestedVirtualization is not disabled in .wslconfig."
fi

[ -f "$HOME/.ssh/id_ed25519" ] || ssh-keygen -t ed25519 -N "" -f "$HOME/.ssh/id_ed25519"

if [ -f "$HOME/qnx800/qnxsdp-env.sh" ]; then
    echo "QNX SDP 8.0 found at ~/qnx800"
else
    echo "QNX SDP 8.0 not found at ~/qnx800 - install it with QNX Software Center (see docs/SETUP.md)."
fi
