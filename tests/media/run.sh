#!/bin/bash
# run.sh [mic|speaker|camera|camera-device|video|video-apps|video-faults|sensors|sharing|bell|usb|ucsi|battery|lights|quiet ...]: host tests of
# sound, camera, video decoder, sensors and the doorbells that let workers sleep, on the Mac (arm64). They compile the files of image/
# as they are against made-up hardware. No phone, no network. Tests in real time (camera-device, usb, quiet) can fail on a busy Mac.
# Without a name: everything but these:
#   camera-pictures  only phone/camera, seconds instead of a minute and a half; part of camera
#   camera-mistakes [PART/OF] [WORDS]   breaks the camera driver on purpose, about 150 times; each has to be caught
#   video-all                           a fault at every access and not at every 7th
# V=1: with the whole output. Firmware of this phone is only read, never copied; without it the parts that need it are SKIPPED:
#   VPU=file      vpu20_4v.mbn             (default: pmos/pmaports/device/testing/device-nothing-pong/ next to this repository)
#   SLPI=folder   slpi.mdt and slpi.mbn    (default: notes/opus-sensors/private/fw/ next to this repository)
#   CLIPS=folder  test clips, *.piv        (default: notes/next/iris/clips/)
set -uo pipefail
renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); package=$(cd "$here/../../image/package" && pwd)
adsp=$package/Adsp; slpi=$package/Slpi; gpu=$package/Gpu; iris=$gpu/Iris; wifi=$package/Wifi/drivers/PongWifi
beside=$here; while [[ $beside != / && ! ( -d $beside/notes && -d $beside/pmos ) ]]; do beside=$(dirname "$beside"); done
vpu=${VPU:-$beside/pmos/pmaports/device/testing/device-nothing-pong/vpu20_4v.mbn}
export FIRMWARE=${SLPI:-$beside/notes/opus-sensors/private/fw}; clips=${CLIPS:-$beside/notes/next/iris/clips}
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-media.XXXXXX"); trap 'rm -rf "$work"' EXIT
export ASAN_OPTIONS=${ASAN_OPTIONS:-}

number=0; most=4; names=(); bad=0
# check NAME COMMAND...: runs it next to at most three others, with most=1 alone. done_with_these: waits, and says how each went, in order.
check() {
  local n=$number; names[n]=$1; shift; number=$((number+1))
  while (( $(jobs -rp | wc -l) >= most )); do sleep .1; done
  { if "$@" >"$work/log.$n" 2>&1; then echo 0; else echo 1; fi >"$work/end.$n"; } &
}
done_with_these() {
  wait; local n
  for ((n=0;n<number;n++)); do
    if [[ $(cat "$work/end.$n" 2>/dev/null) == 0 ]]; then
      echo "ok      ${names[n]}: $(grep -v '^pong-audio\|^STOP' "$work/log.$n" | tail -1 | cut -c1-160)"; [[ -z ${V:-} ]] || cat "$work/log.$n"
    else echo "FAILED  ${names[n]}"; grep -v '^pong-audio' "$work/log.$n" | tail -25; bad=1; fi
  done
  number=0; names=()
}
limit() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }      # seconds, program
must() { "$@" >"$work/must" 2>&1 || { echo "FAILED  $*"; tail -25 "$work/must"; bad=1; return 1; }; }
skipped() { echo "SKIPPED $1: $2 is not there"; }

