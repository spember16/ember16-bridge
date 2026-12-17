#!/bin/bash
# Remove the EMBERLINE device (only ours) and restart the Mac's audio system:  sudo mac/driver/uninstall.sh
set -euo pipefail
PATH=/usr/bin:/bin:/usr/sbin:/sbin
[[ $(id -u) -eq 0 ]] || { echo "Run as an administrator: sudo $0" >&2; exit 1; }
d=/Library/Audio/Plug-Ins/HAL/Emberline.driver
[[ -d $d ]] || { echo "Not installed."; exit 0; }
[[ $(plutil -extract CFBundleIdentifier raw -o - "$d/Contents/Info.plist" 2>/dev/null) == com.ember16.emberline ]] || { echo "$d is not EMBERLINE's; left alone." >&2; exit 1; }
rm -rf "$d"
killall coreaudiod 2>/dev/null || true
echo "Removed $d."
