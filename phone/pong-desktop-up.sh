#!/bin/sh
# pong-desktop-up.sh (root cron, every 2 s in the first minutes, then every minute): once per boot, after zero-copy and native brightness are up:
# panel power-off on display sleep, the power key, the panel's slow refresh while idle (LTPO, automatic down to 1 Hz),
# then the sensor processor with automatic rotation and the light sensor for the automatic brightness of macOS (mode 4 + 32), then the microphone and the cameras.
# Only on images that have all three (kern.pong_dpu_climb, kern.pong_ltpo). Pause: touch the pause file.
PATH=/usr/sbin:/usr/bin:/bin:/sbin
[ "$1" = locked ] || exec /usr/bin/lockf -k -s -t 0 /private/var/run/pong-up.lock "$0" locked  # one of the two scripts at a time
LOG=/private/var/log/pong-desktop-up.log; S=/private/var/root/.pong-desktop-up
[ -f /private/var/tmp/pong-desktop-up.pause ] && exit 0
# Apple's push service gets no certificate for a phone without an Apple serial number. Each try (about one a minute) leaves its keys in this file and writes all of it
# 14 times: 4.6 MB after eleven days, 1 GB an hour. While there is no certificate in it, start it afresh; the service makes a new one by itself.
A=/Library/Keychains/apsd.keychain; [ "$(stat -f %z $A 2>/dev/null || echo 0)" -gt 60000 ] && security dump-keychain $A 2>/dev/null > $S.keys && grep -q "^class" $S.keys && ! grep -q "^class: 0x80001000" $S.keys && rm -f $A; rm -f $S.keys
b=$(sysctl -n kern.bootsessionuuid); [ "$(cat $S 2>/dev/null)" = "$b" ] && exit 0
# First what needs no screen: it makes the start itself faster.
if [ "$(cat $S.first 2>/dev/null)" != "$b" ]; then
  echo "$b" > $S.first
  # Large disk writes instead of 4 KiB each. Images from 30 December on do that by themselves (8), older ones say 0.
  [ "$(sysctl -n kern.pong_ufs_write 2>/dev/null)" = 0 ] && sysctl -w kern.pong_ufs_write=1 >/dev/null 2>&1
  # Helpers that the launch check refuses, and that macOS starts again every ten seconds for ever, a crash reporter behind each. Undo: launchctl enable.
  for j in gui/501/com.apple.guidedbrowsingd gui/501/com.apple.AuthenticationServicesCore.AuthenticationServicesAgent; do launchctl disable $j; done >/dev/null 2>&1
  # The flash chip's own fast write buffer (4 GiB, off after every reset; Linux and Android turn it on too): 860 instead of 180 MB/s (notes/next/ufs-wb).
  sysctl -w kern.pong_ufs_wb_on=1 >/dev/null 2>&1
  # CPU clocks by load up to the top row, only where the temperature limit exists (kern.pong_heat, notes/next/power): Maps 78 fps instead of 72.
  [ "$(sysctl -n kern.pong_heat 2>/dev/null)" = 1 ] && { sysctl -w kern.pong_cpufreq_domains=7 >/dev/null 2>&1; sysctl -w kern.pong_cpufreq=2 >/dev/null 2>&1; }
  # The way to the fingerprint sensor's program (docs/finger.md) needs 18 MB in one piece. Images since 31 December keep them from the start.
  [ -d /private/var/root/.pong-finger/firmware ] && sysctl -w kern.pong_tee=1 >/dev/null 2>&1
fi
sysctl -n kern.pong_ltpo >/dev/null 2>&1 || exit 0
[ "$(sysctl -n kern.pong_panel_state)" = 2 ] && [ "$(sysctl -n kern.pong_panel_ui_ready)" = 1 ] || exit 0
# The keys first: they must work with the screen dark, too. 1 = only watched, 2 = passed on to macOS, and only if none looks pressed.
for k in powerkey volkeys; do
  [ "$(sysctl -n kern.pong_$k)" = 0 ] || continue
  sysctl -w kern.pong_$k=1 >/dev/null; sleep 1
  [ "$(sysctl -n kern.pong_${k}_state)" = 1 ] && sysctl -w kern.pong_$k=2 >/dev/null
done
# All the rest needs a lit screen. After a restart from the lock screen macOS locks again and puts it out after 30 s, just before this: light it once.
case "$(sysctl -n kern.pong_dpu_climb 2>/dev/null)" in *" level=4 phase=running "*) ;; *)
  up=$(sysctl -n kern.boottime | sed -E 's/^[{] sec = ([0-9]+),.*/\1/')
  [ $(($(date +%s)-up)) -ge 75 ] && [ "$(cat $S.lit 2>/dev/null)" != "$b" ] && echo "$b" > $S.lit && caffeinate -u -t 5
  exit 0;; esac
