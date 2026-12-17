#!/bin/bash
# Build the one-click macOS installer: dist/EMBERLINE-Bridge-<version>.pkg
#   EMBERLINE Bridge.app      -> /Applications
#   Emberline.driver (device) -> /Library/Audio/Plug-Ins/HAL   (then the Mac's audio system restarts)
#
#   mac/make_pkg.sh                         builds a universal app (build/pkg-app) and driver (mac/driver/build.sh)
#   APP=<path/to/EMBERLINE Bridge.app> DRIVER=<path/to/Emberline.driver> mac/make_pkg.sh   uses ready-made ones
#   JUCE_DIR=<path>                         JUCE source for the app build (default ~/code/juce-9)
#
# Signing (off by default: the pkg is unsigned and the bundles keep their ad hoc signatures). Set both to sign:
#   CODESIGN_IDENTITY="Developer ID Application: <name> (<team>)"   signs the app + driver (hardened runtime)
#   INSTALLER_IDENTITY="Developer ID Installer: <name> (<team>)"    signs the .pkg with productsign
# A signed pkg must also be notarized (xcrun notarytool submit ... --wait; xcrun stapler staple <pkg>) before
# Gatekeeper opens it without a warning.
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD

APP_PKG_ID=com.ember16.bridge.pkg.app          # keep in sync with mac/uninstall-emberline.command
DRIVER_PKG_ID=com.ember16.bridge.pkg.driver

version=$(sed -nE 's/^project\([A-Za-z0-9_]+ +VERSION +([0-9.]+).*/\1/p' CMakeLists.txt | head -1)
[[ -n $version ]] || { echo "No project(... VERSION x.y.z) in CMakeLists.txt" >&2; exit 1; }

# ---- 1. the app (universal) --------------------------------------------------------------------------------------
if [[ -z ${APP:-} ]]; then
  gen=(); command -v ninja >/dev/null && gen=(-G Ninja)
  cmake -S . -B build/pkg-app "${gen[@]}" -DCMAKE_BUILD_TYPE=Release -DJUCE_DIR="${JUCE_DIR:-$HOME/code/juce-9}" \
    -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0
  cmake --build build/pkg-app --config Release --parallel --target Ember16Bridge
  APP="build/pkg-app/Ember16Bridge_artefacts/Release/EMBERLINE Bridge.app"
fi
# ---- 2. the driver (universal; build.sh also tests it in-process) -------------------------------------------------
if [[ -z ${DRIVER:-} ]]; then
  mac/driver/build.sh
  DRIVER=build/Emberline.driver
fi
[[ -d $APP ]] || { echo "No app at $APP" >&2; exit 1; }
[[ -d $DRIVER ]] || { echo "No driver at $DRIVER" >&2; exit 1; }

universal() {   # both slices, or stop
  local info; info=$(lipo -info "$1")
  [[ $info == *arm64* && $info == *x86_64* ]] || { echo "Not universal (arm64 + x86_64): $info" >&2; exit 1; }
}
universal "$APP/Contents/MacOS/EMBERLINE Bridge"
universal "$DRIVER/Contents/MacOS/Emberline"
[[ $(plutil -extract CFBundleIdentifier raw -o - "$DRIVER/Contents/Info.plist") == com.ember16.emberline ]] \
  || { echo "$DRIVER is not the EMBERLINE driver" >&2; exit 1; }

# ---- 3. stage (no resource forks / Finder xattrs / .DS_Store) ------------------------------------------------------
# Note: on macOS 13+ every file gets a com.apple.provenance xattr that cannot be removed, and pkgbuild stores it as an
# empty AppleDouble "._name" entry next to each file (pkgutil --payload-files / lsbom list them). Installer folds those
# back into xattrs, so no ._ files land on disk (checked by extracting the payload with ditto -x: none, and the
# signatures stay valid).
stage=build/pkg-stage
rm -rf "$stage"; mkdir -p "$stage"/{app,driver,scripts/driver,res,pkgs}
export COPYFILE_DISABLE=1
ditto --norsrc --noextattr --noacl "$APP" "$stage/app/EMBERLINE Bridge.app"
ditto --norsrc --noextattr --noacl "$DRIVER" "$stage/driver/Emberline.driver"
find "$stage/app" "$stage/driver" \( -name .DS_Store -o -name '._*' \) -delete
chmod -R u=rwX,go=rX "$stage/app" "$stage/driver"

