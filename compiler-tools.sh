#!/bin/bash
# compiler-tools.sh [TREE]: builds .work/cc1 (compiles one shader of a library on the Mac and prints its machine code) with the compiler of TREE
# (default: driver/). Only changed sources are compiled again, 5-20 s. Then: `./shader.sh FILE.metal FUNCTION`.
# TESTS=1: also builds and runs the compiler's unit tests (test_air_v6_unit.cpp), which the tree's own runners skip without sample libraries.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd); tree=$(cd "${1:-$here/driver}" && pwd); air=$tree/cpp/air-to-nir; o=$here/.work/cc1obj; mkdir -p "$o"
cd "$here/../notes/v2tune"; source env.sh; host=$W/build/mesa-hostnet
libs=(); while read -r l; do libs+=("$host/$l"); done < <(sed -n "/^MESA_COMPILER_ARCHIVES = (/,/^)/s|.*'\(src/.*\.a\)'.*|\1|p" scripts/build-native-metal-plugin.py)
inc=(-I"$tree/schema/include" -I"$air/include" -I"$air/src" -isystem "$W/mesa/include")
for r in "$W/mesa" "$host"; do for p in '' /compiler /compiler/nir /freedreno /freedreno/common /freedreno/ir3 /freedreno/isa; do inc+=(-isystem "$r/src$p"); done; done
flags=(-std=c++20 -O1 -w -DNDEBUG -DHAVE_FUNC_ATTRIBUTE_PACKED=1 -DNM_AIR_HAS_MESA=1 -DUTIL_ARCH_LITTLE_ENDIAN=1 -DUTIL_ARCH_BIG_ENDIAN=0 -DHAVE_PTHREAD=1 -DHAVE_TIMESPEC_GET=1 -DHAVE_STRUCT_TIMESPEC=1 -DHAVE_ZLIB=1)
for f in "$air"/src/*.cpp; do n=$(basename "$f"); s=$(cat "$f" "$air"/src/*.inc "$air"/include/air_to_nir/* "$tree"/schema/include/native_metal/* | shasum | cut -c1-40)
  [ "$(cat "$o/$n.sum" 2>/dev/null)" = "$s" ] || { (nice -n 5 clang++ "${flags[@]}" "${inc[@]}" -c "$f" -o "$o/$n.o" && echo "$s" > "$o/$n.sum") & }; done; wait
clang++ "${flags[@]}" "${inc[@]}" work/cc1.cpp "$o"/*.o "${libs[@]}" -lz -L/opt/homebrew/lib -lzstd -o "$here/.work/cc1" && echo "$here/.work/cc1"
[ -z "${TESTS:-}" ] || { clang++ "${flags[@]}" "${inc[@]}" "$air/tests/test_air_v6_unit.cpp" "$o"/*.o "${libs[@]}" -lz -L/opt/homebrew/lib -lzstd -o "$here/.work/unit" && "$here/.work/unit"; }
