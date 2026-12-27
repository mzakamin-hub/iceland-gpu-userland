#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
xcrun --sdk macosx clang -target "$TARGET" -isysroot "$SDK_PATH"     -fobjc-arc -O2 -Wall -Wno-deprecated-declarations     -I "$here"     "$here/baldur-osk.m"     -framework Cocoa -framework ApplicationServices -framework CoreGraphics     -framework CoreServices -framework IOKit -framework QuartzCore     -framework OpenDirectory -framework Security -framework AudioToolbox     -o "$BUILD_DIR/baldur-osk"
chmod 0755 "$BUILD_DIR/baldur-osk"
echo "== baldur-osk $(wc -c < "$BUILD_DIR/baldur-osk" | tr -d ' ') bytes"