if [[ -n ${CODESIGN_IDENTITY:-} ]]; then
  codesign --force --deep --options runtime --timestamp -s "$CODESIGN_IDENTITY" "$stage/app/EMBERLINE Bridge.app"
  codesign --force --options runtime --timestamp -s "$CODESIGN_IDENTITY" "$stage/driver/Emberline.driver"
else   # ad hoc, the whole bundle (as CI does: without it a downloaded copy reads as damaged)
  codesign --force --deep -s - "$stage/app/EMBERLINE Bridge.app"
  codesign --force -s - "$stage/driver/Emberline.driver"
fi
codesign --verify --deep --strict "$stage/app/EMBERLINE Bridge.app"
codesign --verify --strict "$stage/driver/Emberline.driver"

# ---- 4. driver install scripts (same steps as mac/driver/install.sh) ----------------------------------------------
cat > "$stage/scripts/driver/preinstall" <<'EOF'
#!/bin/bash
# EMBERLINE: remove the previous device first, so no stale files stay inside the bundle (as mac/driver/install.sh)
PATH=/usr/bin:/bin:/usr/sbin:/sbin
rm -rf "$3/Library/Audio/Plug-Ins/HAL/Emberline.driver"
exit 0
EOF
cat > "$stage/scripts/driver/postinstall" <<'EOF'
#!/bin/bash
# EMBERLINE: owner root:wheel, read-only for others, then restart the audio system (as mac/driver/install.sh)
PATH=/usr/bin:/bin:/usr/sbin:/sbin
d="$3/Library/Audio/Plug-Ins/HAL/Emberline.driver"
if [[ -d $d ]]; then
  chown -R root:wheel "$d"
  chmod -R u=rwX,go=rX "$d"
fi
killall coreaudiod 2>/dev/null || true
exit 0
EOF
chmod 755 "$stage/scripts/driver/preinstall" "$stage/scripts/driver/postinstall"

# ---- 5. component packages (not relocatable: always /Applications, never an existing copy elsewhere) ---------------
component() {   # <name> <payload dir> <install location> <pkg id> [scripts dir]
  local name=$1 payload=$2 loc=$3 id=$4 scripts=${5:-} plist="$stage/$1-component.plist"
  pkgbuild --analyze --root "$payload" "$plist" >/dev/null
  local i=0
  while plutil -extract "$i" xml1 -o /dev/null "$plist" 2>/dev/null; do
    plutil -replace "$i.BundleIsRelocatable" -bool NO "$plist"
    plutil -replace "$i.BundleIsVersionChecked" -bool NO "$plist"   # reinstalling the same/older version still copies
    plutil -replace "$i.BundleOverwriteAction" -string upgrade "$plist"
    i=$((i + 1))
  done
  local args=(--root "$payload" --component-plist "$plist" --install-location "$loc" --identifier "$id"
              --version "$version" --ownership recommended)
  [[ -n $scripts ]] && args+=(--scripts "$scripts")
  pkgbuild "${args[@]}" "$stage/pkgs/$name.pkg"
}
component app "$stage/app" /Applications "$APP_PKG_ID"
component driver "$stage/driver" /Library/Audio/Plug-Ins/HAL "$DRIVER_PKG_ID" "$stage/scripts/driver"

# ---- 6. installer texts ---------------------------------------------------------------------------------------------
cat > "$stage/res/welcome.txt" <<EOF
EMBERLINE Bridge $version

This installs two things:

  1. EMBERLINE Bridge (the app)
     -> /Applications/EMBERLINE Bridge.app
     Receives the SP-16's network audio (VBAN / AES67 from EMBER16, SPante from DriftOS).

  2. The EMBERLINE audio device
     -> /Library/Audio/Plug-Ins/HAL/Emberline.driver
     A 48 kHz CoreAudio device named "EMBERLINE" with 40 inputs: the Bridge plays into it and your DAW
     records from it (inputs 1-2 master, track n on inputs 2n+1 and 2n+2, 35-40 FX return / phones / input).

