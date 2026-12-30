#!/bin/bash
# run.sh [sleep|park|mistakes|governor|clients|restart|alarm|imports|tables ...]: host tests of the GPU's kernel part, on the Mac (arm64). They compile the files of
# image/ as they are against small models of the hardware. No phone. Everything without a name, about a minute.
#   sleep      the GMU's start with and without the IFPC message, and who may touch the GPU's core while it may be off (PongGpuIfpc.h)
#   park       the GPU without power and back (PongGpuPark.inc), with each step failing and each register refused; a touch without power ends it
#   mistakes   breaks PongGpuIfpc.h and the park on purpose, 12 and 18 times; `sleep` and `park` have to notice each
#   governor   the clock: tables, votes, both rules, faults, limits
#   clients    who may use the GPU beside WindowServer, and what a hang of one does to the others
#   restart    the GPU's restart after a hang and the picture of it for kern.pong_gpu_hang
#   alarm      the GPU's own hang detector brings that restart, and other errors still stop the GPU
#   imports    pages of an app that the GPU uses uncached are cleaned once
#   tables     an address in the upper half finds an empty page table, not physical address 0
# V=1: with the whole output.
set -uo pipefail
renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); gpu=$(cd "$here/../../image/package/Gpu" && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-gpu.XXXXXX"); trap 'rm -rf "$work"' EXIT
strict=(-O1 -g -Wall -Wextra -Werror -Wno-unused-parameter -fno-sanitize-recover=all)
number=0; names=()
check() {  # name, command: next to at most three others
  names[number]=$1; shift
  while (( $(jobs -rp | wc -l) >= 4 )); do sleep .1; done
  { "$@" >"$work/log.$number" 2>&1; echo $? >"$work/end.$number"; } &
  number=$((number+1))
}

start() {
  clang -std=c11 "${strict[@]}" -fsanitize=address,undefined -I "$gpu" -I "$gpu/AdrenoFirmware" "$here/sleep/start.c" \
    "$gpu"/PongAdreno{Gmu,Hfi,Power}.c "$gpu/AdrenoFirmware/AdrenoFirmware.c" -o "$work/start" && "$work/start"
}
owner() {  # sanitizer
  clang++ -std=c++17 "${strict[@]}" -fsanitize=$1 -I "$gpu" "$here/sleep/ifpc.cpp" -o "$work/ifpc-$1" && "$work/ifpc-$1" 3000
}
park() {
  local t=$work/park; mkdir "$t"
  bash "$here/park/build.sh" "$t" "${strict[@]}" -fsanitize=address,undefined && "$t/test"
}
governor() {
  local f t=$work/governor; mkdir "$t"
  sed -n '/^extern "C" unsigned pong_gpu_hfi_index/,$p' "$gpu/PongAdrenoPlatform.cpp" >"$t/export.inc"
  sed -n '/^#include "PongGpuFreq.h"/,$p' "$gpu/GpuControl.c" >"$t/sysctl.inc"
  for f in "$gpu"/PongAdreno{Gmu,Hfi,Power}.c "$gpu/AdrenoFirmware/AdrenoFirmware.c"; do
    clang -std=c11 "${strict[@]}" -fsanitize=address,undefined -I "$gpu" -I "$gpu/AdrenoFirmware" -c "$f" -o "$t/$(basename "$f" .c).o" || return 1
  done
  clang++ -std=c++17 "${strict[@]}" -Wno-unused-function -fsanitize=address,undefined -I "$t" -I "$gpu" -I "$gpu/AdrenoFirmware" \
    "$here/governor/scale.cpp" "$t"/*.o -o "$t/test" && "$t/test"
}
clients() {  # sanitizer
  local t=$work/clients-$1; mkdir "$t"
  python3 -IB "$here/clients/cut.py" "$gpu/Native/NativeAdrenoPublish.cpp" >"$t/cut.inc" &&
    clang++ -std=c++17 "${strict[@]}" -fsanitize=$1 -I "$t" "$here/clients/test.cpp" -o "$t/test" && "$t/test"
}
restart() {
  clang++ -std=c++17 "${strict[@]}" -Wno-missing-field-initializers -fsanitize=address,undefined -I "$here/restart" -I "$gpu" -I "$gpu/Native" -I "$gpu/AdrenoPM4" \
    "$here/restart/recovery.cpp" "$gpu"/Native/NativeAdreno{Ring,CpInit,Preempt}.cpp -x c++ "$gpu/AdrenoPM4/AdrenoPM4.c" -o "$work/restart" && "$work/restart"
}
alarm() {
  local t=$work/alarm; mkdir "$t"
  python3 -IB "$here/alarm/cut.py" "$gpu/PongAdrenoCp.cpp" "$gpu/Native/NativeAdrenoPublish.cpp" "$t" &&
    clang++ -std=c++17 "${strict[@]}" -Wno-missing-field-initializers -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-function -fsanitize=address,undefined \
      -I "$t" -I "$here/restart" -I "$gpu/Native" "$here/alarm/test.cpp" "$gpu/Native/NativeAdrenoIrq.cpp" -o "$t/test" && "$t/test"
}
imports() {
  local t=$work/imports f=(-std=c++17 "${strict[@]}" -Wno-unused-function -Wno-unused-const-variable -fsanitize=address,undefined)
  mkdir "$t"; f+=(-I "$here/imports/inc" -I "$t" -I "$here/imports" -I "$gpu/Native")
  python3 -IB "$here/imports/walk.py" "$gpu/Native/NativeAdrenoCpu.cpp" >"$t/walk.inc" &&
    clang++ "${f[@]}" "$here"/imports/{import,HostKernelHooks}.cpp "$gpu/Native/NativeAdrenoMemory.cpp" -o "$t/test" && "$t/test" || return 1
  # The same with a driver that forgets to clean: the model has to see it.
  sed 's/status=cleanUncachedImport(spans,count,bytes);/status=kIOReturnSuccess;/;s/status=cleanUncachedImport(spans_,span_count_,bytes);/status=kIOReturnSuccess;/' \
    "$gpu/Native/NativeAdrenoMemory.cpp" >"$t/Broken.cpp"
  [[ $(diff "$gpu/Native/NativeAdrenoMemory.cpp" "$t/Broken.cpp" | grep -c '^>') == 2 ]] || { echo 'the import has no clean to leave out'; return 1; }
  clang++ "${f[@]}" "$here"/imports/{import,HostKernelHooks}.cpp "$t/Broken.cpp" -o "$t/broken" || return 1
  if "$t/broken" >/dev/null 2>&1; then echo 'MISSED: a driver that does not clean'; return 1; fi
  echo 'PASS imports: a driver that does not clean is noticed'
}

tables() {
  clang -std=c11 "${strict[@]}" -fsanitize=address,undefined -I "$gpu" "$here/tables/context.c" "$gpu/ArmSmmu4K/ArmSmmu4KContext.c" -o "$work/tables" && "$work/tables"
}

for part in ${@:-sleep park governor clients restart alarm imports tables mistakes}; do
  case $part in
    sleep) check 'sleep, start of the GMU' start; for s in address,undefined thread; do check "sleep, owner of the core ($s)" owner $s; done;;
    mistakes) wait; check 'mistakes in the owner of the core' python3 -IB "$here/sleep/mutants.py" "$gpu/PongGpuIfpc.h" "$work"; wait  # three at a time by itself
      check 'mistakes in the park' python3 -IB "$here/park/mutants.py" "$gpu" "$work"; wait;;
    clients) for s in address,undefined thread; do check "clients ($s)" clients $s; done;;
    park|governor|restart|alarm|imports|tables) check $part $part;;
    *) echo "unknown: $part"; exit 2;;
  esac
done
wait; bad=0
for ((n=0;n<number;n++)); do
  if [[ $(cat "$work/end.$n") == 0 ]]; then echo "ok      ${names[n]}"; [[ -z ${V:-} ]] || cat "$work/log.$n"
  else echo "FAILED  ${names[n]}"; tail -25 "$work/log.$n"; bad=1; fi
done
exit $bad
