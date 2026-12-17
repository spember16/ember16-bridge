#!/bin/bash
# Build the EMBERLINE CoreAudio device (universal: Apple Silicon + Intel, macOS 11+) and test it in-process.
#   mac/driver/build.sh            -> build/Emberline.driver (ad hoc signed) + build/emberline-probe run
set -euo pipefail
cd "$(dirname "$0")/../.."
out=build/Emberline.driver
rm -rf "$out"; mkdir -p "$out/Contents/MacOS"
cp mac/driver/Info.plist "$out/Contents/"
plutil -lint "$out/Contents/Info.plist" >/dev/null
clang++ -std=c++20 -Wall -Wextra -Werror -Wno-unguarded-availability-new -arch arm64 -arch x86_64 -mmacosx-version-min=11.0 \
  -fvisibility=hidden -bundle -O3 mac/driver/Emberline.cpp -framework CoreAudio -framework CoreFoundation -o "$out/Contents/MacOS/Emberline"
codesign --force --sign - "$out"
codesign --verify --strict "$out"
clang++ -std=c++20 -Wall -Wextra -O2 mac/driver/Probe.cpp -framework CoreAudio -framework CoreFoundation -o build/emberline-probe
build/emberline-probe "$out"
lipo -info "$out/Contents/MacOS/Emberline"
