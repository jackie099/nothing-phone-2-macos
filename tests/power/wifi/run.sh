#!/bin/bash
# wifi/run.sh: joins and leaves, mixed WPA/WPA2 networks, received aggregates, waits under load, link counters, key renewal, and the restart after a dead firmware with
# Bluetooth's part in it. The driver as its build makes it, made-up networks and keys only. After each test, mistakes that it has to notice.
# V=1: with the log of every test.
# The driver is built from an older Linux port that is not in this repository (the build host has it in the track's folders legacy and linux).
# PONG_WIFI_REF is the folder with both, by default notes/astra-wifi2/ref beside the main checkout of this repository.
set -uo pipefail; renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); wifi=$(cd "$here/../../../image/package/Wifi" && pwd)
common=$(cd "$here" && cd "$(git rev-parse --git-common-dir)" && pwd)
ref=${PONG_WIFI_REF:-$common/../../notes/astra-wifi2/ref}; l=$ref/legacy; i=$ref/linux/include
[[ -f $l/src/nw_sta.c && -f $i/net/mac80211.h ]] || { echo "FAILED  no Linux sources in $ref (PONG_WIFI_REF)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/pong-wifi.XXXXXX"); trap 'rm -rf "$work"' EXIT; bad=0
mkdir -p "$work"/jobs "$work"/pinned/{net,linux/soc/qcom,uapi/linux}; cp -R "$wifi" "$work/wifi"

# The same headers as build-pong-ath11k.py takes from Linux
for h in linux/mhi.h linux/ieee80211.h linux/soc/qcom/qmi.h net/cfg80211.h net/regulatory.h net/codel.h net/ieee80211_radiotap.h; do ln -s "$i/$h" "$work/pinned/$h"; done
ln -s "$i"/linux/ieee80211-*.h "$i"/uapi/linux/{nl80211,rfkill}.h "$work/pinned/linux/"; ln -s "$i/uapi/linux/rfkill.h" "$work/pinned/uapi/linux/"
ln -s "$i/net/mac80211.h" "$work/pinned/net/mac80211.real.h"
python3 -I "$here/station.py" "$work" "$l/src/nw_sta.c" || exit 1

