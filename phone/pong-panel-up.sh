#!/bin/sh
# pong-panel-up.sh (root cron, every 2 s in the first minutes, then every minute): turn on native macOS brightness once per boot.
# Acts only when the desktop is up (touch 208, GPU 5), uptime >= 30 s, the panel controls exist and
# native brightness is not ready yet. Never retries after a negative panel state. Pause: touch the pause file.
PATH=/usr/sbin:/usr/bin:/bin:/sbin
[ "$1" = locked ] || exec /usr/bin/lockf -k -s -t 0 /private/var/run/pong-up.lock "$0" locked  # one of the two scripts at a time
LOG=/private/var/log/pong-panel-up.log
[ -f /private/var/tmp/pong-panel-up.pause ] && exit 0
sysctl -n kern.pong_panel_ui_ready >/dev/null 2>&1 || exit 0
[ "$(sysctl -n kern.pong_panel_ui_ready)" = 1 ] && exit 0
up=$(sysctl -n kern.boottime | sed -E 's/^[{] sec = ([0-9]+),.*/\1/'); now=$(date +%s); [ $((now-up)) -ge 30 ] || exit 0
[ "$(sysctl -n kern.pong_touch)" = 208 ] && [ "$(sysctl -n kern.pong_gpu)" = 5 ] || exit 0
st=$(sysctl -n kern.pong_panel_state)
case "$st" in -*) echo "$(date '+%F %T') panel state $st, not touching" >> $LOG; exit 0;; esac
w() { i=0; while [ $i -lt 10 ]; do [ "$(sysctl -n kern.pong_panel_state)" = "$1" ] && return 0; sleep 1; i=$((i+1)); done; return 1; }
if [ "$st" != 2 ]; then
  sysctl -w kern.pong_panel=1 >/dev/null && w 1 || { echo "$(date '+%F %T') survey did not reach 1 ($(sysctl -n kern.pong_panel_state))" >> $LOG; exit 0; }
  sysctl -w kern.pong_panel=2 >/dev/null
  sysctl -w kern.pong_brightness=1024 >/dev/null && w 2 || { echo "$(date '+%F %T') mode 2 not reached ($(sysctl -n kern.pong_panel_state))" >> $LOG; exit 0; }
fi
# Refused until the first brightness is on the panel
i=0; until sysctl -w kern.pong_panel_ui=1 >/dev/null 2>&1 || [ $i -ge 20 ]; do sleep 0.5; i=$((i+1)); done; sleep 2
echo "$(date '+%F %T') ui_ready=$(sysctl -n kern.pong_panel_ui_ready) dbv=$(sysctl -n kern.pong_panel_dbv)" >> $LOG
