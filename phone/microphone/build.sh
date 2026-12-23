#!/bin/bash
# build.sh [OUT]: PongMicrophone.driver and its archive (default ../../out/microphone), with the Mac's own clang, signed ad hoc.
# Goes to /Library/Audio/Plug-Ins/HAL on the phone; needs kern.pong_mic at 7 (../pong-desktop-up.sh).
set -euo pipefail
umask 022
export COPYFILE_DISABLE=1
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/../../out/microphone}
mkdir -p "$out"; cd "$out"
b=PongMicrophone.driver; d=$b/Contents
rm -rf "$b" "$b.tar.gz"
mkdir -p "$d/MacOS" "$d/Resources"
plutil -lint "$here/Info.plist"
cp "$here/Info.plist" "$d/"; cp "$here/LICENSE" "$d/Resources/"
xcrun clang -target arm64e-apple-macos27.0 -arch arm64 -arch arm64e -std=c11 -Wall -Wextra -Wno-unused-parameter -Werror -fvisibility=hidden -O2 -bundle \
  -I"$here/../../image/package/Adsp" "$here/driver.c" -framework CoreAudio -framework CoreFoundation -framework IOKit -o "$d/MacOS/PongMicrophone"
chmod 755 "$b" "$d" "$d/MacOS" "$d/Resources" "$d/MacOS/PongMicrophone"
chmod 644 "$d/Info.plist" "$d/Resources/LICENSE"
codesign --force --timestamp=none -s - "$b"
codesign --verify -vvv --strict --all-architectures "$b"
xcrun lipo -archs "$d/MacOS/PongMicrophone"
xcrun nm -arch arm64e -gU "$d/MacOS/PongMicrophone"
tar --no-xattrs --no-mac-metadata -czf "$b.tar.gz" "$b"
shasum -a 256 "$b.tar.gz" "$d/MacOS/PongMicrophone"
