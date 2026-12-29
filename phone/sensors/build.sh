#!/bin/bash
# build.sh /ABSOLUTE/OUT: the sensor program, ad-hoc signed. On the phone: /private/var/root/.pong-sensors/bin/, with pong-sensors.
set -euo pipefail
out=${1:?where to}; cd "$(dirname "$0")"
xcrun clang -arch arm64 -mmacosx-version-min=13.0 -std=gnu11 -Os -Wall -Wextra -Wno-unused-parameter -Werror main.c rpc.c files.c ssc.c -o "$out"
codesign --force --sign - --timestamp=none --identifier org.unixnu.pong-sensord "$out"
codesign --verify --strict "$out"
