#!/bin/bash
# bake-shaders.sh [TREE]: compiles the desktop's shader libraries (../notes/astra-nmetal/inputs) and all shaders that apps asked for on the phone (requests/)
# with the compiler of TREE (default: driver/), for build-driver.sh.
# Needed when the compiler's tag ("+pongN" in air_to_nir_cabi.cpp) has changed: no shader of another tag is ever found again on the phone.
# Result: ../notes/v2tune/cache-pongN. Requests and results come from Apple's shaders: they stay on this Mac. N=6 processes, about 2 minutes.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); tree=$(cd "${1:-$here/driver}" && pwd); umask 077
air=$tree/cpp/air-to-nir; tag=$(grep -oE '\+pong[0-9]+' "$air/src/air_to_nir_cabi.cpp" | sort -u); [[ $tag =~ ^\+pong[0-9]+$ ]] || { echo "no single tag: $tag"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-bake.XXXXXX"); trap 'rm -rf "$work"' EXIT
cd "$here/../notes/v2tune"; source env.sh; out=$W/cache-${tag#+}; [[ ! -e $out ]] || { echo "$out is there already"; exit 1; }
host=$W/build/mesa-hostnet; mkdir "$work/o" "$work/cache"
libs=(); while read -r l; do libs+=("$host/$l"); done < <(sed -n "/^MESA_COMPILER_ARCHIVES = (/,/^)/s|.*'\(src/.*\.a\)'.*|\1|p" scripts/build-native-metal-plugin.py)
inc=(-I"$tree/schema/include" -I"$air/include" -I"$air/src" -isystem "$W/mesa/include")
for r in "$W/mesa" "$host"; do for p in '' /compiler /compiler/nir /freedreno /freedreno/common /freedreno/ir3 /freedreno/isa; do inc+=(-isystem "$r/src$p"); done; done
flags=(-std=c++20 -O2 -w -DNDEBUG -DHAVE_FUNC_ATTRIBUTE_PACKED=1 -DNM_AIR_HAS_MESA=1 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE_PTHREAD=1 -DHAVE_TIMESPEC_GET=1 -DHAVE_STRUCT_TIMESPEC=1)
n=${N:-6}
printf '%s\0' "$air"/src/*.cpp | xargs -0 -P "$n" -I{} sh -c 'f=$1; o=$2; shift 2; exec nice -n 15 clang++ "$@" -c "$f" -o "$o/$(basename "$f").o"' sh {} "$work/o" "${flags[@]}" "${inc[@]}"
nice -n 15 clang++ "${flags[@]}" "${inc[@]}" "$air/tools/nm_air_precompile.cpp" "$work"/o/*.o "${libs[@]}" -lz -L/opt/homebrew/lib -lzstd -o "$work/precompile" &
nice -n 15 clang++ "${flags[@]}" "${inc[@]}" work/rebake.cpp "$work"/o/*.o "${libs[@]}" -lz -L/opt/homebrew/lib -lzstd -o "$work/rebake"; wait $!
ls requests/*.nmreq > "$work/list"; export BOTH=1 NM_AIR_TUNE_BUDGET_MS=0
for ((i=0; i<n; i++)); do nice -n 15 "$work/rebake" "$work/cache" $i $n < "$work/list" > "$work/$i.log" 2> "$work/$i.err" & done; wait
for ((i=0; i<n; i++)); do tail -1 "$work/$i.err" | grep -q bad || { echo "part $i died: $(tail -1 "$work/$i.err")"; exit 1; }; done
desktop=$(find "$work/cache" -name '*.nmir3' | wc -l | tr -d ' ')
printf '%s\0' ../astra-nmetal/inputs/*.metallib | NATIVE_METAL_SINGLE_SAMPLE=0 xargs -0 -P "$n" -I{} sh -c 'nice -n 15 "$2/precompile" "$1" --fs-desc-set-1 --chip 0x07030002 --cache-dir "$2/cache" > "$2/lib.$(basename "$1").log" 2>&1 || true' sh {} "$work"
ok=$(cat "$work"/?.log | grep -c '^ok'); bad=$(cat "$work"/?.log | grep -cE '^(FAILED|BAD)' || true); entries=$(find "$work/cache" -name '*.nmir3' | wc -l | tr -d ' ')
cat "$work"/?.log | grep -E '^(FAILED|BAD)' | sort | uniq -c | sort -rn | head -12 || true
(( ok > 1000 && bad <= 12 && entries > 1400 )) || { echo "FAILED: ok $ok, failed $bad, entries $entries"; exit 1; }
mv "$work/cache" "$out"; echo "PASS $tag: requests ok $ok, failed $bad; entries $entries, $((entries-desktop)) of them only from the desktop's libraries; in $out"
