#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
app="$BUILD_DIR/PadAudio.app"
mkdir -p "$app/Contents/MacOS"
cp "$here/Info.plist" "$app/Contents/Info.plist"
xcrun --sdk macosx clang -target "$TARGET" -isysroot "$SDK_PATH" \
    -fobjc-arc -O2 -Wall -Wno-deprecated-declarations \
    -I "$here" \
    "$here/main.m" \
    -framework Cocoa -framework CoreAudio -framework AudioToolbox -framework Foundation -lm \
    -o "$app/Contents/MacOS/PadAudio"
chmod 0755 "$app/Contents/MacOS/PadAudio"
echo "== PadAudio $(wc -c < "$app/Contents/MacOS/PadAudio" | tr -d ' ') bytes"
