#!/usr/bin/env bash
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
bundle="$BUILD_DIR/BaldurMetalGL.bundle"
mkdir -p "$bundle/Contents/MacOS"
cp "$here/Info.plist" "$bundle/Contents/Info.plist"

extra_fw=()
if [ -d "$SDK_PATH/System/Library/PrivateFrameworks/IOGPU.framework" ] || [ -f "$SDK_PATH/System/Library/PrivateFrameworks/IOGPU.framework/IOGPU.tbd" ]; then
    extra_fw+=(-F "$SDK_PATH/System/Library/PrivateFrameworks" -framework IOGPU)
else
    extra_fw+=(-Wl,-undefined,dynamic_lookup)
fi

xcrun --sdk macosx clang++ -target "$TARGET" -isysroot "$SDK_PATH"     -fobjc-arc -O2 -std=c++17 -Wall -Wextra -Werror     -Wno-deprecated-declarations -Wno-unused-parameter     -x objective-c++ -I "$here" -bundle -dead_strip     "$here/BaldurMetalGL.mm"     -framework Foundation -framework Metal -framework IOSurface     -framework IOKit -framework CoreFoundation     "${extra_fw[@]}"     -o "$bundle/Contents/MacOS/BaldurMetalGL"
chmod 0755 "$bundle/Contents/MacOS/BaldurMetalGL"
echo "== BaldurMetalGL $(wc -c < "$bundle/Contents/MacOS/BaldurMetalGL" | tr -d ' ') bytes"
