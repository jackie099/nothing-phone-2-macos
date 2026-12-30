#!/bin/bash
# build.sh FOLDER [compiler flags]: the test as FOLDER/test. A driver file that lies in FOLDER is taken instead of the one in image/.
set -e
here=$(cd "$(dirname "$0")" && pwd); gpu=$(cd "$here/../../../image/package/Gpu" && pwd); t=$1; shift
pick() { if [[ -e $t/$1 ]]; then echo "$t/$1"; else echo "$gpu/$1"; fi; }
python3 -IB "$here/cut.py" "$(pick PongAdrenoCp.cpp)" "$(pick PongAdrenoPlatform.cpp)" "$t"
own=(-I "$t" -I "$here/inc" -I "$gpu" -I "$gpu/AdrenoFirmware" -I "$gpu/ArmSmmu4K" -I "$gpu/Native")
native=(-I "$here/../imports/inc" -I "$t" -I "$here/../imports" -I "$gpu/Native" -I "$gpu/ArmSmmu4K")
objects=()
c() { objects+=("$t/$1.o"); clang "${@:3}" -c "$2" -o "$t/$1.o"; }
for f in Gmu Hfi Power Clocks Smmu; do c $f "$(pick PongAdreno$f.c)" -std=c11 "$@" "${own[@]}"; done
for f in "$gpu/AdrenoFirmware/AdrenoFirmware.c" "$gpu"/ArmSmmu4K/*.c "$here/firmware.c"; do c "$(basename "$f" .c)" "$f" -std=c11 "$@" "${own[@]}"; done
for f in SmmuContext SmmuMemory; do c Native$f "$(pick Native/NativeAdreno$f.cpp)" -std=c++17 "$@" "${native[@]}"; done
c bank "$here/bank.cpp" -std=c++17 "$@" -Wno-unused-function "${native[@]}"
clang++ -std=c++17 "$@" -Wno-unused-function -Wno-missing-field-initializers "${own[@]}" "$here/park.cpp" "${objects[@]}" -o "$t/test"
