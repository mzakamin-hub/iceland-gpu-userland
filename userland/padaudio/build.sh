#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app="$BUILD_DIR/PadAudio.app"
mkdir -p "$app/Contents/MacOS"
cp "$here/Info.plist" "$app/Contents/Info.plist"
xcrun --sdk macosx clang -target "$TARGET" -isysroot "$SDK_PATH" -std=c11 -O2 -Wall -Wextra -Werror \
    -c "$here/padaudio_dsp.c" -o "$BUILD_DIR/padaudio_dsp.o"
xcrun --sdk macosx swiftc -target "$TARGET" -sdk "$SDK_PATH" -O -import-objc-header "$here/bridge.h" \
    "$here/main.swift" "$BUILD_DIR/padaudio_dsp.o" \
    -framework AppKit -framework AudioToolbox -framework CoreAudio -framework CoreFoundation -framework Foundation \
    -o "$app/Contents/MacOS/PadAudio"
rm -f "$BUILD_DIR/padaudio_dsp.o"
chmod 0755 "$app/Contents/MacOS/PadAudio"
echo "== PadAudio $(wc -c < "$app/Contents/MacOS/PadAudio" | tr -d ' ') bytes"
