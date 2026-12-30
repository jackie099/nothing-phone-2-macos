#!/bin/bash
# phone/pong-battery-empty.sh with made-up readings: it shuts down after two bad ones in a row, and never otherwise.
set -u
script=$1; d=$(mktemp -d "${TMPDIR:-/tmp}/pong-empty.XXXXXX"); trap 'rm -rf "$d"' EXIT; n=0
printf '#!/bin/sh\n[ -s %s/text ] || exit 1\ncat %s/text\n' "$d" "$d" >"$d/sysctl"; printf '#!/bin/sh\necho "$@" >>%s/off\n' "$d" >"$d/shutdown"; printf '#!/bin/sh\n' >"$d/logger"; chmod 755 "$d"/*
say() { printf 'adsp=5 bytes=20300680/20300680 seq=40 capacity=%s voltage=%s current=-300mA temp_centiC=3600 status=discharging usb_online=%s slave=0x6 raw_uA=0\n' "$@" >"$d/text"; }
run() { RUN=$d TMP=$d SYSCTL=$d/sysctl OFF=$d/shutdown LOG=$d/logger KEEP=$d/level /bin/sh "$script"; }
want() {  # shutdowns so far, what
  local have; have=$(cat "$d/off" 2>/dev/null | wc -l | tr -d ' '); n=$((n + 1)); [[ $have = "$1" ]] || { echo "WRONG: $2: $have shutdowns, not $1"; exit 1; }
}
say 1% 3400mV 0; run; want 0 "one reading"; run; want 1 "two readings"; [[ $(cat "$d/off") = "-h now" ]] || { echo "WRONG: $(cat "$d/off")"; exit 1; }
run; want 1 "it starts anew"; say 1% 3400mV 1; run; say 1% 3400mV 0; run; want 1 "a cable in between"; say 2% 3400mV 0; run; run; run; want 1 "2 %"
say 0% 4100mV 0; run; run; run; want 1 "0 % that the voltage does not fit"; say 0% 0mV 0; run; run; want 1 "no voltage"
say 1% 3400mV 1; run; run; want 1 "on the cable"; : >"$d/text"; run; run; want 1 "no answer"; echo "adsp=2" >"$d/text"; run; run; want 1 "half an answer"
say -1% 3400mV 0; run; run; want 1 "a negative number"; say 1% 3400mV 0; run; : >"$d/text"; run; say 1% 3400mV 0; run; want 1 "no answer in between"; run; want 2 "two in a row again"
: >"$d/pong-battery-empty.pause"; say 0% 3300mV 0; run; run; run; want 2 "paused"; rm "$d/pong-battery-empty.pause"; run; run; want 3 "0 %"
kept() { say "$1" 4100mV 1; run; n=$((n + 1)); [[ $(cat "$d/level") = "$2" && $(wc -c <"$d/level") -eq 4 && $(stat -f %Lp "$d/level") = 600 ]] || { echo "WRONG: kept $(cat "$d/level"), not $2"; exit 1; }; }
kept 100% 100; kept 87% 087; kept 8% 008; : >"$d/text"; run; [[ $(cat "$d/level") = 008 ]] || { echo "WRONG: no answer, yet a new level"; exit 1; }
echo "$n cases"