# ---- Sound ----
sound_flags=(-g -O1 -Wall -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -DMIC -DPONG_MODEL -I"$work/adsp" -I"$here/mic")
sound_objects() {       # the C files, with headers whose cache maintenance (not allowed in a program) is taken out
  [[ -d $work/adsp ]] && return; mkdir "$work/adsp"; cp "$adsp"/*.h "$work/adsp/"
  perl -pi -e 's/__asm__ volatile\("dc c?i?vac,%0"::"r"\((\w+)\):"memory"\);/(void)$1;/; s/__asm__ volatile\("dsb sy":::"memory"\);/(void)0;/' "$work"/adsp/*.h
  : >"$work/adsp/PongIpcc.h"                             # look.h stands in for it
  local n; for n in QcomGlink ShengGpr ShengAudioReach PongMicLink PongMicSound PongMicCore; do cp "$adsp/$n.c" "$work/adsp/"; must clang "${sound_flags[@]}" -c "$work/adsp/$n.c" -o "$work/adsp/$n.o" || return 1; done
}
levels() { clang -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$adsp" "$here/mic/sound-test.c" "$adsp/PongMicSound.c" -o "$work/levels" && "$work/levels"; }
link() {
  clang -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter -fsanitize=thread -I"$adsp" "$here/mic/link-stress.c" "$adsp"/{PongMicLink,PongMicSound,ShengGpr,ShengAudioReach}.c -o "$work/link" && "$work/link"
}
mic() {
  sound_objects && must clang++ -std=c++17 "${sound_flags[@]}" -Wno-missing-field-initializers -Wno-unused-function "$here/mic/mic-test.cpp" "$work"/adsp/*.o -o "$work/mic" || return
  check "microphone, levels and time line" levels; check "microphone, link between three threads" link; local how
  for how in bell poll; do check "microphone, driver, a fault at every 7th place, $how" env LOOK=$how "$work/mic" 7; done; done_with_these
}
speaker_part() {        # every other scenario, with the DSP's doorbell or with polling
  local s n=0 wrong=0; export LOOK=$2
  while read -r s; do
    if (( n%2==$1 )); then limit 20 "$work/speaker" "$s" >"$work/speaker.$2.$s.log" 2>&1 || { echo "$s:"; tail -5 "$work/speaker.$2.$s.log"; wrong=$((wrong+1)); }; fi; n=$((n+1))
  done <"$here/mic/speaker-scenarios.txt"
  echo "$(( (n+1-$1)/2 )) scenarios, $wrong wrong"; (( wrong==0 ))
}
speaker() {
  sound_objects && must clang++ -std=c++17 "${sound_flags[@]}" -Wno-unused-function "$here/mic/speaker-model.cpp" "$work"/adsp/{QcomGlink,Sheng*,PongMicSound,PongMicLink}.o -o "$work/speaker" || return
  local how; for how in bell poll; do check "speaker, first half, $how" speaker_part 0 $how; check "speaker, second half, $how" speaker_part 1 $how; done; done_with_these
}

# ---- Camera ----
camera_flags=(-std=gnu11 -Wall -Wextra -Werror -Wno-c99-designator -Wno-unused-function)
pins() {                # a pin of TrustZone's or of the reserved group must not compile, nor one that only shares a mapped page with them
  local n t=$work/pins; mkdir "$t"; echo '#include "PongCamera.h"' >"$t/pin.c"
  sed 's/X(CamPinMclk,102)/X(CamPinMclk,102) X(CamPinSame,102)/' "$gpu/PongCamera.h" >"$t/PongCamera.h"
  clang "${camera_flags[@]}" -fsyntax-only "$t/pin.c" || { echo "the check itself does not compile"; return 1; }
  for n in 28 29 30 31 36 37 38 39; do
    sed "s/X(CamPinMclk,102)/X(CamPinMclk,102) X(CamPinBad,$n)/" "$gpu/PongCamera.h" >"$t/PongCamera.h"
    clang "${camera_flags[@]}" -fsyntax-only "$t/pin.c" 2>"$t/err" && { echo "GPIO $n compiles"; return 1; }
    grep -q "this pin is not ours" "$t/err" || { echo "GPIO $n: wrong reason"; cat "$t/err"; return 1; }
  done
  [[ $(cat "$gpu"/PongCamera* | grep -ci '0x0*f1[0-9a-f]\{5\}') == 1 ]] || { echo "a second pin address"; return 1; }
  echo "GPIO 28-31 and 36-39 do not compile, one pin address"
}
numbers() {             # voltages, clocks, pins, addresses and tables: numbers-*.txt were compared with the stock tree and Linux
  clang "${camera_flags[@]}" -I"$gpu" "$here/camera/facts.c" -o "$work/facts" || return 1
  local c; for c in back front main; do "$work/facts" $c | diff "$here/camera/numbers-$c.txt" - || { echo "other numbers for the $c camera"; return 1; }; done
  echo "$(cat "$here"/camera/numbers-*.txt | wc -l | tr -d ' ') lines of numbers as they were"
}
pictures() {            # phone/camera: from the sensor's values to the picture, with and without the noise reduction
  local d=$work/pictures from=$here/../../phone/camera f; mkdir "$d"
  local flags=(-g -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$from")
  for f in develop cameras; do clang -std=gnu17 "${flags[@]}" -c "$from/$f.c" -o "$d/$f.o" || return 1; done
  clang++ -std=c++20 "${flags[@]}" "$from/picture.cpp" "$here/camera/develop.cpp" "$d"/*.o -o "$d/test" && limit 60 "$d/test"
}
exposure() {            # phone/camera/auto.c in front of a sensor that answers as late as ours do
  local from=$here/../../phone/camera
  clang -std=gnu17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -I"$from" "$here/camera/exposure.c" "$from/auto.c" "$from/cameras.c" -o "$work/exposure" &&
    limit 60 "$work/exposure"
}
camera() {
  must clang "${camera_flags[@]}" -O2 -g -fsanitize=address,undefined -I"$gpu" "$here/camera/test.c" -o "$work/camera-san" &&
    must clang "${camera_flags[@]}" -O2 -g -I"$gpu" "$here/camera/test.c" -o "$work/camera" || return
  local c
  check "camera, forbidden pins" pins; check "camera, numbers" numbers; check "camera, noise and detail of the pictures" pictures; check "camera, exposure" exposure
  for c in main front back pair; do check "camera, $c, with sanitizers" limit 200 "$work/camera-san" $c quick; done
  check "camera, main with its focus motor, a fault at every place" limit 300 "$work/camera" main motor
  for c in main front back; do check "camera, $c, a fault at every place" limit 300 "$work/camera" $c still; done
  done_with_these
}
camera_device() {       # the device nodes and sysctls over the same model, in real time
  local c flags=("${camera_flags[@]}" -I"$here/camera/device/shim" -I"$gpu" -g -O1)
  must clang "${flags[@]}" -DFAST=5 -fsanitize=address,undefined "$here/camera/device/device.c" -o "$work/device" && must clang "${flags[@]}" -DFAST=3 -fsanitize=thread "$here/camera/device/device.c" -o "$work/device-race" || return
  for c in back front main pair; do check "camera nodes, $c" limit 240 "$work/device" $c; done; done_with_these
  for c in back front main pair; do check "camera nodes, $c, no data races" limit 240 "$work/device-race" $c; done; done_with_these
}

# ---- Video decoder ----
video_build() {         # plain|address|thread: the driver, VideoToolbox's side over it, and the sysctls and I/O Kit side over kernel.h's kernel
  local d=$work/video-$1 f h; [[ -d $d ]] && return; mkdir "$d"
  local flags=(-Wall -Wextra -Werror -Wno-unused-parameter -Wno-c99-designator -Wno-missing-designated-field-initializers -Wno-missing-field-initializers -g -I"$iris" -I"$gpu/Native")
  case $1 in address) flags+=(-O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined);; thread) flags+=(-O1 -fsanitize=thread);; *) flags+=(-O2);; esac
  local c=(clang -std=gnu11 -fgnu89-inline "${flags[@]}") cpp=(clang++ -std=gnu++17 -Wno-vla-cxx-extension "${flags[@]}")   # no second __sputc in each object
  for f in "$iris"/Iris*.c "$iris/iris_vpu_buffer.c" "$iris/PongIrisCore.c" "$adsp/QcomMdt.c" "$here/iris/model.c"; do must "${c[@]}" -c "$f" -o "$d/$(basename "$f").o" || return 1; done
  must "${c[@]}" "$d"/*.o "$here/iris/test.c" -lz -o "$d/driver" && must "${cpp[@]}" "$iris/PongVtHost.cpp" "$here/iris/vttest.cpp" "$d"/*.o -lz -o "$d/apps" || return 1
  for h in IOKit/{IOService,IOUserClient,IOBufferMemoryDescriptor,IOSharedDataQueue,IOKitKeys,IOLib}.h libkern/c++/{OSMetaClass,OSSymbol}.h libkern/crypto/sha2.h \
      mach/kmod.h kern/{locks,sched_prim,thread,task,kalloc}.h sys/{systm,sysctl,kauth,conf,proc,uio_internal,vnode}.h pexpert/pexpert.h miscfs/devfs/devfs.h; do
    mkdir -p "$d/kernel/$(dirname "$h")"; echo '#include "kernel.h"' >"$d/kernel/$h"
  done
  must "${c[@]}" -Wno-unknown-pragmas -I"$d/kernel" -I"$here/iris" -c "$here/iris/door_control.c" -o "$d/control.o" &&
    must "${cpp[@]}" -I"$d/kernel" -I"$here/iris" "$iris"/{PongVtHost,PongVideoToolbox}.cpp "$here/iris/door.cpp" "$d"/*.o -lz -o "$d/door"
}
sizes() {               # sizes.sha256: the output with Linux's own calculator
  clang -std=gnu11 -I"$iris" "$iris"/{iris_vpu_buffer,IrisBuffers}.c "$here/iris/sizes.c" -o "$work/sizes" && "$work/sizes" >"$work/sizes.txt" || return 1
  [[ $(shasum -a 256 <"$work/sizes.txt" | cut -d' ' -f1) == $(cat "$here/iris/sizes.sha256") ]] || { echo "buffer sizes are not Linux's any more"; return 1; }
  echo "$(wc -l <"$work/sizes.txt" | tr -d ' ') sizes and counts, the same as Linux's"
}
core_media() {          # format and samples, through the code that takes them apart
  clang -std=gnu11 -O1 -fsanitize=address,undefined -c "$here/iris/vtreal_clip.c" -o "$work/clip.o" && clang++ -std=gnu++17 -O1 -fsanitize=address,undefined -Wall -Wextra -Werror \
    -I"$iris" "$here/iris/vtreal.cpp" "$work/clip.o" -o "$work/real" -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework VideoToolbox -lz && "$work/real" "$clips"/*.piv
}
no_encoder() { ! grep -rnE 'CODEC_ENCODE|qcom_iris_encoder|DOMAIN_ENCODER|domain *== *ENCODER' "$iris" && echo "no way to the encoder in the sources"; }
video() {
  check "video, buffer sizes" sizes; check "video, no encoder" no_encoder; done_with_these
  [[ -f $vpu ]] || { skipped video "$vpu"; return; }
  video_build address || return; local t c
  for t in ladder streams trouble; do check "video, $t" limit 200 "$work/video-address/driver" "$vpu" $t; done
  if [[ -d $clips ]]; then check "video, what CoreMedia makes of the clips" core_media; for c in "$clips"/*.piv; do check "video, clip $(basename "$c" .piv)" limit 100 "$work/video-address/driver" "$vpu" clip "$c"; done; else skipped "video clips" "$clips"; fi
  done_with_these
}
video_apps() {          # programs that behave, that do not, that write nonsense, and all at once with real threads
  [[ -f $vpu ]] || { skipped video-apps "$vpu"; return; }
  video_build address && video_build thread || return; local t
  for t in play memory trouble threads "fuzz 1 40"; do check "video for apps, $t" limit 280 "$work/video-address/apps" "$vpu" $t; done
  check "video for apps, no data races" limit 280 "$work/video-thread/apps" "$vpu" threads
  check "video controls and I/O Kit side" limit 280 "$work/video-address/door" "$vpu" ""; check "video controls, broken hardware" limit 280 "$work/video-address/door" "$vpu" broken
  check "video controls, no data races" limit 280 "$work/video-thread/door" "$vpu"; done_with_these
}
video_faults() {        # step: one access of the driver fails, reads nonsense or is the last before a stop
  [[ -f $vpu ]] || { skipped video-faults "$vpu"; return; }
  video_build plain || return; local op how step
  for op in 11 10 9 8 7 6 5 4; do for how in 1 2 3; do
    step=$1; (( op>=10 )) && step=$((step*37)); check "video, operation $op, fault $how" limit 900 "$work/video-plain/driver" "$vpu" inject $op $how 0 $step
  done; done; done_with_these
}

# ---- Sensors ----
ring() { clang -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Werror -I"$slpi" "$here/sensors/ring_test.c" -o "$work/ring" && "$work/ring"; }
display_route() { clang++ -std=gnu++20 -Wall -Wextra -I"$package" "$here/sensors/route.cpp" -o "$work/display-route" && "$work/display-route"; }
sensors() {             # the driver against a simulated sensor processor, with its real firmware file as data
  check "sensors, frame ring" ring; check "sensors, display's route check" display_route; done_with_these
  [[ -f $FIRMWARE/slpi.mbn ]] || { skipped sensors "$FIRMWARE/slpi.mbn"; return; }
  local d=$work/sensors/out f s; mkdir -p "$d"; ln -s "$adsp" "$work/sensors/Adsp"; ln -s "$gpu" "$work/sensors/Gpu"     # the driver includes ../Adsp and ../Gpu
  grep -v '^#include <' "$slpi/Slpi.cpp" >"$d/worker.inc"
  grep -v '^#include <' "$slpi/SlpiControl.c" | sed -e 's/SYSCTL_PROC(_kern,OID_AUTO,\([a-z_]*\),/SYSCTL_PROC(\1,/' >"$d/control.inc"
  local flags=(-g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra -Wno-unused-parameter -I"$d" -I"$slpi" -I"$adsp" -I"$here/sensors")
  for f in Glink Smem Smp2p Qmp; do
    must clang -std=c11 "${flags[@]}" -DKERNEL -c "$slpi/Slpi$f.c" -iquote "$d" -o "$d/slpi$f.o" && must clang -std=c11 "${flags[@]}" -c "$adsp/Qcom$f.c" -o "$d/host$f.o" || return
  done
  must clang -std=c11 "${flags[@]}" -DKERNEL -c "$adsp/QcomMdt.c" -o "$d/mdt.o" &&
    must clang++ -std=gnu++20 "${flags[@]}" -Wno-writable-strings -Wno-c99-designator -Wno-unused-function -Wno-missing-field-initializers "$here/sensors/slpi_harness.cpp" "$d"/*.o -o "$d/harness" || return
  for s in ok noadsp corrupt hot busy qmp init auth stuck fatal fault dies garbage overlap noslot; do check "sensors, $s" limit 100 "$d/harness" $s; done; done_with_these
}
# Sound's memory routes, the sensors' and Wi-Fi's (package/Wifi) on one simulated SMMU: whatever one does, the others keep working.
share_build() {         # name, source, compiler options
  local name=$1 source=$2; shift 2
  clang++ -std=gnu++20 -g -O1 -fno-sanitize-recover=all -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I"$work/share" -I"$adsp" -I"$slpi" -I"$here/sensors" \
    "-DWIFI_ROUTE=\"$wifi/Route.h\"" "-DWIFI_ARENA=\"$wifi/Arena.h\"" "$@" "$source" -o "$work/share/$name"
}
share_program() { share_build "$@" && limit 100 "$work/share/$1"; }
share_control() { share_build forget "$here/sensors/share_test.cpp" -DFORGET || return 1; if limit 100 "$work/share/forget"; then echo "passes without the reservation: this test is blind"; return 1; else echo "fails without the reservation, as it has to"; fi; }
share_cr0() { sed "s/reg(0)=0x200406/reg(0)=0x$1/" "$here/sensors/share_test.cpp" >"$work/share/cr0-$1.cpp"; share_program "cr0-$1" "$work/share/cr0-$1.cpp" -fsanitize=address,undefined; }
share_refuse() { sed '/^int main() {/,$d' "$here/sensors/share_test.cpp" | cat - "$here/sensors/refuse.inc" >"$work/share/refuse.cpp"; share_program refuse "$work/share/refuse.cpp" -fsanitize=address,undefined; }
sharing() {
  mkdir "$work/share"; grep -F 'pong_audio_route_slot(void)' "$adsp/AudioExports.h" >"$work/share/export.inc"
  sed -n '/^bool wifiRoute(/,/^}/p' "$wifi/Worker.h" >"$work/share/wifiRoute.inc"
  must test "$(wc -l <"$work/share/export.inc")" -eq 1 && must test "$(wc -l <"$work/share/wifiRoute.inc")" -eq 6 && must test "$(grep -c 'reg(0)=0x200406' "$here/sensors/share_test.cpp")" = 1 || return
  local v; for v in 200406 210406 290406 2f0406; do check "shared SMMU, set up as $v" share_cr0 $v; done
  check "shared SMMU, another setup" share_refuse; check "shared SMMU, no data races" share_program race "$here/sensors/share_test.cpp" -fsanitize=thread
  check "shared SMMU, control" share_control; done_with_these
}

# ---- Doorbells: workers that sleep until something rings ----
bell_race() {           # PongBell.h with real threads. The test has to notice the two classic mistakes.
  local d=$work/bell c=(clang -DKERNEL -g -O2 -Wall -Wextra -Werror); mkdir -p "$d/broken" "$d/hasty"
  sed '/^#include <kern/d' "$adsp/PongBell.h" >"$d/bell-host.h"
  sed 's/if (__atomic_load_n(&b->rung,__ATOMIC_SEQ_CST)!=seen) clear_wait/if (seen==~seen) clear_wait/' "$d/bell-host.h" >"$d/broken/bell-host.h"    # sleeps without comparing again
  sed 's/b->known=b->start;/b->known=heard;/' "$d/bell-host.h" >"$d/hasty/bell-host.h"      # compares with the end of the last look, not with its start
  ! cmp -s "$d/bell-host.h" "$d/broken/bell-host.h" && ! cmp -s "$d/bell-host.h" "$d/hasty/bell-host.h" || { echo "the mistakes do not apply"; return 1; }
  "${c[@]}" -fsanitize=thread -I"$d" "$here/doorbell/bell-test.c" -o "$d/bell" && "${c[@]}" -DLIMIT=100 -I"$d/broken" "$here/doorbell/bell-test.c" -o "$d/broken/bell" &&
    "${c[@]}" -DNOTRUST -I"$d/hasty" "$here/doorbell/bell-test.c" -o "$d/hasty/bell" || return 1
  if limit 100 "$d/broken/bell"; then echo "the race test does not notice a broken bell"; return 1; fi
  if limit 100 "$d/hasty/bell"; then echo "the cycle test does not notice a hasty bell"; return 1; fi
  limit 200 "$d/bell"
}
bell() { check "bell, four threads" bell_race; done_with_these; }
part_of() { awk -v from="$2" -v to="$3" 'index($0,from)==1{on=1} on&&index($0,to)==1{exit} on' "$1"; }      # the lines between two texts
thread_kernel() { clang -g -O2 -Wall -Wextra -Werror -I"$here/doorbell" -c "$here/doorbell/kernel.c" -o "$1/kernel.o"; }
# The USB worker (package/Usb), the network worker (scripts/PongEthernet.cpp) and the log's bell (serial_console.c) with PongUsbIrq.c.
usb_build() {           # directory, longest sleep of the USB worker and of the network worker in ms, change for perl
  local d=$work/$1 usb=$package/Usb; mkdir "$d"; cp "$usb"/*.h "$adsp/PongUsbIrq.h" "$d/"
  # Cache maintenance that a program may not do; the longest sleep.
  { part_of "$usb/PongUsb.cpp" '// ---- DMA layout' '// ---- state dump'
    part_of "$usb/PongUsb.cpp" 'static void clearSuspend() {' 'static bool startDevice() {'
    part_of "$usb/PongUsb.cpp" 'static uint64_t dumpStart;' 'static void worker(void'
  } | sed "s/dc ivac/dc civac/; s/kSleepMs = 50;/kSleepMs = $2;/; /^#include \"PongUsbRest.h\"/d" >"$d/usb-worker.inc"
  part_of "$package/../scripts/PongEthernet.cpp" 'void networkWorker(' 'void worker(void' | sed "s/? 20 : 1000);/? 20 : $3);/" >"$d/net-worker.inc"
  part_of "$package/../xnu/osfmk/console/serial_console.c" 'static void (*pong_log_bell)' 'static bool' | perl -0pe 's/static void\npong_log_knock/void\npong_log_knock/' >"$d/log-bell.c"
  sed '/^#include <kern/d' "$adsp/PongBell.h" >"$d/PongBell.h"
  sed '/^#include </d; /^extern .*(lck\|ml_)/d; s/\*dev.reg=v;/__atomic_store_n(dev.reg,v,__ATOMIC_SEQ_CST);/' "$adsp/PongUsbIrq.c" >"$d/PongUsbIrq.body.c"
  grep -q "kSleepMs = $2;" "$d/usb-worker.inc" && grep -q "? 20 : $3);" "$d/net-worker.inc" && grep -q '__atomic_store_n(dev.reg' "$d/PongUsbIrq.body.c" || { echo "the sources have moved"; return 1; }
  [[ -z ${4:-} ]] || perl -0pi -e "$4" "$d"/*.inc "$d"/*.c || return 1
  clang -g -O2 -Wall -Wextra -Werror -Wno-unused-function -I"$d" -I"$here/doorbell" -c "$here/doorbell/usb-irq-host.c" -o "$d/irq.o" && thread_kernel "$d" &&
    clang++ -std=c++20 -g -O2 -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-const-variable -Werror -I"$d" -I"$here/doorbell" "$here/doorbell/usb-test.cpp" "$d"/{irq,kernel}.o -o "$d/usb"
}
# With 20 us between each look and what follows it, so that things happen in between. Then with three mistakes one can make there.
usb_gaps='s/(    length = Ncm16::transmit.*\n)?  if \(!length && pong_usbirq_want_frames\(\)\)\n/  if (!length) IODelay(20);\n$&/; s/  if \(pong_usbirq_sleeps\(\)\) pong_ramlog_want\(\);\n/  IODelay(20);\n$&  IODelay(20);\n/; s/pong_usbnet_want\(\) && front/(delay(20), pong_usbnet_want()) \&\& (delay(20), true) \&\& front/;'
usb_wrong() {           # name, scenario, mistake for perl
  usb_build "usb-$1" 3000 5000 "$usb_gaps $3" && ! cmp -s <(cat "$work"/usb-gaps/*.inc) <(cat "$work/usb-$1"/*.inc) || { echo "the mistake does not apply"; return 1; }
  if limit 60 "$work/usb-$1/usb" "$2" 6 >"$work/usb-$1/log" 2>&1; then echo "not noticed"; return 1; fi; echo "noticed: $(head -1 "$work/usb-$1/log")"
}
usb() {
  must usb_build usb-slow 3000 5000 && must usb_build usb-real 50 1000 && must usb_build usb-gaps 3000 5000 "$usb_gaps" || return; local s
  ! cmp -s <(cat "$work"/usb-gaps/*.inc) <(cat "$work"/usb-slow/*.inc) || { echo "FAILED  usb: the gaps do not apply"; bad=1; return; }
  most=1                                                # these allow no interrupt to be 3 ms late, also not on the Mac
  for s in log out in; do check "USB, every ring counts, $s" limit 60 "$work/usb-slow/usb" $s 5; done
  for s in log out in good; do check "USB, slow looks, $s" limit 60 "$work/usb-gaps/usb" $s 5; done
  check "USB, traffic" limit 60 "$work/usb-slow/usb" good 6
  while (( $(jobs -rp | wc -l) )); do sleep .1; done; most=4
  check "USB, frames without a second look" usb_wrong frames out 's/if \(!length && pong_usbirq_want_frames\(\)\)\n.*\n/if (!length) (void)pong_usbirq_want_frames();\n/'
  check "USB, network without a second look" usb_wrong net in 's/\(delay\(20\), true\) && front\(net.rx, len\)/false/'
  check "USB, log asked for after the look" usb_wrong log log 's/  if \(pong_usbirq_sleeps\(\)\) pong_ramlog_want\(\);\n//; s/if \(first == ringWritten\) return;/if (first == ringWritten) { IODelay(20); if (pong_usbirq_sleeps()) pong_ramlog_want(); return; }/'
  for s in dead dies flaky stuck hollow toggle off halt rest; do check "USB, $s" limit 60 "$work/usb-real/usb" $s 6; done; done_with_these
}
# The USB port as a host (package/Usb/Host): UCSI against a made-up charger firmware, and when the port changes its role.
ucsi_one() { clang++ -std=c++17 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$package/Usb/Host" "$here/usb-host/$1.cpp" -o "$work/$1" && limit 60 "$work/$1"; }
role_build() {          # name, change for perl
  local d=$work/$1; mkdir "$d"; part_of "$package/Usb/Host/PongHostRole.h" '// One round of the role logic.' 'never' >"$d/role.inc"
  [[ -z ${2:-} ]] || { cp "$d/role.inc" "$d/before"; perl -0pi -e "$2" "$d/role.inc"; ! cmp -s "$d/before" "$d/role.inc" || { echo "the mistake does not apply"; return 2; }; }
  clang++ -std=c++20 -g -Wall -Werror -fsanitize=address,undefined -I"$d" -I"$package/Usb/Host" "$here/usb-host/role-test.cpp" -o "$d/role" || return 2
}
role() { role_build role && limit 60 "$work/role/role"; }
rest_build() {          # name, change for perl
  local d=$work/$1; mkdir "$d"; cp "$package/Usb/PongUsbRest.h" "$d"
  [[ -z ${2:-} ]] || { perl -0pi -e "$2" "$d/PongUsbRest.h"; ! cmp -s "$package/Usb/PongUsbRest.h" "$d/PongUsbRest.h" || { echo "the mistake does not apply"; return 2; }; }
  clang++ -std=c++20 -g -Wall -Werror -fsanitize=address,undefined -I"$d" "$here/usb-host/rest-test.cpp" -o "$d/rest" || return 2
}
rest() { rest_build rest && limit 60 "$work/rest/rest"; }
rest_wrong() {          # name, mistake
  rest_build "rest-$1" "$2" || return 1; if limit 60 "$work/rest-$1/rest" >"$work/rest-$1/log" 2>&1; then echo "not noticed"; return 1; fi; echo "noticed: $(grep -m1 WRONG "$work/rest-$1/log")"
}
role_wrong() {          # name, mistake
  role_build "role-$1" "$2" || return 1; if limit 60 "$work/role-$1/role" >"$work/role-$1/log" 2>&1; then echo "not noticed"; return 1; fi; echo "noticed: $(grep -m1 WRONG "$work/role-$1/log")"
}
ucsi() {
  check "UCSI, connector" ucsi_one ucsi_host; check "UCSI, computer stays the host" ucsi_one usb_host_guard_host; check "USB role, when it changes" role
  check "USB rest without a cable" rest; check "USB rest, first answer counts" rest_wrong first 's/gone < 2\) return Works/gone < 1) return Works/'
  check "USB rest, a talking bus" rest_wrong bus 's/\(core\.r\(DWC3_DSTS\) >> 18 & 15\) != 0/true/'; check "USB rest, a clock that does not start" rest_wrong clock 's/lost = true; return false;/lost = true;/'
  check "USB role, tries for ever" role_wrong again 's/attempted = true;/attempted = false;/'; check "USB role, empty port for ever" role_wrong empty 's/kEmptyMs = 30000/kEmptyMs = 3000000/'
  check "USB role, switch ignored" role_wrong switch 's/else if \(!wanted\)/else if (false)/'; check "USB role, no settling" role_wrong settle 's/kSettleMs = 120/kSettleMs = 0/'
  check "USB role, device too early" role_wrong early 's/if \(!returnToDevice\(state\)\)/if (!returnToDevice(state) \&\& false)/'; done_with_these
}
# What the battery is asked, and what macOS is told (package/Adsp/Battery.h).
battery_one() { clang++ -std=c++17 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$adsp" "$here/battery/battery-test.cpp" -o "$work/battery" && limit 60 "$work/battery"; }
smc_one() { clang++ -std=c++17 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I"$adsp" "$here/smc/smc_host_test.cpp" -o "$work/smc" && limit 60 "$work/smc"; }
battery() { check "battery" battery_one; check "charge limit of System Settings" smc_one; done_with_these; }

# ---- Lights on the back ----
lights_one() {          # the driver's own code, with the registers simulated
  local d=$work/lights; mkdir -p "$d"
  grep -v '^#include <' "$package/Lights/PongAw20036Device.cpp" | sed -e 's/\*reinterpret_cast<volatile uint32_t \*>(base + off) = n;/sim_write(base + off, n);/' \
    -e 's/unsigned n = \*reinterpret_cast<volatile uint32_t \*>(base + off);/unsigned n = sim_read(base + off);/' >"$d/device.inc"
  [[ $(grep -c 'sim_write(base\|sim_read(base' "$d/device.inc") == 2 ]] || { echo "the source has moved"; return 1; }
  grep -v '^#include <\|^#pragma unused' "$package/Lights/PongLights.c" >"$d/control.inc"
  clang -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$package/Usb/Host" -c "$package/Usb/Host/GeniI2c.c" -o "$d/bus.o" &&
    clang++ -std=c++20 -g -O1 -Wall -Wextra -Werror -Wno-format -Wno-unused-parameter -fsanitize=address,undefined -I"$d" -I"$package/Lights" -I"$package/Usb/Host" "$here/lights/lights_test.cpp" "$d/bus.o" -o "$d/lights" &&
    limit 60 "$d/lights"
}
motor_one() {
  local d=$work/motor; mkdir -p "$d"; grep -v '^#include <\|^#pragma unused\|^extern ' "$package/Lights/PongMotor.c" >"$d/motor.inc"
  clang -std=gnu17 -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function -fsanitize=address,undefined -I"$d" -I"$package/Usb/Host" "$here/motor/motor_test.c" "$package/Usb/Host/GeniI2c.c" -o "$d/motor" && limit 60 "$d/motor"
}
torch_one() {
  local d=$work/torch; mkdir -p "$d"; grep -v '^#include <\|^#pragma unused\|^extern ' "$package/Lights/PongTorch.c" >"$d/torch.inc"
  clang -std=gnu17 -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-unused-function -fsanitize=address,undefined -I"$d" "$here/torch/torch_test.c" -o "$d/torch" && limit 60 "$d/torch"
}
lights() { check "lights on the back" lights_one; check "vibration motor" motor_one; check "torch" torch_one; done_with_these; }
# PongQuiet.c with the clock of the GPU (scale() in PongGpuFreq.inc, without the registers) and the panel's worker (the whole of Panel.h).
quiet_build() {         # directory, change for perl
  local d=$work/$1; mkdir "$d"; cp "$gpu"/*.h "$adsp"/{DbgJob,PongQuiet}.h "$package"/Panel/{Panel,PowerKey,VolumeKey}.h "$d/"; : >"$d/Dsi.h"; : >"$d/Pmic.h"
  sed -i '' 's,"../Adsp/PongQuiet.h","PongQuiet.h",' "$d/Panel.h"
  { part_of "$gpu/PongGpuFreq.inc" 'extern "C" {' '// Optional telemetry'; part_of "$gpu/PongGpuFreq.inc" '// After four windows' 'never'; } >"$d/gpu-scale.inc"
  sed '/^#include </d' "$adsp/PongQuiet.c" >"$d/PongQuiet.body.c"
  grep -q 'pong_quiet_nap(PongQuietGpu' "$d/gpu-scale.inc" || { echo "the sources have moved"; return 1; }
  [[ -z ${2:-} ]] || perl -0pi -e "$2" "$d"/{PongQuiet.body.c,Panel.h,gpu-scale.inc} || return 1
  clang -g -O2 -Wall -Wextra -Werror -I"$d" -I"$here/doorbell" -c "$here/doorbell/quiet-host.c" -o "$d/quiet.o" && thread_kernel "$d" &&
    clang++ -std=c++20 -g -O2 -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-const-variable -Werror -I"$d" -I"$here/doorbell" "$here/doorbell/quiet-test.cpp" "$d"/{quiet,kernel}.o -o "$d/quiet"
}
quiet_deaf() {          # without the second look, what comes between a look and the nap waits until the nap is over
  if limit 100 "$work/quiet-deaf/quiet" "$1" 12 >"$work/deaf-$1.log" 2>&1; then echo "not noticed"; return 1; fi; echo "noticed: $(grep FAILED "$work/deaf-$1.log" | head -1)"
}
quiet() {
  must quiet_build quiet-calm && must quiet_build quiet-deaf 's/if \(pong_quiet_seen\(who\)!=seen\) clear_wait\(current_thread\(\),THREAD_AWAKENED\);//' || return
  ! cmp -s "$work"/{quiet-calm,quiet-deaf}/PongQuiet.body.c || { echo "FAILED  quiet: the mistake does not apply"; bad=1; return; }
  check "GPU clock" limit 100 "$work/quiet-calm/quiet" gpu 15; check "panel" limit 100 "$work/quiet-calm/quiet" panel 10
  check "volume buttons" limit 100 "$work/quiet-calm/quiet" volume
  check "GPU clock without a second look" quiet_deaf gpu; check "panel without a second look" quiet_deaf panel; done_with_these
}

if [[ ${1:-} == camera-mistakes ]]; then shift; exec "$here/camera/mistakes.sh" "$@"; fi
for part in "${@:-mic speaker camera camera-device video video-apps video-faults sensors sharing bell usb ucsi battery lights quiet}"; do for p in $part; do
  case $p in
    mic|speaker|camera|video|sensors|sharing|bell|usb|ucsi|battery|lights|quiet) $p;; camera-device) camera_device;; camera-pictures) check "camera, noise and detail of the pictures" pictures; check "camera, exposure" exposure; done_with_these;; video-apps) video_apps;; video-faults) video_faults 7;; video-all) video_faults 1;;
    *) echo "no such part: $p"; exit 2;;
  esac
done; done
exit $bad
