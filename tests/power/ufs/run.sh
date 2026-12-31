#!/bin/bash
# ufs/run.sh [REQUESTS] [SEEDS]: the storage code of image/package/Ufs against a model of the controller, the CPU cache and the flash.
# The defaults end in about a minute. ALL=1: also every fault at every place of a query (long).
set -eu
renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); kit=$here/../../../image/package/Ufs; n=${1:-3000} seeds=${2:-2}; CXX=${CXX:-clang++}
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-ufs.XXXXXX"); trap 'rm -rf "$work"' EXIT
f="-std=gnu++2b -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-unused-variable -Wno-c99-designator -Wno-format -pthread"
$CXX $f -I "$kit" -O2 -fsanitize=address,undefined -fno-sanitize-recover=all "$here/fuzz.cpp" -o "$work/fuzz" &
$CXX $f -I "$kit" -O2 "$here/fuzz.cpp" -o "$work/fast" &
$CXX $f -I "$kit" -O1 -fsanitize=thread "$here/fuzz.cpp" -o "$work/threads" &
$CXX $f -I "$kit" -O1 -fsanitize=address,undefined -fno-sanitize-recover=all "$here/name.cpp" -o "$work/name" &
for job in $(jobs -p); do wait "$job"; done
"$work/name"
{ echo gate; echo rest; echo query; for s in $(seq 1 "$seeds"); do echo "run $n $s"; done; } | xargs -P 4 -L 1 "$work/fast"
seq 1 "$seeds" | xargs -P 4 -I @ "$work/fuzz" run "$n" @
"$work/threads" turn
"$work/fast" turn
"$work/threads" threads 10
[ -z "${ALL:-}" ] || seq 0 127 | xargs -P 4 -I @ "$work/fuzz" query @ 128
echo "PASS storage: $seeds seeds of $n requests"
