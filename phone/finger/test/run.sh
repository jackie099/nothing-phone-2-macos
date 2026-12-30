#!/bin/bash
# The host test: about 20 s, on the Mac, without the phone. The secure program is unpacked into a temporary folder and deleted again; it is
# Nothing's and must not be copied into the project.
set -euo pipefail
cd "$(dirname "$0")/.."; root=$(cd ../../.. && pwd)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
mkdir "$work/firmware" "$work/run"
tar xJf "$root/pmos/pmaports/main/pong-fpd/goodixfp64-b4.1.tar.xz" -C "$work/firmware"
xcrun clang -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -mmacosx-version-min=26.0 -Wall -Wextra -Werror -include test/fake_tee.h \
    pong-finger.c pong_goodix_bridge.c goodix.c goodix_files.c pong_finger_screen.c test/fake_tee.c -o "$work/pong-finger"
export ASAN_OPTIONS=handle_segv=0:handle_sigbus=0:handle_abort=0
python3 -I test/check.py "$work/pong-finger" "$work/firmware" "$work/run"
echo PASS