echo "$b" > $S
# Memory clock by load (notes/next/memvote). Images before merge8p-1222201957 lose an answer after some minutes and then stay slow: for them 2736 MHz, fixed.
if sysctl -n kern.pong_memvote_stats 2>/dev/null | grep -q "proven by"; then sysctl -w kern.pong_memvote=1 >/dev/null 2>&1
else sysctl -w kern.pong_memvote_level=5 >/dev/null 2>&1; sysctl -w kern.pong_memvote=2 >/dev/null 2>&1; fi
# The graphics chip sleeps between jobs (notes/gpusleep): 60 mW less at rest, same speed; tested with ten minutes dark and nine times off and on.
sysctl -w kern.pong_gpu_ifpc=1 >/dev/null 2>&1
# The link to the flash sleeps after 5 ms without a request, as on stock: 0.4 W less at rest. The next request takes 0.74 instead of 0.30 ms, program starts are as fast (notes/ufsrest).
[ -e /private/var/tmp/pong-ufs-rest.pause ] || sysctl -w kern.pong_ufs_rest=5 >/dev/null 2>&1
# System sleep (package/Sleep): the power key may end it, but macOS is not allowed to begin it until a real press has been counted (kern.pong_sleep_stats).
sysctl -n kern.bootargs | grep -q "pong-active=1" && pmset -a disablesleep 1 >/dev/null 2>&1
sysctl -w kern.pong_sleep=1 >/dev/null 2>&1
# What such a sleep is: all cores and the system cache off, the flash controller, the GPU and the display side too, Wi-Fi and the USB port at rest, and none of our
# requests left at the power controller. Who is still at work keeps what it needs ("at work" in kern.pong_sleep_stats). The hypervisor stops its watchdog itself.
sysctl kern.pong_sleep_osi=1 kern.pong_sleep_deep=0x4100c344 kern.pong_sleep_dog=0 kern.pong_sleep_ufs=2 kern.pong_sleep_display=1 kern.pong_sleep_gpu=1 kern.pong_sleep_votes=7 >/dev/null 2>&1
# As long as the power key has not ended a sleep of this start, none lasts longer than ten minutes: a key that does not wake the phone is then no trap.
sysctl kern.pong_sleep_longest=600 >/dev/null 2>&1
# There is no Update volume here, so macOS never puts its restore log away and reads all of it twice at each start (10 s of processor time at 1.8 MB)
L=/System/Volumes/Data/MobileSoftwareUpdate/restore.log; [ "$(stat -f %z $L 2>/dev/null || echo 0)" -gt 200000 ] && : > $L
# Screen buffers compressed, same pixels: 2 to 3 % more frames in Maps and window drags (notes/ubwc).
sysctl -w hw.unixnu_dpu_ubwc_scanout=2 >/dev/null 2>&1
sysctl -w kern.pong_panel=3 >/dev/null; sleep 1
sysctl -w kern.pong_ltpo=1 >/dev/null
# Wi-Fi rests: 1 the link between transfers, 2 the radio while the screen is dark (our choice). Answers then take 12 ms and not 2.
[ -e /private/var/tmp/pong-wifi-rest.pause ] || sysctl -w kern.pong_wifi_rest=3 >/dev/null 2>&1
# The fast core only for a thread that is really heavy (WindowServer's main thread): 4 fps more in window drags than 10.
sysctl -w kern.pong_edge_prime_pct=45 >/dev/null 2>&1
# The touch keyboard opens at login. Press its "-": a small "Keyboard" button stays, on the lock screen too.
K=/Users/pong/Library/Preferences/com.apple.AssistiveControl.virtualKeyboard.plist
# The driver refuses the tap while a finger is on the screen: try again, reading the place anew each time (empty once it is small).
if pgrep -x "Assistive Control" >/dev/null; then
  ( n=0; while [ $n -lt 60 ]; do
      f=$(plutil -extract PanelFrame raw $K 2>/dev/null | sed -nE 's/^[{][{]([0-9]+), ([0-9]+)[}], [{]538, 294[}][}]$/\1 \2/p')
      [ -n "$f" ] || break; set -- $f
      sysctl -w kern.pong_touch_inject="tap $((($1+40)*2)) $(((1206-$2-294+17)*2))" >/dev/null 2>&1 && break
      n=$((n+1)); sleep 1
    done ) &
