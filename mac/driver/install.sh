#!/bin/bash
# Install (or update) the EMBERLINE device: copies it into /Library/Audio/Plug-Ins/HAL and restarts the Mac's audio
# system (sound stops for a moment). Needs an administrator:  sudo mac/driver/install.sh
set -euo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin
[[ $(id -u) -eq 0 ]] || { echo "Run as an administrator: sudo $0" >&2; exit 1; }
src="$(cd "$(dirname "$0")/../.." && pwd)/build/Emberline.driver"
[[ -d $src ]] || { echo "Build it first: mac/driver/build.sh" >&2; exit 1; }
hal=/Library/Audio/Plug-Ins/HAL
rm -rf "$hal/Emberline.driver"
ditto "$src" "$hal/Emberline.driver"
chown -R root:wheel "$hal/Emberline.driver"
killall coreaudiod 2>/dev/null || true
echo "Installed $hal/Emberline.driver; the audio system restarts (EMBERLINE appears in a few seconds)."
