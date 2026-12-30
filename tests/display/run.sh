#!/bin/bash
# Host tests of the display, touch and USB sources: ./run.sh [PACKAGE]
# About a minute. FULL=1 takes two: six random runs instead of two, and each corrupted DMA readback in all three patterns, not one.
#   dpu/    the display controller's registers, clock, climb, LTPO and the two rasters, on a model of the hardware
#   cold/   the display side stored, switched off and built again (Sleep/PongDispCold.cpp), on a model of its power, clocks and PLLs
#   sim/    panel, power key, touch reports and display clock as threads on one simulated clock
#   touch/  SPI4, GPI DMA and the touch controller, register by register, with every access cut off once
#   ref/    UniXNU's driver and headers as they are before our patches
set -u
here=$(cd "$(dirname "$0")" && pwd)
PKG=$(cd "${1:-$here/../../image/package}" && pwd) || exit 1
W=$(mktemp -d "${TMPDIR:-/tmp}/pong-display.XXXXXX") || exit 1
trap 'rm -rf "$W"' EXIT
export here PKG W EARLY=1 ASAN_OPTIONS=detect_leaks=0

build() { # OUT STANDARD SOURCE... [-FLAG...]
    local out=$1 std=$2; shift 2
    xcrun clang++ -std=$std -I"$here/stub" -I"$PKG" -Wall -Wextra -Werror -Wno-unused-function -Wno-sign-compare \
        -Wno-unused-parameter -Wno-missing-field-initializers -O1 -g -fsanitize=address,undefined \
        -fno-sanitize-recover=all "$@" -o "$out"
}
job() { # NAME SECONDS COMMAND...
    local name=$1 limit=$2; shift 2
    if perl -e 'alarm shift; exec @ARGV' "$limit" "$@" >"$W/$name.log" 2>&1; then
        echo "ok   $name"
    else
        echo "FAIL $name"; tail -25 "$W/$name.log"; return 1
    fi
}
one() {
    local z d t
    case $1 in
    model) job model 60 python3 -IB "$here/dpu/model.py" "$PKG" "$here/ref/NativeLegacyDisplay.cpp" ;;
    swaps) d=$W/swaps; mkdir "$d"
        python3 -IB "$here/dpu/swaps.py" "$PKG" "$here/ref/NativeLegacyDisplay.cpp" "$d" &&
        build "$d/test" c++20 -I"$here/dpu" -I"$here/ref" "$d/swaps.cpp" && job swaps 60 "$d/test" ;;
    cold) d=$W/cold; mkdir "$d"
        for t in PongDispCold.cpp PongDispColdControl.c; do sed '/^#include /d' "$PKG/Sleep/$t" >"$d/${t%.*}.inc"; done
        build "$d/test" c++20 -I"$d" -I"$PKG/Sleep" -include "$PKG/Sleep/PongDispCold.h" "$here/cold/cold.cpp" && job cold 60 "$d/test" ;;
    touch) d=$W/touch; mkdir "$d"
        python3 -IB "$here/touch/gen.py" "$PKG" "$d" &&
        build "$d/test" c++17 -I"$PKG/Ufs" -I"$PKG/Usb" -I"$d" -I"$d/Touch" -I"$here/touch" "$here/touch/test-touch.cpp" ;;
    sim[12]) z=${1#sim}; d=$W/sim$z; mkdir "$d"
        (cd "$d" && python3 -IB "$here/dpu/gen.py" "$PKG") &&
        build "$d/test" c++20 -I"$d" -I"$here/dpu" -I"$here/ref" -I"$here/sim" -Dstage_TEST -DZOOM=$z "$here/sim/gate.cpp" "$here/sim/sim.cpp" ;;
    *-[12]) t=${1%-*}; z=${1#*-}; d=$W/$1; mkdir "$d"
        (cd "$d" && python3 -IB "$here/dpu/gen.py" "$PKG" && PKG=$PKG python3 -IB "$here/dpu/sysctls.py") &&
        build "$d/test" c++20 -I"$d" -I"$here/dpu" -I"$here/ref" -Dstage_TEST -DZOOM=$z \
            "$([ "$t" = sysctls ] && echo "$d" || echo "$here/dpu")/$t.cpp" &&
        job "$1" 60 "$d/test" ;;
    touch:*) job "touch-${1#*:}" 120 "$W/touch/test" "${1#*:}" ;;
    sim[12]:*) z=${1%%:*}; job "$z-$(echo "${1#*:}" | tr + -)" 120 "$W/$z/test" $(echo "${1#*:}" | tr + ' ') ;;
    esac || { echo "FAIL $1"; exit 255; } # 255: xargs starts nothing more
}
export -f build job one
all() { tr ' ' '\n' | nice -n 15 xargs -n1 -P4 bash -c 'one "$1"' _; }

# The two that others wait for come first, then the longest.
echo touch sim1 sim2 model swaps cold {test,climb,sysctls,plan,scale,clock,ltpo,hidpi,colour}-{1,2} | all || exit 1
if [ -n "${FULL-}" ]; then fuzz=$(echo sim1:fuzz,{1,2,3} sim2:fuzz,{4,5,6}); else fuzz="sim1:fuzz,1 sim2:fuzz,2"; fi
echo touch:{soft{0,1,2},cuts} sim{1,2}:{joined,keys} $fuzz touch:{input,dma,contexts,steps} \
    sim{1,2}:faults,{rollback,sleep,error,stuck,wake,cold} | sed 's/,/+/g' | all || exit 1
echo "ALL PASS"
