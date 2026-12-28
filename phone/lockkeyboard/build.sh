#!/bin/sh
# build.sh /ABSOLUTE/OUT: the program for the phone, signed ad hoc.
cd "$(dirname "$0")" && xcrun clang -arch arm64 -mmacosx-version-min=26.0 -Os -Wall -Wextra -Wno-unused-parameter -fblocks -framework CoreFoundation -framework IOKit -o "$1" pong-lockkeyboard.c && codesign -s - -f "$1"
