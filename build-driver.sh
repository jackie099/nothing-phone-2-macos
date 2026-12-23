#!/bin/bash
# build-driver.sh [TREE] [OUT]: the Metal driver for the phone from TREE (default: driver/ here) into OUT (default: out/driver). About 80 s, ends with PASS.
# Compilers, the built Mesa and the prebuilt shaders (cache-all15) are in ../notes/v2tune: they are large, or private, and not part of this repository.
# To use the result in the next image: put its path, seen from the folder above this one, into driver.path.
set -euo pipefail
cd "$(dirname "$0")"
tree=$(cd "${1:-driver}" && pwd); mkdir -p "${2:-out/driver}"; out=$(cd "${2:-out/driver}" && pwd)
cd ../notes/v2tune
exec nice -n 10 bash ../gpusleep/rec/build.sh "$tree" "$out"
