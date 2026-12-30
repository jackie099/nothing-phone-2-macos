#!/bin/bash
# The sensor program (phone/sensors) against a stand-in for the sensor DSP, and the fingerprint
# programs (phone/finger) against one for the secure world. About 40 s.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd); out=$(mktemp -d "${TMPDIR:-/tmp}/pong-sensors.XXXXXX"); trap 'rm -rf "$out"' EXIT; bad=0
one() { local name=$1; shift; if "$@" >"$out/log" 2>&1; then echo "ok      $name"; else echo "FAILED  $name"; tail -40 "$out/log"; bad=1; fi; }
one 'start script' sh -n "$here/../../phone/sensors/pong-sensors"
one 'builds' bash "$here/../../phone/sensors/build.sh" "$out/pong-sensord"
one 'orientation builds' clang -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror "$here/orient_test.c" -o "$out/orient"
one 'orientation' "$out/orient"
one 'sensor DSP' env SENSORD="$out/pong-sensord" perl -e 'alarm 200; exec @ARGV' python3 -I "$here/fakedsp.py"
one 'fingerprint programs build' bash "$here/../../phone/finger/build.sh" "$out/finger"
one 'fingerprint sensor' bash "$here/../../phone/finger/test/run.sh"
exit $bad