You need an administrator password. At the end the Mac's audio system restarts, so sound stops for a
moment. Then open EMBERLINE Bridge: it picks EMBERLINE as its output. Set your DAW to 48 kHz and choose
EMBERLINE as its input device.
EOF
cat > "$stage/res/readme.txt" <<EOF
Opening this installer
  The installer is not signed by Apple, so macOS stops it the first time:
  - macOS 14 and earlier: right-click (Control-click) the .pkg, choose Open, then Open again.
  - macOS 15 and later: double-click it, click Done, then open System Settings > Privacy & Security,
    scroll down to the message about the installer and click Open Anyway (then your password).

Uninstalling
  Double-click "uninstall-emberline.command" (it comes with the installer; same Gatekeeper steps as above)
  and type your administrator password in the Terminal window. It removes the app, the EMBERLINE device and
  the installer receipts, then restarts the audio system.
  By hand, in Terminal:
    sudo rm -rf "/Applications/EMBERLINE Bridge.app" /Library/Audio/Plug-Ins/HAL/Emberline.driver
    sudo pkgutil --forget $APP_PKG_ID; sudo pkgutil --forget $DRIVER_PKG_ID
    sudo killall coreaudiod

EMBERLINE can be installed next to DriftNet's SP-16 device; they do not replace each other.
Source and licence (GNU AGPL v3): https://github.com/spember16/ember16-bridge
EOF
cp LICENSE "$stage/res/license.txt"

# ---- 7. product archive ---------------------------------------------------------------------------------------------
cat > "$stage/Distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
    <title>EMBERLINE Bridge $version</title>
    <welcome file="welcome.txt" mime-type="text/plain"/>
    <readme file="readme.txt" mime-type="text/plain"/>
    <license file="license.txt" mime-type="text/plain"/>
    <options customize="never" require-scripts="false" rootVolumeOnly="true" hostArchitectures="arm64,x86_64"/>
    <domains enable_localSystem="true" enable_currentUserHome="false" enable_anywhere="false"/>
    <volume-check>
        <allowed-os-versions><os-version min="11.0"/></allowed-os-versions>
    </volume-check>
    <choices-outline>
        <line choice="default">
            <line choice="$APP_PKG_ID"/>
            <line choice="$DRIVER_PKG_ID"/>
        </line>
    </choices-outline>
    <choice id="default"/>
    <choice id="$APP_PKG_ID" visible="false" title="EMBERLINE Bridge">
        <pkg-ref id="$APP_PKG_ID"/>
    </choice>
    <choice id="$DRIVER_PKG_ID" visible="false" title="EMBERLINE audio device">
        <pkg-ref id="$DRIVER_PKG_ID"/>
    </choice>
    <pkg-ref id="$APP_PKG_ID" version="$version" onConclusion="none">app.pkg</pkg-ref>
    <pkg-ref id="$DRIVER_PKG_ID" version="$version" onConclusion="none">driver.pkg</pkg-ref>
</installer-gui-script>
EOF
xmllint --noout "$stage/Distribution.xml"

mkdir -p dist
out="dist/EMBERLINE-Bridge-$version.pkg"
rm -f "$out"
productbuild --distribution "$stage/Distribution.xml" --resources "$stage/res" --package-path "$stage/pkgs" \
  --version "$version" "$stage/unsigned.pkg"
if [[ -n ${INSTALLER_IDENTITY:-} ]]; then
  productsign --timestamp --sign "$INSTALLER_IDENTITY" "$stage/unsigned.pkg" "$out"
  pkgutil --check-signature "$out"
else
  mv "$stage/unsigned.pkg" "$out"
fi
cp mac/uninstall-emberline.command dist/
chmod 755 dist/uninstall-emberline.command
echo "Built $root/$out ($(du -h "$out" | cut -f1)) + dist/uninstall-emberline.command"
