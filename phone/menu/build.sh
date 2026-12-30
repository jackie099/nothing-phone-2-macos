#!/bin/bash
# build.sh [OUT]: PongMenu.app and its archive (default ../../out/menu), with the Mac's own Swift, signed ad hoc.
# The app goes to /Applications, org.unixnu.pongmenu.plist to /Library/LaunchAgents. Torch and rotation lock need an image from 2026-12-31 on.
set -euo pipefail
umask 022
export COPYFILE_DISABLE=1
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/../../out/menu}
mkdir -p "$out"; cd "$out"
b=PongMenu.app; d=$b/Contents
rm -rf "$b" "$b.tar.gz"
mkdir -p "$d/MacOS" "$d/Resources"
plutil -lint "$here/Info.plist" "$here/org.unixnu.pongmenu.plist"
cp "$here/Info.plist" "$d/"; cp "$here/../speaker/LICENSE" "$d/Resources/"
xcrun swiftc -target arm64-apple-macos26.0 -swift-version 6 -warnings-as-errors -O -parse-as-library "$here/PongMenu.swift" -o "$d/MacOS/PongMenu"
strip -x "$d/MacOS/PongMenu"
codesign --force --timestamp=none -s - "$b"
codesign --verify --strict "$b"
tar --no-xattrs --no-mac-metadata -czf "$b.tar.gz" "$b"
shasum -a 256 "$b.tar.gz" "$d/MacOS/PongMenu"
