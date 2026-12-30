#!/bin/sh
# An almost empty battery: shut macOS down properly instead of letting the phone die in the middle of a write. A Mac's own controller does this,
# this phone has none. From root's crontab, every minute. Two readings in a row must agree: 1 % or less, no cable, and a voltage that fits.
# It also keeps the level for the next start (Adsp/Control.c, early_battery): macOS wants to know of a battery before the sound processor runs.
# Pause: /private/var/tmp/pong-battery-empty.pause
: "${RUN:=/private/var/run}" "${TMP:=/private/var/tmp}" "${SYSCTL:=/usr/sbin/sysctl}" "${OFF:=/sbin/shutdown}" "${LOG:=/usr/bin/logger}" "${KEEP:=/private/var/root/.pong-adsp/battery}"
seen=$RUN/pong-battery-empty
[ -e "$TMP/pong-battery-empty.pause" ] && exit 0
text=$($SYSCTL -n kern.pong_battery 2>/dev/null) || text=''
percent='' mv='' usb=''
for word in $text; do
  case $word in
    capacity=*%) percent=${word#capacity=}; percent=${percent%\%};;
    voltage=*mV) mv=${word#voltage=}; mv=${mv%mV};;
    usb_online=*) usb=${word#usb_online=};;
  esac
done
# No answer, or one that is not a plain number: nothing is known, nothing is done.
case "x$percent$mv$usb" in *[!0-9x]*) rm -f "$seen"; exit 0;; esac
if [ -n "$percent" ] && level=$(printf %03d "$percent") && [ "$(cat "$KEEP" 2>/dev/null)" != "$level" ]; then
  (umask 077; echo "$level" >"$KEEP.new") && mv -f "$KEEP.new" "$KEEP"
fi
[ -n "$percent" ] && [ -n "$mv" ] && [ "$usb" = 0 ] && [ "$percent" -le 1 ] && [ "$mv" -ge 2500 ] && [ "$mv" -le 3650 ] || { rm -f "$seen"; exit 0; }
[ -e "$seen" ] || { : >"$seen"; $LOG "pong: battery at $percent %, $mv mV: shutting down in a minute without a cable"; exit 0; }
rm -f "$seen"
$LOG "pong: battery at $percent %, $mv mV: shutting down"
exec $OFF -h now
