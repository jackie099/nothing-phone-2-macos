#!/bin/bash
# run.sh [memvote|cpu|llcc|wake|keystore|ufs|wifi ...]: host tests of memory votes, CPU speed and temperature limit, system cache, system
# sleep, key store, storage and Wi-Fi/Bluetooth, on the Mac. They compile the files of image/ as they are against made-up hardware. No phone. Everything
# without a name takes two minutes, a part less than one. V=1: with the whole output.
# More for storage: ufs/run.sh REQUESTS SEEDS. SDK=1: also compiles the key store with the kernel headers of Xcode's SDK.
set -uo pipefail
renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); image=$(cd "$here/../../image" && pwd); gpu=$image/package/Gpu
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-power.XXXXXX"); trap 'rm -rf "$work"' EXIT; bad=0
check() {  # name, command
  local name=$1; shift
  if "$@" >"$work/log" 2>&1; then echo "ok      $name: $(tail -1 "$work/log" | cut -c1-150)"; [[ -z ${V:-} ]] || cat "$work/log"
  else echo "FAILED  $name"; tail -25 "$work/log"; bad=1; fi
}
host() {  # sanitizer, source, compiler options: build and run one C test against the kernel stand-ins in stub/
  local s=$1 t=$2; shift 2
  clang -std=gnu17 -O1 -g -Wall -Wextra -Werror -Wno-unknown-pragmas -fsanitize=$s -fno-sanitize-recover=all -I "$here/stub" "$@" -I "$gpu" \
    "$here/$t" -o "$work/t" && "$work/t"
}

memvote() {
  local s d
  for s in address undefined; do
    check "memvote, policy ($s)" host $s memvote/host.c
    for d in 0 1; do check "memvote, driver ($s, disk votes $d)" host $s memvote/driver.c -DPONG_MEM_DISK_VOTES=$d; done
  done
  # The same driver with real threads. One answer of the voting block comes from the test (fake_lease in threads.c).
  mkdir "$work/threads"
  sed '/^static const char \*rsc_leased/,/^}/s/    if(mv.lost)return mv.error;/    (void)address;(void)answer;if(data)return fake_lease(data,count);/' \
    "$gpu/PongMemVote.c" >"$work/threads/PongMemVote.c"
  check "memvote, the place for the test's answer" test "$(diff "$gpu/PongMemVote.c" "$work/threads/PongMemVote.c" | grep -c '^>')" = 1
  for s in thread address; do check "memvote, threads ($s)" host $s memvote/threads.c -I "$work/threads" -DPONG_MEM_DISK_VOTES=1 -Wno-unused-function; done
}
cpu() {
  local s t
  for s in address undefined; do for t in host heat driver idle; do check "cpu, $t ($s)" host $s cpu/$t.c; done; done
  check "cpu, heat for macOS" thermal
  mkdir "$work/irq"; check "cpu, interrupt that never ends" irq
}
thermal() {
  clang++ -std=gnu++20 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -Wno-c99-designator -fsanitize=address,undefined -fno-sanitize-recover=all -I "$here/stub" -I "$gpu" "$here/cpu/thermal.cpp" -o "$work/t" && "$work/t"
}
irq() {
  python3 -I "$here/cpu/irq.py" "$image/package" "$work/irq" &&
    clang++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I "$work/irq" "$here/cpu/irq.cpp" -o "$work/irq/t" && "$work/irq/t"
}
llcc() {
  check "llcc, words against Linux" host address,undefined llcc/table.c -Wno-unused-parameter -Wno-sign-compare
  check "llcc, driver" host address,undefined llcc/driver.c
}
waking() {
  mkdir "$work/sleep"
  python3 -I "$here/sleep/sleep.py" "$image/package" "$work/sleep" &&
    clang++ -std=gnu++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I "$work/sleep" -I "$image/package/Sleep" \
      "$here/sleep/sleep.cpp" -o "$work/sleep/t" && "$work/sleep/t"
}
sdk() {
  local k; k=$(xcrun --show-sdk-path)/System/Library/Frameworks/Kernel.framework/Headers
  for f in "$image"/package/KeyStore/*.cpp; do
    xcrun clang++ -arch arm64e -fsyntax-only -std=gnu++20 -mkernel -nostdinc -nostdinc++ -fapple-kext -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DDriverKit -Wall -Wextra \
      -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -Wno-macro-redefined -I "$k" "$f" 2>&1
  done | grep -E "KeyStore.*(error|warning)" && return 1 || echo "no complaint"
}
wake() { check "system sleep, wake sources" waking; check "votes of a deep sleep" host address,undefined sleep/votes.c -I "$image/package/Sleep"
  check "the flash in a deep sleep" parking
  check "shutdown and restart" ending
  check "an empty battery" bash "$here/phone/battery-empty.sh" "$here/../../phone/pong-battery-empty.sh"; }
parking() {
  clang++ -std=gnu++20 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I "$image/package/Sleep" "$here/sleep/park.cpp" -o "$work/park" && "$work/park"
}
ending() {
  mkdir "$work/end"
  sed 's/__asm__ volatile("dsb.*/firmware(\&x0, x1);/; /^ *"x13", "x14"/d; s/register uint64_t \(.*\)$/uint64_t \1/; s/ __asm__("x[0-3]")//g; /^#include </d' \
    "$image/package/Sleep/PongPower.c" >"$work/end/PongPower.inc" && ! grep -q __asm__ "$work/end/PongPower.inc" &&
    clang -std=gnu17 -O1 -g -Wall -Wextra -Werror -Wno-unused-variable -fsanitize=address,undefined -fno-sanitize-recover=all -I "$work/end" -I "$image/package/Sleep" \
      "$here/sleep/power.c" -o "$work/end/t" && "$work/end/t"
}
keystore() { check "key store" python3 -I "$here/keystore/test.py"; [[ -z ${SDK:-} ]] || check "key store, kernel headers" sdk; }
ufs() { check "storage" "$here/ufs/run.sh"; }
wifi() { "$here/wifi/run.sh" || bad=1; }

for p in "$@"; do case $p in memvote|cpu|llcc|wake|keystore|ufs|wifi) $p;; *) echo "no such part: $p"; exit 2;; esac; done
if [[ $# == 0 ]]; then  # the two halves that use one process each beside each other
  "$0" cpu llcc wake keystore >"$work/half" 2>&1 & "$0" memvote || bad=1
  wait $! || bad=1; cat "$work/half"; ufs; wifi
fi
exit $bad
