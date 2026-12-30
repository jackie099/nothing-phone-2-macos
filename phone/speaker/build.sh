#!/bin/bash
# build.sh [OUT]: PongSpeaker.driver and its archive (default ../../out/speaker), with the Mac's own clang, signed ad hoc.
# Goes to /Library/Audio/Plug-Ins/HAL on the phone; works with every image; left, right and the short way need one from 2026-12-31 on.
set -euo pipefail
umask 022
export COPYFILE_DISABLE=1
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/../../out/speaker}
mkdir -p "$out"; cd "$out"
b=PongSpeaker.driver; d=$b/Contents
rm -rf "$b" "$b.tar.gz"
mkdir -p "$d/MacOS" "$d/Resources"
plutil -lint "$here/Info.plist"
cp "$here/Info.plist" "$d/"; cp "$here/LICENSE" "$d/Resources/"
xcrun clang -target arm64e-apple-macos27.0 -arch arm64 -arch arm64e -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror -fvisibility=hidden -O2 -bundle \
  -I"$here/../../image/package/Adsp" "$here/driver.c" -framework CoreAudio -framework CoreFoundation -framework IOKit -o "$d/MacOS/PongSpeaker"
chmod 755 "$b" "$d" "$d/MacOS" "$d/Resources" "$d/MacOS/PongSpeaker"
chmod 644 "$d/Info.plist" "$d/Resources/LICENSE"
codesign --force --timestamp=none -s - "$b"
codesign --verify -vvv --strict --all-architectures "$b"
xcrun lipo -archs "$d/MacOS/PongSpeaker"
xcrun nm -arch arm64e -gU "$d/MacOS/PongSpeaker"
tar --no-xattrs --no-mac-metadata -czf "$b.tar.gz" "$b"
shasum -a 256 "$b.tar.gz" "$d/MacOS/PongSpeaker"
