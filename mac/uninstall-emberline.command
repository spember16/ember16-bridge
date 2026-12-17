#!/bin/bash
# Uninstall EMBERLINE Bridge + the EMBERLINE audio device (what EMBERLINE-Bridge-<version>.pkg installed).
# Double-click it: Terminal opens and asks for your administrator password.
PATH=/usr/bin:/bin:/usr/sbin:/sbin
APP_PKG_ID=com.ember16.bridge.pkg.app          # keep in sync with mac/make_pkg.sh
DRIVER_PKG_ID=com.ember16.bridge.pkg.driver
app="/Applications/EMBERLINE Bridge.app"
drv=/Library/Audio/Plug-Ins/HAL/Emberline.driver

if [[ $(id -u) -ne 0 ]]; then
  echo "Uninstall EMBERLINE Bridge and the EMBERLINE audio device."
  echo "This removes:"
  echo "  $app"
  echo "  $drv"
  echo "and restarts the Mac's audio system (sound stops for a moment)."
  echo
  read -r -p "Continue? [y/N] " a
  [[ $a == [yY]* ]] || { echo "Nothing removed."; exit 0; }
  echo "Type your administrator password (it is not shown while you type):"
  exec sudo "$0" --confirmed
fi
[[ ${1:-} == --confirmed ]] || { echo "Run it without sudo: it asks for the password itself." >&2; exit 1; }

# quit the app first (it plays into the device)
pkill -x "EMBERLINE Bridge" 2>/dev/null && sleep 1

if [[ -d $app ]]; then
  if [[ $(plutil -extract CFBundleIdentifier raw -o - "$app/Contents/Info.plist" 2>/dev/null) == com.ember16.bridge ]]; then
    rm -rf "$app" && echo "Removed $app"
  else
    echo "$app is not EMBERLINE Bridge; left alone." >&2
  fi
else
  echo "Not installed: $app"
fi

if [[ -d $drv ]]; then
  if [[ $(plutil -extract CFBundleIdentifier raw -o - "$drv/Contents/Info.plist" 2>/dev/null) == com.ember16.emberline ]]; then
    rm -rf "$drv" && echo "Removed $drv"
  else
    echo "$drv is not EMBERLINE's; left alone." >&2
  fi
else
  echo "Not installed: $drv"
fi

for id in "$APP_PKG_ID" "$DRIVER_PKG_ID"; do
  pkgutil --pkg-info "$id" >/dev/null 2>&1 && pkgutil --forget "$id" >/dev/null && echo "Forgot installer receipt $id"
done

killall coreaudiod 2>/dev/null || true
echo
echo "Done. The audio system restarts (a few seconds). You can close this window."
