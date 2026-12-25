#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app="$BUILD_DIR/OPDTune.app"
mkdir -p "$app/Contents/MacOS"
cp "$here/Info.plist" "$app/Contents/Info.plist"

xcrun --sdk macosx clang -target "$TARGET" -isysroot "$SDK_PATH"     -std=c11 -O2 -Wall -Wextra -Werror     -c "$here/dsp_engine.c" -o "$BUILD_DIR/dsp_engine.o"

xcrun --sdk macosx swiftc -target "$TARGET" -sdk "$SDK_PATH" -O     -import-objc-header "$here/bridge.h"     "$here/main.swift" "$BUILD_DIR/dsp_engine.o"     -framework AppKit -framework AudioToolbox -framework CoreAudio     -framework CoreFoundation -framework Foundation     -o "$app/Contents/MacOS/OPDTune"
rm -f "$BUILD_DIR/dsp_engine.o"
chmod 0755 "$app/Contents/MacOS/OPDTune"
echo "== OPDTune $(wc -c < "$app/Contents/MacOS/OPDTune" | tr -d ' ') bytes"