fi
# A new group key of the Wi-Fi goes in beside the old one on the live link; without this every renewal costs a new join (notes/next/wifi-rekey).
sysctl -w kern.pong_wifi_rekey=1 >/dev/null 2>&1
# Low Power Mode (System Settings, Battery): macOS tells its own programs, on a Mac Apple's power controller limits the clocks; here this line does.
if sysctl -n kern.unixnu_power_mode >/dev/null 2>&1; then
  ( N=com.apple.system.lowpowermode; exec 3>&- 4>&- 5>&- 6>&- 7>&- 8>&- 9>&-
    while :; do
      [ "$(notifyutil -g $N | awk '{print $2}')" = 1 ] && m=1 || m=0
      [ "$(sysctl -n kern.unixnu_power_mode)" = $m ] || sysctl -w kern.unixnu_power_mode=$m
      notifyutil -1 $N || sleep 60
    done ) </dev/null >/dev/null 2>&1 &
fi
# Hardware video decoder: on since cron started (pong-video-up.sh), or now.
/usr/local/libexec/pong-video-up.sh; video=$(sysctl -n kern.pong_vt 2>/dev/null || echo none)
sens=none
if [ -x /private/var/root/.pong-sensors/bin/pong-sensors ] && [ "$(sysctl -n kern.pong_slpi 2>/dev/null)" = 0 ] && [ ! -f /private/var/tmp/pong-sensors.pause ]; then
  n=0; while [ "$(sysctl -n kern.pong_adsp)" != 5 ] && [ $n -lt 60 ]; do sleep 1; n=$((n+1)); done
  sync; sysctl -w kern.pong_sensors_mode=36 >/dev/null; sens=$(/private/var/root/.pong-sensors/bin/pong-sensors start 2>&1 | tail -1)
fi
# Microphone (notes/next/mic): the seven steps, each checks the hardware before the next one; then PongMicrophone.driver finds its service.
mic=none
if [ "$(sysctl -n kern.pong_mic 2>/dev/null)" = 0 ] && [ ! -f /private/var/tmp/pong-mic.pause ]; then
  n=0; while ! sysctl -n kern.pong_mic_status | grep -q "dsp=up" && [ $n -lt 60 ]; do sleep 1; n=$((n+1)); done
  sync; sysctl -w kern.pong_mic_ms=200 >/dev/null
  for i in 1 2 3 4 5 6 7; do sysctl -w kern.pong_mic=$i >/dev/null 2>&1 || break; done
  mic=$(sysctl -n kern.pong_mic); [ "$mic" = 7 ] || mic="stopped at $i"
fi
# Cameras for apps: three devices appear, a camera has power only while an app uses it, and macOS asks the user before an app gets a picture.
cam=none; C=/Library/PongCamera
if [ -x $C/PongCamera.systemextension/Contents/MacOS/PongCamera ] && [ "$(sysctl -n kern.pong_camera_main_auto 2>/dev/null)" = 0 ] && [ ! -f /private/var/tmp/pong-camera.pause ]; then
  # Each driver step adds one thing and needs those before it. An app would wait 3 to 5 s for them at its first picture, so they go here, with the
  # sensors' own colour bars instead of a picture. What a camera has not done here, it does then. The devices appear afterwards.
  cam=$( for s in 0 1 2; do
      sysctl -w kern.pong_camera_sensor=$s >/dev/null 2>&1; was=$(sysctl -n kern.pong_camera_pattern); sysctl -w kern.pong_camera_pattern=2 >/dev/null
      for i in 1 2 3 4 6 7 8 9; do sysctl -w kern.pong_camera=$i >/dev/null 2>&1 || break; done
      printf %s $i; sysctl -w kern.pong_camera_pattern=$was >/dev/null
    done; sysctl -w kern.pong_camera_sensor=0 >/dev/null 2>&1 )
  for i in "" front_ main_; do sysctl -w kern.pong_camera_${i}auto=1 >/dev/null 2>&1; done
  launchctl bootstrap system $C/org.unixnu.pong.camera.plist 2>/dev/null; cam=$cam/$?
fi
# Turns nothing: it tells the sound driver which way the desktop is, so which of the two loudspeakers is on the left.
[ -x /usr/local/bin/pong-rotate ] && /usr/local/bin/pong-rotate status >/dev/null 2>&1
echo "$(date '+%F %T') video=$video mic=$mic cameras=$cam panel=$(sysctl -n kern.pong_panel) powerkey=$(sysctl -n kern.pong_powerkey) volkeys=$(sysctl -n kern.pong_volkeys) wifirest=$(sysctl -n kern.pong_wifi_rest) ltpo=$(sysctl -n kern.pong_ltpo) memvote=$(sysctl -n kern.pong_memvote 2>/dev/null) cpufreq=$(sysctl -n kern.pong_cpufreq 2>/dev/null) wb=$(sysctl -n kern.pong_ufs_wb_on 2>/dev/null) turn=$(sysctl -n kern.pong_speaker_turn 2>/dev/null) sensors: $sens" >> $LOG
