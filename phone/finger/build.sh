#!/bin/bash
# build.sh /ABSOLUTE/OUT: pong-finger (the tool), pong-finger-screen (what the finger sees) and pong-touchid (UniXNU's Touch ID service on our
# bridge; not installed, see ../../docs/finger.md), ad-hoc signed.
set -euo pipefail
out=${1:?where to}; cd "$(dirname "$0")"; mkdir -p "$out"
flags=(-arch arm64 -mmacosx-version-min=26.0 -Os -Wall -Wextra -Werror)
bridge=(pong_goodix_bridge.c goodix.c goodix_files.c pong_finger_screen.c)
xcrun clang -std=gnu11 "${flags[@]}" pong-finger.c "${bridge[@]}" -o "$out/pong-finger" &
xcrun clang -fobjc-arc "${flags[@]}" -framework Cocoa -framework QuartzCore screen/pong-finger-screen.m -o "$out/pong-finger-screen" &
xcrun clang -fobjc-arc "${flags[@]}" -I. -Idaemon -Fdaemon/stubs -framework Foundation -framework IOKit -framework BiometricSupport \
    -framework BiometricKit -framework CoreGraphics -framework AppKit daemon/sheng_biometricd.m -x c -std=gnu11 "${bridge[@]}" -o "$out/pong-touchid" &
for job in $(jobs -p); do wait "$job"; done
for f in pong-finger pong-finger-screen pong-touchid; do
    codesign --force --sign - --timestamp=none --identifier "org.unixnu.$f" "$out/$f"
    codesign --verify --strict "$out/$f"
done
