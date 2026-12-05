#!/usr/bin/env bash
# Run a QNX shell script file on the target: host/wsl/tcmd.sh path/to/script.sh
# (avoids nested quoting through PowerShell/WSL). SPDX-License-Identifier: MIT
H="$(cd "$(dirname "$0")" && pwd)"
bash "$H/pitstop.sh" ssh 'sh -s' < "$1"
