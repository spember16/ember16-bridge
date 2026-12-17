# Mac installer

`mac/make_pkg.sh` builds `dist/EMBERLINE-Bridge-<version>.pkg`, a one-click installer for:

| Component (package id) | Installs to |
|---|---|
| EMBERLINE Bridge app (`com.ember16.bridge.pkg.app`) | `/Applications/EMBERLINE Bridge.app` |
| EMBERLINE CoreAudio device (`com.ember16.bridge.pkg.driver`) | `/Library/Audio/Plug-Ins/HAL/Emberline.driver` |

The version is the `project(... VERSION x.y.z)` in `CMakeLists.txt`. Both bundles must be universal (arm64 + x86_64,
macOS 11+); the script stops otherwise. The driver component does what `mac/driver/install.sh` does: removes the old
`Emberline.driver` first (preinstall), then sets root:wheel ownership, read-only for others, and restarts `coreaudiod`
(postinstall). The app is not relocatable: it always goes to /Applications, even when another copy of the app exists
elsewhere on the Mac. `dist/uninstall-emberline.command` is copied next to the pkg.

```
mac/make_pkg.sh                     # builds the app (build/pkg-app, universal) + driver (mac/driver/build.sh), then the pkg
APP="<path>/EMBERLINE Bridge.app" DRIVER=<path>/Emberline.driver mac/make_pkg.sh   # use bundles you already built
JUCE_DIR=<path> mac/make_pkg.sh     # JUCE source, default ~/code/juce-9
```

Check without installing:

```
pkgutil --payload-files dist/EMBERLINE-Bridge-<version>.pkg
pkgutil --expand dist/EMBERLINE-Bridge-<version>.pkg /tmp/x && cat /tmp/x/Distribution && lsbom -p MUGsf /tmp/x/driver.pkg/Bom
```

The `._name` entries in those listings are the empty `com.apple.provenance` xattr that macOS 13+ puts on every file.
Installer turns them back into xattrs, so no `._` files are installed.

## Signing (off by default)

The pkg is unsigned and the bundles inside are signed ad hoc. When the computer running the installer is not the one
that built it, Gatekeeper blocks the pkg the first time it opens:

- macOS 14 and earlier: right-click (Control-click) the pkg > Open > Open.
- macOS 15 and later: double-click > Done, then System Settings > Privacy & Security > **Open Anyway**.

`uninstall-emberline.command` gets the same treatment when it was downloaded. To sign with a Developer ID, set both
variables (the two identities are different certificates), then notarize:

```
CODESIGN_IDENTITY="Developer ID Application: <name> (<team>)" \
INSTALLER_IDENTITY="Developer ID Installer: <name> (<team>)" mac/make_pkg.sh
xcrun notarytool submit dist/EMBERLINE-Bridge-<version>.pkg --keychain-profile <profile> --wait
xcrun stapler staple dist/EMBERLINE-Bridge-<version>.pkg
```

## Uninstall

Double-click `uninstall-emberline.command`. It asks for confirmation and the administrator password (sudo, in
Terminal), quits the app, then removes the app and the driver, each only if its bundle id is ours. It also forgets both
package receipts and restarts `coreaudiod`.
