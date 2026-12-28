#!/bin/sh
# pong: bridge until the PongWifi power-toggle fix lands (2026-12-22, main session).
# Rejoins the driver's stored profile when macOS has Wi-Fi power on but the station sits idle-down (14).
# Never acts when Wi-Fi power is off in macOS (the user's choice) or while a join is in progress.
PATH=/usr/bin:/bin:/usr/sbin:/sbin
v=$(sysctl -n kern.pong_wifi 2>/dev/null) || exit 0
[ "$v" = 14 ] || exit 0
# Paused while somebody joins from the macOS menu; give airportd's own auto-join the first 3 minutes after boot.
[ -e /private/var/tmp/pong-wifi-rejoin.pause ] && exit 0
up=$(sysctl -n kern.boottime | sed -E 's/^[{] sec = ([0-9]+),.*/\1/'); [ $(( $(date +%s) - up )) -ge 180 ] || exit 0
networksetup -getairportpower en1 2>/dev/null | grep -q ': On$' || exit 0
log=/private/var/log/pong-wifi-rejoin.log
w(){ i=0; while [ $i -lt 20 ]; do s=$(sysctl -n kern.pong_wifi); case " $* " in *" $s "*) return 0;; esac; sleep 1; i=$((i+1)); done; return 1; }
{ echo "$(date '+%F %T') state 14, rejoining"
  sysctl -w kern.pong_wifi=2 >/dev/null && w 6 && sysctl -w kern.pong_wifi=4 >/dev/null && w 13 14 &&
  { [ "$(sysctl -n kern.pong_wifi)" = 13 ] && sysctl -w kern.pong_wifi=5 >/dev/null; w 15; }
  echo "$(date '+%F %T') result state=$(sysctl -n kern.pong_wifi)"; } >> $log 2>&1
