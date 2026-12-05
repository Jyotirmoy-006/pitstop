#!/usr/bin/env bash
# Print what the installed QNX SDP 8.0 provides. SPDX-License-Identifier: MIT
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null 2>&1
echo "QNX_HOST=$QNX_HOST"
echo "QNX_TARGET=$QNX_TARGET"
for t in qcc mkqnximage mkifs mkqnx6fsimg; do printf '%s -> ' "$t"; command -v "$t" || echo MISSING; done
echo "--- headers"
for h in sys/neutrino.h sys/dispatch.h sys/iofunc.h sys/slog2.h sys/syspage.h; do
    if [ -f "$QNX_TARGET/usr/include/$h" ]; then echo "ok   $h"; else echo "MISS $h"; fi
done
echo "--- libs (x86_64)"
for l in libslog2.so libsocket.so libm.so; do
    f=$(find "$QNX_TARGET/x86_64" -name "$l*" 2>/dev/null | head -1); echo "${f:-MISS $l}"
done
echo "--- boot / BSP pieces for QEMU x86_64"
ls "$QNX_TARGET/x86_64/boot/sys" 2>/dev/null | head -20
echo "--- virtualization / qemu related files"
find "$QNX_TARGET" "$QNX_HOST" -maxdepth 6 \( -iname '*virtio*' -o -iname '*qemu*' \) 2>/dev/null | head -15
echo "--- installed version"
"$HOME/qnx/qnxsoftwarecenter/qnxsoftwarecenter_clt" -listInstallationProperties -destination "$HOME/qnx800" 2>&1 | head -12
