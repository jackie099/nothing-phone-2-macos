#!/bin/bash
# build-driver.sh [TREE] [OUT]: the Metal driver for the phone from TREE (default: driver/ here) into OUT (default: out/driver). About 80 s, ends with PASS.
# Compilers, the built Mesa and the prebuilt shaders are in ../notes/v2tune: they are large, or private, and not part of this repository.
# The shaders must be those of the tree's compiler tag: bake-shaders.sh makes them.
# To use the result in the next image: put its path, seen from the folder above this one, into driver.path.
set -euo pipefail
cd "$(dirname "$0")"
tree=$(cd "${1:-driver}" && pwd); mkdir -p "${2:-out/driver}"; out=$(cd "${2:-out/driver}" && pwd)
tag=$(grep -oE '\+pong[0-9]+' "$tree/cpp/air-to-nir/src/air_to_nir_cabi.cpp" | sort -u)
cd ../notes/v2tune; source env.sh
shaders=cache-${tag#+}; [[ -d $shaders ]] || { echo "no prebuilt shaders for $tag: run bake-shaders.sh $tree first"; exit 1; }
nice -n 10 python3.14 -IB "$tree/cpp/air-to-nir/tools/pack_air_cache.py" --stage-dir "$shaders" --out build/air-cache.nmpack
exec nice -n 10 python3.14 -B scripts/build-native-metal-plugin.py --source "$tree" --target macos27 --mesa-src mesa --no-seed-cache --mesa-arm64e build/mesa-phonenet \
  --out "$out/NativeAdrenoMetalV2.bundle" --work "$out/work" --pagesize 16384