# job NAME COMMAND...: noted down. go: all of them, four at once, results in order.
jobs=0
job() { jobs=$((jobs+1)); local f; f=$work/jobs/$(printf %03d $jobs); echo "$1" >"$f.name"; shift; printf '%q ' "$@" >"$f"; }
one() { local f=$work/jobs/$1; mkdir "$f.dir"; dir=$f.dir; if eval "$(cat "$f")" >"$f.log" 2>&1; then echo ok >"$f.is"; else echo no >"$f.is"; fi; }
go() {
  local f
  (cd "$work/jobs" && ls | grep -E '^[0-9]+$') | xargs -P 4 -I @ bash -c 'one @'
  for f in "$work"/jobs/???; do
    if [[ $(cat "$f.is" 2>/dev/null) == ok ]]; then echo "ok      wifi, $(cat "$f.name"): $(tail -1 "$f.log" | cut -c1-150)"; [[ -z ${V:-} ]] || cat "$f.log"
    else echo "FAILED  wifi, $(cat "$f.name")"; tail -25 "$f.log"; bad=1; fi
  done
  rm -rf "$work"/jobs/*
}
timed() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }
unnoticed() { echo "not noticed"; return 1; }
changed() { ! cmp -s "$1" "$2" || { echo "nothing changed"; return 1; }; }

compile() { local d=$1; shift; clang -std=gnu11 -w -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  -include lx_pci.h -I "$l/shim/include" -I "$l/include" -I "$work/pinned" -I "$l/src" -I "$d" -I "$work" -I "$work/wifi/drivers/PongWifi/ath11k" "$@"; }
station() { compile "$1" "$here/$2_test.c" "$here/stubs.c" "$l"/src/{nw_crypto,nw_mac80211,nw_net}.c "$l/shim/src/lx_rt.c" -o "$1/$2"; }
runtime() { compile "$1" -I "$work/wifi/drivers/PongWifi/ath11k/compat" "$here/wait_test.c" "$1/lx_rt_pong.c" "$l/src/nw_net.c" -o "$1/wait"; }
counters() { compile "$1" "$here/count_test.c" "$l/src/nw_net.c" "$l/shim/src/lx_rt.c" -o "$1/count"; }
# The dispatcher (Worker.h), Restart.h, Air and Bluetooth's thread; $1/wifi has the sources
restart() { python3 -I "$here/pieces.py" "$1/wifi" "$1" && clang++ -std=gnu++20 -g -O1 -Wall -Wno-unused -Wno-format-security -fsanitize=undefined -fno-sanitize-recover=undefined \
  -I "$1" -I "$1/wifi/drivers/PongWifi" -I "$l/include" "$here/restart_test.cpp" -o "$1/restart"; }
# The real Linux parts, every variable in one section as in the build, for a new life after one that was broken off
second() { local o; for o in "$here/second_life.c" "$here/stubs.c" "$l"/src/{nw_crypto,nw_mac80211,nw_net}.c "$work/lx_rt_pong.c"; do
    clang -std=gnu11 -w -g0 -O1 ${3--fno-common -fno-zero-initialized-in-bss} -include lx_pci.h -I "$l/shim/include" -I "$l/include" -I "$work/pinned" -I "$l/src" -I "$work" \
      -I "$work/wifi/drivers/PongWifi/ath11k" -I "$work/wifi/drivers/PongWifi/ath11k/compat" -c "$o" -o "$1/$(basename "$o" .c).o" || return 1; done
  python3 -I "$here/section.py" "$work/wifi/scripts/build-pong-ath11k.py" "$1"/{second_life,stubs,nw_crypto,nw_mac80211,nw_net,lx_rt_pong}.o || return 1
  clang -g -O1 $2 "$here/second_main.c" "$1"/{second_life,stubs,nw_crypto,nw_mac80211,nw_net,lx_rt_pong}.o -o "$1/second"; }

# wrong TEST CHANGE: the station with a mistake. stuck: the dispatcher. broken SCENARIO FILE CHANGE: the restart. The change is for perl.
wrong() { local t=${1:-agg}; cp "$work"/{nw_sta_pong.c,harness.inc,join.inc} "$dir/"; perl -0pi -e "$2" "$dir/nw_sta_pong.c"
  changed "$work/nw_sta_pong.c" "$dir/nw_sta_pong.c" && station "$dir" $t || return 1
  if timed 100 "$dir/$t" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|ERROR\|runtime error' "$dir/log" | head -1)"; fi; }
stuck() { cp "$work"/{limit.inc,lx_rt_pong.c} "$dir/"; perl -0pi -e "$1" "$dir/lx_rt_pong.c"; changed "$work/lx_rt_pong.c" "$dir/lx_rt_pong.c" && runtime "$dir" || return 1
  if timed 100 "$dir/wait" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a FAIL "$dir/log" | head -1)"; fi; }
broken() { local f=wifi/drivers/PongWifi/$2; cp -R "$work/wifi" "$dir/wifi"; perl -0pi -e "$3" "$dir/$f"; changed "$work/$f" "$dir/$f" && restart "$dir" || return 1
  if timed 60 "$dir/restart" $1 >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|runtime error' "$dir/log" | head -1)"; fi; }
lives() { timed 300 "$work/second" "$1" 2>&1 >/dev/null | tee "$dir/lives" >&2; head -1 "$dir/lives"; grep -q "PASS .* lives" "$dir/lives"; }
forgetful() { second "$dir" -DFORGETFUL || return 1; if timed 60 "$dir/second" 6 >"$dir/lives" 2>&1; then unnoticed; else echo "noticed, code $?: $(grep -a FAIL "$dir/lives" | head -1)"; fi; }
stray() { if second "$dir" "" "-fno-common" 2>"$dir/err"; then unnoticed; else grep "a restart would not reset" "$dir/err"; fi; }
export here work l i; export -f one timed unnoticed changed compile station runtime counters restart second wrong stuck broken lives forgetful stray

job "station, build" station "$work" agg; job "joins, build" station "$work" join; job "key renewal, build" station "$work" rekey
job "waits, build" runtime "$work"; job "counters, build" counters "$work"; job "restart, build" restart "$work"; job "second life, build" second "$work" ""
go; [[ $bad == 0 ]] || exit 1
job "aggregates" "$work/agg"; job "joins and leaves" "$work/join"; job "waits under load" timed 100 "$work/wait"; job "key renewal" "$work/rekey"
job "counters" "$work/count"; job "second life" lives 24
for t in $("$work/restart"); do job "$t" timed 60 "$work/restart" $t; done
job "wrong: rates after the interface starts" wrong join 's/  tell_rates\(\); join_begins\(\);\n  r = add_station\(\);/  join_begins();\n  r = add_station(); tell_rates();/'
job "wrong: rates not told" wrong join 's/  tell_rates\(\);/ /'
job "wrong: down before the station goes" wrong join 's/!\(nw_wifi_fix & 8\)/1/'
job "wrong: goodbye to one who ended it" wrong join 's/\|\|C\.gone//'
job "wrong: goodbye before the association" wrong join 's/(nw_wifi_fix&16\))\|\|!g_vif->cfg\.assoc/$1/'
job "wrong: goodbye left in the queue" wrong join 's/goodbyes\+\+;tx_frame\(skb\);\n  g_ops->flush[^\n]*\n/goodbyes++;tx_frame(skb);\n/'
job "wrong: channel of the reception" wrong join 's/  return own;/  return heard;/'
job "wrong: a disabled channel" wrong join 's/!ch\|\|\(ch->flags&IEEE80211_CHAN_DISABLED\)/!ch/'
job "wrong: strength from beside" wrong join 's/  if \(b\.freq != st->freq/  if (0/'
job "wrong: every join a ghost" wrong join 's/__atomic_exchange_n\(&nw_wifi_ghost,0u,__ATOMIC_ACQ_REL\)/nw_wifi_ghost/'
job "wrong: MIC keys as they come" wrong rekey 's/memcpy\(kc->key \+ 16, key \+ 24, 8\); memcpy\(kc->key \+ 24, key \+ 16, 8\);//'
job "wrong: a TKIP key as CCMP" wrong rekey 's/kc->cipher = WLAN_CIPHER_SUITE_TKIP;//'
job "wrong: TKIP numbers as CCMP" wrong rekey 's/int tkip=group_tkip\(\);/int tkip=0;/'
job "wrong: always asks for CCMP" wrong rekey 's/if \(group_tkip\(\)\) out\[7\] = 2;//'
job "wrong: half a group key" wrong rekey 's/C\.gtk_len=group_len\(\)/C.gtk_len=16/'
job "wrong: a key of either length" wrong rekey 's/sz!=6\+group_len\(\)/(sz!=22\&\&sz!=38)/'
job "wrong: broadcasts in any cipher" wrong rekey 's/ \|\| \(p\[5\]!=4 && p\[5\]!=2\)//'
job "wrong: our own frames in TKIP" wrong rekey 's/if \(!ccmp \|\| !psk\)/if (!psk)/'
job "wrong: short action frames" wrong "" 's/if\(n<2\)\{ba_counts\[BaBad\]\+\+;return;\}//'
job "wrong: no answer" wrong "" 's/  back_frame\(body,sizeof body\);\n\}\n(\/\* An action)/}\n$1/'
job "wrong: old window not closed" wrong "" 's/      ba_stop\(tid,0\);\n      struct/      struct/'
job "wrong: repeated request starts anew" wrong "" 's/C\.ba\[tid\]\.on&&C\.ba\[tid\]\.token==b\[2\]/0/'
job "wrong: refused, but agreed" wrong "" 's/if\(g_ops->ampdu_action\(g_hw,g_vif,&params\)\)ba_counts\[BaRefused\]\+\+;\n      else\{/g_ops->ampdu_action(g_hw,g_vif,&params);{/'
job "wrong: any size" wrong "" 's/!asked\|\|asked>limit\?limit:asked/asked/'
job "wrong: any class" wrong "" 's/tid<ARRAY_SIZE\(C\.ba\)&&C\.sta/C.sta/'
job "wrong: stays agreed with a new key" wrong "" 's/    ba_stop_all\(1\);\n//'
job "wrong: a leave with open windows" wrong "" 's/    ba_stop_all\(0\);\n//'
job "wrong: switch only for new requests" wrong "" 's/ba_tick\(\); pairwise/pairwise/'
job "wrong: short requests" wrong "" 's/if\(n<\(b\[1\]==WLAN_ACTION_DELBA\?6:9\)\)/if(0)/'
job "wrong: a wait stops at a full queue" stuck 's/if \(own\) break;/break;/'
job "wrong: the round does not stop" stuck 's/if \(own\) break;//'
job "wrong: a wait looks as rarely as a quiet link" stuck 's/own\?PongWifiPollMs\(\):1/PongWifiPollMs()/'
job "wrong: does not look at the pins" broken btStays Restart.h 's/bool dark\(\)\{return [^\n]*/bool dark(){return true;}/'
job "wrong: does not wait for Bluetooth" broken btStarts Restart.h 's/lease\.held&&dark/dark/;s/pad\(80\)\|pad\(81\)/pad(80)/'
job "wrong: starts in a sleep" broken systemSleeps Restart.h 's/while\(counter\(&asleep\)\|\|/while(/'
job "wrong: a sleep counts as a fault" broken systemSleeps Restart.h 's/  \+\+sleeps;/  ++sleeps;++restarts;/'
job "wrong: the heap stays" broken systemSleeps Restart.h 's/freeWholeHeap\(\)/heapBytes/'
job "wrong: sleeps before the goodbye" broken systemSleeps Worker.h 's/  for\(unsigned ms=0;ms<1500[^\n]*//'
job "wrong: starts with the old route" broken routeStays Restart.h 's/ if\(liveRoute&&!wifiRoute\(false\)\)[^\n]*//'
job "wrong: starts with the screen off" broken screenOff Restart.h 's/now\(\)<from\|\|[^\n]*\{\n/now()<from){\n/'
job "wrong: without a limit" broken stops Restart.h 's/&&restarts<counter\(&pong_wifi_restart\)//;s/&&restarts<MostRestarts//;s/RestartSeconds\[restarts\+\+\]/RestartSeconds[restarts++%3]/;s/RestartSeconds\[restarts-1\]/RestartSeconds[(restarts-1)%3]/'
job "wrong: Linux not put back" broken stops Restart.h 's/ memcpy\(pong11_begin,linuxFirst,linuxBytes\(\)\);//'
job "wrong: switches forgotten" broken stops Restart.h 's/ for\([^\n]*__atomic_store_n\(kept\[i\][^\n]*//'
job "wrong: another try with a bad route" broken route Worker.h 's/&&counter\(&phase\)!=2//'
job "wrong: a stuck pin" broken pinStays Worker.h 's/failed=true;again=false;/failed=true;/;'
job "wrong: Bluetooth's thread ends" broken stops BtWorker.h 's/ended\(\) \|\| \(rc!=ECANCELED/stopped() || (rc!=ECANCELED/'
job "wrong: Bluetooth stays on" broken stops BtUart.h 's/ \|\| w==Restarting//'
job "wrong: accepts joins in the pause" broken stops Air.h 's/ if\(v\.away\)return EBUSY;\n//'
job "wrong: power comes back by itself" broken powerOff AirWorker.h 's/if\(first\)view\.on=true/view.on=true/'
job "wrong: off in the pause drops the next link" broken powerTwice Air.h 's/ && !v\.away//'
job "wrong: a scan without an answer" broken askedBefore AirWorker.h 's/ if\(waiting\)post\(10\);//'
job "wrong: no news for macOS" broken stops AirWorker.h 's/background=nativeJoin=selectionClosed=false;\n notices=0;/background=nativeJoin=false;/'
job "wrong: nothing put back" forgetful; job "wrong: variables outside the section" stray
go; exit $bad
