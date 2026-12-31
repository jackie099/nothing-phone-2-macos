#!/bin/bash
# run.sh [signing|console|spawn|edge|workloop|random|tools ...]: host tests of our kernel changes and of the build tools, on the Mac (arm64). The kernel parts are cut out of
# image/xnu as they are, one of UniXNU's own out of ref/, and run against a made-up kernel (cut.py; a mark that no longer fits is an error). No phone, no network. Without a name: everything.
# V=1: with the whole output.
set -uo pipefail
renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); xnu=$(cd "$here/../../image/xnu" && pwd); python=/opt/homebrew/bin/python3
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-system.XXXXXX"); trap 'rm -rf "$work"' EXIT; bad=0
check() {  # name, command
  local name=$1; shift
  if "$@" >"$work/log" 2>&1; then echo "ok      $name: $(tail -1 "$work/log" | cut -c1-160)"; [[ -z ${V:-} ]] || cat "$work/log"
  elif [[ $? == 77 ]]; then echo "SKIPPED $name: $(tail -1 "$work/log")"
  else echo "FAILED  $name"; tail -25 "$work/log"; bad=1; fi
}
piece() { "$python" -I "$here/cut.py" "$xnu/$1" "${@:3}" >"$work/$2"; }
host() {  # sanitizers, test
  clang -std=gnu17 -O1 -g -Wall -Wextra -Werror -Wno-unused-function -fsanitize=$1 -fno-sanitize-recover=all -I "$work" "${@:3}" "$here/$2" -o "$work/t" && "$work/t"
}

signing() {
  "$python" -I "$here/cut.py" "$here/ref/ubc_subr.c" '#define CS_TEXT_FIXUP_MAX' boolean_t >"$work/signing.inc" && piece osfmk/arm64/machine_routines.c clock.inc 'bool ml_timebase_user_scaled(void);' uint8_t &&
    host address,undefined signing.c -Wno-unused-but-set-variable
}
console() {
  piece osfmk/console/serial_console.c ring.inc 'void pong_ramlog_init(void);' '#else /* !__arm64__ */' &&
    piece osfmk/console/serial_console.c puts.inc 'static __attribute__((noinline)) void' '/**' && host "$1" console.c
}
spawn() { piece bsd/sys/spawn_internal.h spawnattr.inc 'typedef struct _posix_spawnattr {' '/*' && host undefined spawn.c; }
edge() {
  piece osfmk/kern/sched_clutch.h controls.inc '#define PONG_EDGE_CONTROL_BUCKETS' extern &&
    piece osfmk/kern/sched_clutch.c policy.inc '_Atomic uint32_t pong_edge_e_buckets' '#endif /* CONFIG_SCHED_EDGE */' &&
    piece osfmk/kern/sched_clutch.c switches.inc '/* Rewrites the edges between' 'static bool' && host address,undefined edge.c -Wno-sign-compare
}

random() {
  grep -v '^#include <\|^#pragma unused\|^extern ' "$xnu/../package/Gpu/PongRandom.c" >"$work/random.inc" && host address,undefined random.c -Wno-unused-parameter
}
workloop() {
  local f=bsd/kern/kern_event.c
  piece $f wlupdate.inc '#define EPREEMPTDISABLED (-1)' 'filt_wlupdate_sync_ipc(struct' && piece $f wlattach.inc 'filt_wlattach(struct knote' 'static void __dead2' &&
    piece $f wltouch.inc 'filt_wlvalidate_kev_flags(struct' 'SECURITY_READ_ONLY_EARLY(static struct filterops) workloop_filtops' &&
    piece $f wlrequest.inc 'kqworkloop_update_threads_qos(struct kqworkloop *kqwl, int op, kq_index_t qos)' 'static void' &&
    piece $f wlend.inc 'kqworkloop_end_processing(struct kqworkloop *kqwl, int flags' '/*' && host address,undefined workloop.c -Wno-macro-redefined
}

for part in "${@:-signing console spawn edge workloop random tools}"; do for p in $part; do
  case $p in
    signing) check "code signing, corrected pages" signing;;
    console) for s in address,undefined thread; do check "console in RAM ($s)" console $s; done;;
    spawn) check "posix_spawn attributes against this Mac's macOS" spawn;;
    edge) check "scheduler policy" edge;;
    workloop) check "dispatch_sync on nested queues" workloop;;
    random) check "random numbers of the chip" random;;
    tools) check "build tools, comparison of compiled files" "$python" -I "$here/objects.py"; check "build tools, what is sent" "$python" -I "$here/tools.py";;
    *) echo "no such part: $p"; exit 2;;
  esac
done; done
exit $bad
