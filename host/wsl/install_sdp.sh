#!/usr/bin/env bash
# Install QNX SDP 8.0 headless with QNX Software Center's command-line tool.
# Prompts for your QNX Everywhere licence key and myQNX login; nothing is stored on disk
# or echoed. Run inside WSL:  bash host/wsl/install_sdp.sh
# SPDX-License-Identifier: MIT
set -euo pipefail

QSC="$HOME/qnx/qnxsoftwarecenter"
DEST="$HOME/qnx800"
# the installer from QNX: $QNX_DOWNLOADS, else any Windows user's Downloads folder, else ~
DL="${QNX_DOWNLOADS:-$(dirname "$(ls -t /mnt/c/Users/*/Downloads/qnx-setup-*linux*.run 2>/dev/null | head -1)" 2>/dev/null)}"
DL="${DL:-$HOME}"

run="$(ls -t "$DL"/qnx-setup-*linux*.run 2>/dev/null | head -1 || true)"
if [ ! -x "$QSC/qnxsoftwarecenter_clt" ]; then
    if [ -z "$run" ]; then
        echo "No qnx-setup-*-linux.run in $DL. Download 'QNX Software Center for Linux' first."
        exit 1
    fi
    echo "Unpacking $(basename "$run") ..."
    mkdir -p "$HOME/qnx"
    cp "$run" "$HOME/qnx-setup.run" && chmod +x "$HOME/qnx-setup.run"
    "$HOME/qnx-setup.run" --tar xf -C "$HOME/qnx"
fi
CLT="$QSC/qnxsoftwarecenter_clt"

echo
echo "=== QNX login (input is not shown and not saved) ==="
read -r -p "myQNX e-mail: " QNX_USER
read -r -s -p "myQNX password: " QNX_PASSWORD; echo
read -r -p "QNX Everywhere licence key (Enter to skip if already on your account): " LICENSE_KEY

if [ -n "$LICENSE_KEY" ]; then
    "$CLT" -addLicenseKey "$LICENSE_KEY"
fi

echo "Fetching and activating the licence keys on your myQNX account ..."
"$CLT" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" -syncLicenseKeys || true
"$CLT" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" -activateAll || true
"$CLT" -listLicenseKeys || true

echo "Installing QNX SDP 8.0 to $DEST (several GB, 15-40 min) ..."
"$CLT" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" -mirrorBaseline qnx800
"$CLT" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" \
       -installBaseline com.qnx.qnx800 -destination "$DEST" -cleanInstall

# keep the login only for this shell session so the next step can add packages
export QNX_USER QNX_PASSWORD
echo "Looking for the Virtualization Drivers package (needed by mkqnximage for QEMU x86_64) ..."
"$CLT" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" -listPackages -destination "$DEST" \
    > "$HOME/qnx-packages.txt" 2>&1 || true
pkg="$(grep -io 'com\.qnx\.qnx800\.[a-z0-9._]*virt[a-z0-9._]*' "$HOME/qnx-packages.txt" | sort -u | head -5 || true)"
for p in $pkg; do
    echo "  installing $p"
    "$CLT" -myqnx.user "$QNX_USER" -myqnx.password "$QNX_PASSWORD" -installPackage "$p" -destination "$DEST" || true
done
unset QNX_PASSWORD

grep -q qnxsdp-env.sh "$HOME/.bashrc" || echo "source $DEST/qnxsdp-env.sh >/dev/null" >> "$HOME/.bashrc"
# shellcheck disable=SC1091
source "$DEST/qnxsdp-env.sh" >/dev/null
qcc -V 2>&1 | head -3 || true
echo
echo "DONE. You can close this window and tell Kiro."
