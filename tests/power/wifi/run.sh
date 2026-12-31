#!/bin/bash
# wifi/run.sh: joins and leaves, mixed WPA/WPA2 networks, received aggregates, waits under load, link counters, key renewal, and the restart after a dead firmware with
# Bluetooth's part in it, WPA3 with its sums and protected management frames, and AWDL (kern.pong_awdl) from the worker's calls to the radio's commands. The driver as its build makes it, made-up networks and keys only. After each test, mistakes that it has to notice.
# V=1: with the log of every test.
# The driver is built from an older Linux port that is not in this repository (the build host has it in the track's folders legacy and linux).
# PONG_WIFI_REF is the folder with both, by default notes/astra-wifi2/ref beside the main checkout of this repository.
set -uo pipefail; renice -n 15 $$ >/dev/null
here=$(cd "$(dirname "$0")" && pwd); wifi=$(cd "$here/../../../image/package/Wifi" && pwd)
common=$(cd "$here" && cd "$(git rev-parse --git-common-dir)" && pwd)
ref=${PONG_WIFI_REF:-$common/../../notes/astra-wifi2/ref}; l=$ref/legacy; i=$ref/linux/include
[[ -f $l/src/nw_sta.c && -f $l/awdl/src/nw_awdl_bridge.c && -f $i/net/mac80211.h ]] || { echo "FAILED  no Linux sources in $ref (PONG_WIFI_REF)"; exit 1; }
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
# sae is the test that has the real sums of WPA3; $3: the folder of the driver with them
sums() { clang++ -std=gnu++20 -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -I "$1" "${@:2}"; }
station() { local o=; if [[ $2 == sae ]]; then o=$1/Sae.o; sums "$work/wifi/drivers/PongWifi" -c "$work/wifi/drivers/PongWifi/Sae.cpp" -o "$o" || return 1; fi
  compile "$1" "$here/$2_test.c" "$here/stubs.c" $o "$l"/src/{nw_crypto,nw_mac80211,nw_net}.c "$l/shim/src/lx_rt.c" -o "$1/$2"; }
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

# AWDL. first: ath11k and the bridge as the build makes them, every object. again FILE: only that one, for a mistake in it.
awdl_first() { mkdir -p "$1/gen" "$1/o"; python3 -I "$here/sources.py" "$1/wifi/scripts/build-pong-ath11k.py" "$ref/linux" "$l" "$1/gen" || return 1; local f
  for f in "$here/awdl_test.c" "$1"/gen/ath11k/{core,mac,wmi,hw,hal,hal_rx,reg,dp,peer,p2p,dbring}.c "$1"/gen/{nw_awdl_bridge_pong,nw_mac80211_pong,lx_rt_pong}.c "$l"/awdl/src/{nw_awdl_proto,nw_p2p_awdl}.c "$l/src/nw_net.c" "$1"/wifi/drivers/PongWifi/{ath11k/Awdl.c,Awdl.cpp}; do awdl_one "$1" "$f" || return 1; done
  awdl_link "$1"; }
awdl_one() { local d=$1/wifi/drivers/PongWifi a=$l/awdl s="-g -O1 -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
  if [[ $2 == *.cpp ]]; then clang++ -std=gnu++20 -Wall -Wextra -Werror $s -I "$here/awdl" -iquote "$d" -iquote "$a/include" -iquote "$a/board" -c "$2" -o "$1/o/$(basename "$2").o"
  else clang -std=gnu11 -w $s -iquote "$a/include" -iquote "$d/ath11k" -iquote "$d" -include PongCompat.h -I "$d/ath11k/compat" -I "$l/shim/include" -I "$l/include" -I "$1/gen/pinned" -I "$l/src" -I "$1/gen/ath11k" -I "$1/gen" -I "$ref/linux/drivers/net/wireless/ath" -c "$2" -o "$1/o/$(basename "$2").o"; fi; }
# What of ath11k the test does not make up stops it when it is called.
awdl_link() { (printf '#include <stdio.h>\n#include <stdlib.h>\n'; comm -23 <(nm -ju "$1"/o/*.o | grep '^_\(ath11k\|nw\|pong\)_' | sort -u) <(nm -jgU "$1"/o/*.o | sort -u) | sed 's/^_\(.*\)/void \1(void) { puts("FAIL \1() is not made up"); abort(); }/') >"$1/rest.c"
  clang -w -c "$1/rest.c" -o "$1/rest.o" && clang++ -fsanitize=address,undefined "$1"/o/*.o "$1/rest.o" -o "$1/awdl"; }
shared() { clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -I "$l/awdl/include" "$l/awdl/tests/$1_test.c" "$l"/awdl/src/{nw_p2p_awdl,nw_awdl_proto}.c -o "$dir/t" && "$dir/t"; }
# spoiled FILE CHANGE: AWDL with a mistake
spoiled() { cp -R "$work/first/." "$dir/"; local f=$dir/$1; [[ -f $f ]] || return 1; perl -0pi -e "$2" "$f"; changed "$work/first/$1" "$f" || return 1; [[ $1 != */dp_rx.c ]] || f=$here/awdl_test.c
  awdl_one "$dir" "$f" && awdl_link "$dir" || return 1
  if timed 100 "$dir/awdl" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|ERROR\|runtime error' "$dir/log" | head -1)"; fi; }

# The sums of WPA3 against vectors of others and an access point written in Python. miscalculated FILE CHANGE: with a mistake.
roots='-DPONG_SAE_ROOT()=({extern unsigned roots;++roots;})'
maths() { sums "$1" "$roots" "$here/sae_maths.cpp" "$1/Sae.cpp" -o "$2/maths" && timed 200 python3 -I "$here/sae_maths.py" "$2/maths" ${3:-60}; }
miscalculated() { mkdir "$dir/s"; cp "$work"/wifi/drivers/PongWifi/{Sae.cpp,Sae.h,Opd2515Sae.h} "$dir/s/"; perl -0pi -e "$2" "$dir/s/$1"; changed "$work/wifi/drivers/PongWifi/$1" "$dir/s/$1" || return 1
  sums "$dir/s" "$roots" -Wno-unused -Wno-unused-parameter "$here/sae_maths.cpp" "$dir/s/Sae.cpp" -o "$dir/t" || return 1
  if timed 200 python3 -I "$here/sae_maths.py" "$dir/t" 60 >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|Error\|ERROR' "$dir/log" | tail -1)"; fi; }

# wrong TEST CHANGE: the station with a mistake. stuck: the dispatcher. broken SCENARIO FILE CHANGE: the restart. The change is for perl.
wrong() { local t=${1:-agg}; cp "$work"/{nw_sta_pong.c,harness.inc,join.inc,sae.inc} "$dir/"; perl -0pi -e "$2" "$dir/nw_sta_pong.c"
  changed "$work/nw_sta_pong.c" "$dir/nw_sta_pong.c" && station "$dir" $t || return 1
  if timed 100 "$dir/$t" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|ERROR\|runtime error' "$dir/log" | head -1)"; fi; }
miscounted() { mkdir -p "$dir/a/b"; cp "$work/wifi/drivers/PongWifi/LinkNow.h" "$dir/a/"; cp "$work/wifi/drivers/PongWifi/ath11k/LinkCount.c" "$dir/a/b/"; perl -0pi -e "$1" "$dir/a/b/LinkCount.c"
  changed "$work/wifi/drivers/PongWifi/ath11k/LinkCount.c" "$dir/a/b/LinkCount.c" && counters "$dir/a/b" || return 1
  if timed 60 "$dir/a/b/count" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a FAIL "$dir/log" | head -1)"; fi; }
stuck() { cp "$work"/{limit.inc,lx_rt_pong.c} "$dir/"; perl -0pi -e "$1" "$dir/lx_rt_pong.c"; changed "$work/lx_rt_pong.c" "$dir/lx_rt_pong.c" && runtime "$dir" || return 1
  if timed 100 "$dir/wait" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a FAIL "$dir/log" | head -1)"; fi; }
broken() { local f=wifi/drivers/PongWifi/$2; cp -R "$work/wifi" "$dir/wifi"; perl -0pi -e "$3" "$dir/$f"; changed "$work/$f" "$dir/$f" && restart "$dir" || return 1
  if timed 60 "$dir/restart" $1 >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|runtime error' "$dir/log" | head -1)"; fi; }
sending() { grep -v '^#include' "$1" >"$2/ScanNet.inc" && clang++ -std=gnu++20 -O1 -g -Wall ${3:--Werror} -fsanitize=address,undefined -fno-sanitize-recover=undefined -I "$2" "$here/send_test.cpp" -o "$2/send"; }
unfair() { cp "$work/wifi/drivers/PongWifi/ScanNet.cpp" "$dir/a.cpp"; perl -0pi -e "$1" "$dir/a.cpp"; changed "$work/wifi/drivers/PongWifi/ScanNet.cpp" "$dir/a.cpp" && sending "$dir/a.cpp" "$dir" -w || return 1
  if timed 60 "$dir/send" >"$dir/log" 2>&1; then unnoticed; else echo "noticed: $(grep -a 'FAIL\|ERROR' "$dir/log" | head -1)"; fi; }
lives() { timed 300 "$work/second" "$1" 2>&1 >/dev/null | tee "$dir/lives" >&2; head -1 "$dir/lives"; grep -q "PASS .* lives" "$dir/lives"; }
forgetful() { second "$dir" -DFORGETFUL || return 1; if timed 60 "$dir/second" 6 >"$dir/lives" 2>&1; then unnoticed; else echo "noticed, code $?: $(grep -a FAIL "$dir/lives" | head -1)"; fi; }
rules() { clang++ -std=gnu++20 -O1 -g -Wall -fsanitize=address,undefined -fno-sanitize-recover=undefined -I "$work/wifi/drivers/PongWifi" "$here/watch_rules.cpp" -o "$dir/t" && "$dir/t"; }
stray() { if second "$dir" "" "-fno-common" 2>"$dir/err"; then unnoticed; else grep "a restart would not reset" "$dir/err"; fi; }
export here work ref l i roots; export -f sums maths miscalculated awdl_first awdl_one awdl_link shared spoiled one timed unnoticed changed compile station runtime counters restart second wrong miscounted stuck broken sending unfair lives forgetful stray rules

job "station, build" station "$work" agg; job "joins, build" station "$work" join; job "key renewal, build" station "$work" rekey; job "WPA3, build" station "$work" sae
job "waits, build" runtime "$work"; job "counters, build" counters "$work"; job "sending, build" sending "$work/wifi/drivers/PongWifi/ScanNet.cpp" "$work"; job "restart, build" restart "$work"; job "second life, build" second "$work" ""
mkdir "$work/first" && cp -R "$wifi" "$work/first/wifi"; job "AWDL, build" awdl_first "$work/first"
go; [[ $bad == 0 ]] || exit 1
job "aggregates" "$work/agg"; job "joins and leaves" "$work/join"; job "waits under load" timed 100 "$work/wait"; job "key renewal" "$work/rekey"; job "WPA3" timed 100 "$work/sae"; job "WPA3, sums" maths "$work/wifi/drivers/PongWifi" "$work" 120
job "counters" "$work/count"; job "sending" "$work/send"; job "second life" lives 24; job "rules of the watch" rules
job "AWDL" timed 100 "$work/first/awdl"; job "AWDL, shared interface tests" shared p2p_awdl; job "AWDL, shared protocol tests" shared awdl_proto
for t in $("$work/restart"); do job "$t" timed 60 "$work/restart" $t; done
job "wrong: rates after the interface starts" wrong join 's/  tell_rates\(\); (.*)\n  r = add_station\(\);/  $1\n  r = add_station(); tell_rates();/'
job "wrong: rates not told" wrong join 's/  tell_rates\(\);/ /'
job "wrong: down before the station goes" wrong join 's/!\(nw_wifi_fix & 8\)/1/'
job "wrong: goodbye to one who ended it" wrong join 's/\|\|C\.gone//'
job "wrong: goodbye before the association" wrong join 's/(nw_wifi_fix&16\))\|\|!g_vif->cfg\.assoc/$1/'
job "wrong: goodbye left in the queue" wrong join 's/goodbyes\+\+;tx_frame\(skb\);\n  g_ops->flush[^\n]*\n/goodbyes++;tx_frame(skb);\n/'
job "wrong: channel of the reception" wrong join 's/  return own;/  return heard;/'
job "wrong: a disabled channel" wrong join 's/!ch\|\|\(ch->flags&IEEE80211_CHAN_DISABLED\)/!ch/'
job "wrong: strength from beside" wrong join 's/  if \(b\.freq != st->freq/  if (0/'
job "wrong: every join a ghost" wrong join 's/__atomic_exchange_n\(&nw_wifi_ghost,0u,__ATOMIC_ACQ_REL\)/nw_wifi_ghost/'
job "wrong: hears nobody while connected" wrong join 's/C\.state<NW_STA_AUTH\|\|g_scan_running/C.state<NW_STA_AUTH/'
job "wrong: keeps everybody it hears" wrong join 's/if\(C\.state<NW_STA_AUTH\|\|g_scan_running\)note_bss/note_bss/'
job "wrong: one antenna" wrong join 's/ \| IEEE80211_HT_CAP_SM_PS\)/)/'
job "wrong: the rules of the network before" wrong join 's/rules_begin\(\); join_begins/join_begins/'
job "wrong: voice and video changed places" wrong join 's/IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_VI, IEEE80211_AC_VO \};   /IEEE80211_AC_BE, IEEE80211_AC_BK, IEEE80211_AC_VO, IEEE80211_AC_VI };   /'
job "wrong: rules that make no sense" wrong join 's/if \(seen != 15\) \{ closed/if (0) { closed/'
job "wrong: does not ask, sends all the same" wrong join 's/while \(rules\.closed/while (0 \&\& rules.closed/'
job "wrong: all packets alike" wrong join 's/skb->priority = number_of\(\);//'
job "wrong: deaf to new rules" wrong join 's/rules_beacon\(skb->data\+24,skb->len-24\);//'
job "wrong: does not warn old devices" wrong join 's/b->use_cts_prot = warn;//'
job "wrong: Wi-Fi 6, whatever it asks" wrong join 's/asked && !\(he_enough/0 \&\& !(he_enough/'
job "wrong: Wi-Fi 6, wider than the network" wrong join 's/  if \(!wide\) \{\n    e\.phy/  if (0) {\n    e.phy/'
job "wrong: Wi-Fi 6, sending for receiving" wrong join 's/he_both\(m->rx_mcs_80, o->tx_mcs_80\)/he_both(m->rx_mcs_80, o->rx_mcs_80)/'
job "wrong: Wi-Fi 6, refused, all the same" wrong join 's/if \(he\.own && !more_of/if (0 \&\& !more_of/'
job "wrong: Wi-Fi 6 of the network before" wrong join 's/note_ap\(\); he_begin\(\);/note_ap(); if (find_ie(C.ap.ie, C.ap.ie_len, 191)) he_begin();/'
job "wrong: Wi-Fi 6, padding it does not have" wrong join 's/\(end == maps \|\| end < maps \+ [^;]*?phy_cap_info\)\)\)\) return;/0)) return;/'
job "wrong: more than the radio can do" unfair 's/if\(has>=share\)/if(0)/; s/share-has<budget\?share-has:budget/budget/'
job "wrong: the same room for a slow radio" unfair 's/pong_wifi_room=\(pong_wifi_room\+/pong_wifi_room+0*(pong_wifi_room+/'
job "wrong: rate of an idle radio" unfair 's/else if\(budget\)measuring=false;/else if(budget)measuring=true;/'
job "wrong: waits for ever" unfair 's/\|\|now-moved>250\*Ms//'
job "wrong: no limit after a quiet time" unfair 's/done!=finished\|\|!has/done!=finished/'
job "wrong: background before the usual" unfair 's/kinds\[\]=\{MBUF_TC_VO,MBUF_TC_VI,MBUF_TC_BK,MBUF_TC_BE,MBUF_TC_BK\}/kinds[]={MBUF_TC_VO,MBUF_TC_VI,MBUF_TC_BE,MBUF_TC_BK,MBUF_TC_BE}/'
job "wrong: voice waits" unfair 's/step<2\?2\*all:all/all/'
job "wrong: packets of the network before" unfair 's/ pong_wifi_flush\(\);   .*\n/\n/'
job "wrong: the list with the packet" unfair 's/   mbuf_setnextpkt\(p,nullptr\);\n//'
job "wrong: no key is no password" broken withoutPassword Air.h 's/if\(upper \|\| a->cipher\)return EOPNOTSUPP;//'
job "wrong: half the authentication" broken withoutPassword Air.h 's/n==592\?word\(p\+8\)&0xffff:word\(p\+12\)/word(p+8)\&0/'
job "wrong: the open one instead" wrong join 's/!\(b->caps&WLAN_CAPABILITY_PRIVACY\) != !g_join\.has_pass \|\| /0 || /'
job "wrong: open, but with RSN" wrong join 's/\|\| \(!g_join\.has_pass && find_rsn\(b->ie,b->ie_len\)\)//'
job "wrong: no password is an open one" wrong join 's/\(raw == 2 \? pass \|\| plen : !pass \|\| plen > 63 \|\| plen < 8\)/(pass \&\& (plen > 63 || plen < 8))/'
job "wrong: takes what comes in the clear" wrong join 's/C\.secure\?decrypted&&\(st->flag&RX_FLAG_PN_VALIDATED\)&&!memcmp\(e,g_vif->addr,6\):\s*!decrypted&&open_frame\(e\)/open_frame(e)/'
job "wrong: hears itself" wrong join 's/&&memcmp\(e\+6,g_vif->addr,6\)//'
job "wrong: keys in an open network" wrong join 's/if\(!C\.secure\|\|/if(/'
job "wrong: sends without the key" wrong join 's/hw_key = C\.ptk_key/hw_key = 0/'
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
job "wrong: WPA3 where WPA2 is offered" wrong sae 's/\|\|psk\|\|end-p<2/||end-p<2/;s/C\.sae\.on = rsn_check\(rsn\) != 0/C.sae.on = !sae_check(rsn)/'
job "wrong: WPA3 before WPA2 of the same name" wrong sae 's/return !rsn_check\(e\)\?2:/return !rsn_check(e)?1:/;s/!sae_check\(e\)\?1:0/!sae_check(e)?2:0/'
job "wrong: WPA3 with a derived key" wrong sae 's/!g_join\.raw_pmk&&!sae_check/!sae_check/'
job "wrong: WPA3 without protected goodbyes" wrong sae 's/\|\|!\(p\[0\]&0x80\)\)return -2/)return -2/'
job "wrong: WPA3, the radio not told of protection" wrong sae 's/  sta->mfp = C\.sae\.on;\n//'
job "wrong: WPA3, the hashed point unasked" wrong sae 's/C\.sae\.h2e=C\.ap\.rsnxe\[1\][^;]*;/C.sae.h2e=1;/'
job "wrong: WPA3, the hashed point not mentioned" wrong sae 's/if \(!C\.sae\.h2e\) return 0; memcpy/return 0; memcpy/'
job "wrong: WPA3, half a beacon" wrong sae 's/ie, skb->len - hdr, 0, 0, 0\);\n  if \(more/ie, len, 0, 0, 0);\n  if (more/'
job "wrong: WPA3, another beacon than in message 3" wrong sae 's/C\.sae\.on&&\*match&&C\.ap\.rsnxe\[1\]&&!more\?0:found/found/'
job "wrong: WPA3, no patience" wrong sae 's/STEP_TIMEOUT_MS:SaeAnswerMs/STEP_TIMEOUT_MS:STEP_TIMEOUT_MS/'
job "wrong: WPA3, tokens for ever" wrong sae 's/if\(\+\+C\.sae\.tokens>SaeTokens\)connect_done\(NW_RES_REJECTED\);else //'
job "wrong: WPA3, a bad commit ends it" wrong sae 's/\}else lx_log\(4,"wifi: SAE commit of no use/}else connect_done(NW_RES_REJECTED);if(0)lx_log(4,"wifi: SAE commit of no use/'
job "wrong: WPA3, a confirm before the commit" wrong sae 's/if\(step!=2\|\|!C\.sae\.confirm\)return;/if(step!=2)return;/'
job "wrong: WPA3, another password is a silence" wrong sae 's/connect_done\(NW_RES_BAD_KEY\)/connect_done(NW_RES_TIMEOUT)/'
job "wrong: WPA3, in whatever it says" wrong sae 's/int is=status\?SaeWrong:nw_sae_heard_confirm\([^;]*;/int is=SaeConfirmed;/'
job "wrong: WPA3, the exchange stays in memory" wrong sae 's/memset\(C\.sae\.room,0,sizeof C\.sae\.room\);//'
job "wrong: WPA3, does not come again" wrong sae 's/    if \(status && sae_comeback\(skb, status\)\) return;\n//'
job "wrong: WPA3, signed as WPA2" wrong sae 's/  if \(C\.sae\.on\) return nw_aes_cmac\(kck, 0, 0, p, n, mac\);\n//'
job "wrong: a goodbye in the clear" wrong sae 's/    if\(end&&skb->len>=26\)sa_doubt[^\n]*\n    return 0;/    return end;/'
job "wrong: a goodbye heard twice" wrong sae 's/  if\(pn<=C\.robust_heard\)return 0;\n//'
job "wrong: a goodbye that is not decrypted" wrong sae 's/if\(!decrypted\|\|!C\.ptk_key\|\|/if(!C.ptk_key||/'
job "wrong: a goodbye to all without proof" wrong sae 's/&&goodbye_valid\(skb\)//'
job "wrong: an old goodbye to all" wrong sae 's/  if\(n<=C\.igtk\[at\]\.pn\)return 0;\n//'
job "wrong: our goodbyes in the clear" wrong sae 's/ info->control\.hw_key = robust_out\(skb\);//'
job "wrong: action frames before the keys" wrong sae 's/if\(!C\.ptk_key\)return end;/if(!C.ptk_key)return 1;/'
job "wrong: numbers go on with a new key" wrong sae 's/  if \(pairwise\) C\.robust_sent = C\.robust_heard = 0;\n//'
job "wrong: goodbyes keep the first key" wrong sae 's/    if\(igtk\)take_igtk\(igtk\);\n    if\(group\)/    if(group)/'
job "wrong: a known key for goodbyes counts anew" wrong sae 's/  if\(C\.igtk\[at\]\.on&&!differs[^\n]*\n//'
job "wrong: any number for that key" wrong sae 's/kd\[i\+6\]<4\|\|kd\[i\+6\]>5\|\|kd\[i\+7\]/0/'
job "wrong: does not ask who forgot us" wrong sae 's/sa_doubt\(skb->data\[24\]\|skb->data\[25\]<<8\)/(void)0/'
job "wrong: takes any answer to that" wrong sae 's/&&\(u16\)\(\(b\[2\]\|b\[3\]<<8\)-C\.query\.first\)<C\.query\.asked//'
job "wrong: does not answer that question" wrong sae 's/if\(b\[1\]==WLAN_ACTION_SA_QUERY_REQUEST\)sa_query\([^;]*;/if(b[1]==WLAN_ACTION_SA_QUERY_REQUEST);/'
job "wrong: WPA3, its own commit back" miscalculated Opd2515Sae.h 's/    if \(u256Cmp\(s->peerScalar, s->ownScalar\) == 0[^\n]*\n//'
job "wrong: WPA3, a point beside the curve" miscalculated Opd2515Sae.h 's/    if \(!ecIsOnCurve\(s->peerElem\)\) return kSaeRxFailed;\n//'
job "wrong: WPA3, a scalar out of range" miscalculated Opd2515Sae.h 's/    if \(u256Cmp\(s->peerScalar, kTwo\) < 0[^\n]*\n//'
job "wrong: WPA3, ends with the first point" miscalculated Opd2515Sae.h 's/\(found \? 40u : 64u\)/(found ? 0u : 64u)/'
job "wrong: WPA3, the second root only when needed" miscalculated Opd2515Sae.h 's/const bool second = fpSqrt/const bool second = !first && fpSqrt/'
job "wrong: WPA3, the other one of two points" miscalculated Opd2515Sae.h 's/\(y\.w\[0\] & 1ULL\) != \(pwdSeed/(y.w[0] \& 1ULL) == (pwdSeed/'
job "wrong: WPA3, confirms with one number" miscalculated Sae.cpp 's/ session\(room\)->sendConfirm\+\+;\n//'
job "wrong: macOS not told of WPA3" broken withoutPassword Air.h 's/,48,49,75,76\}/}/'
job "wrong: macOS shown WPA2 instead" broken withoutPassword Air.h 's/nw_wifi_sae\(\)\?0x40://'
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
job "wrong: any frame's rate" miscounted 's/if \(type >= best\(\)\) //'
job "wrong: one stream" miscounted 's/ \* \(streams \? streams : 1\)//'
job "wrong: every channel" wrong join 's/ && looks_at\(sb->channels\[i\]\.center_freq\)//'
job "wrong: a scan of nothing" wrong join 's/  if \(!k && g_looks\.channels\) \{[^\n]*\n//'
job "wrong: one name" wrong join 's/i < g_looks\.names/i < 1/'
job "wrong: a scan empties the list" wrong join 's/if \(!looks_at\(g_bss\[i\]\.freq\) && /if (0 \&\& /'
job "wrong: old networks for ever" wrong join 's/ && lx_now_ms\(\) - g_bss\[i\]\.seen < 60000//'
job "wrong: a hidden network is not called" broken scans AirWorker.h 's/  if\(k==view\.rows\)return false;\n//'
job "wrong: asks again at once" broken scans AirWorker.h 's/up\?t:t\+SHENG_WIFI_RESCAN_MS-3000/t+(up?0:SHENG_WIFI_RESCAN_MS)/'
job "wrong: a broken off scan counts" broken scans AirWorker.h 's/if\(!nw_wifi_scan_aborted\)//'
job "wrong: leaves a new link's channel" broken scans AirWorker.h 's/up\?t-linkAt:SHENG/SHENG/'
job "wrong: looks everywhere after a sleep" broken systemSleeps Worker.h 's/Air::slept\?Air::home\.mhz:0/0/'
job "wrong: does not look elsewhere" broken systemSleeps Worker.h 's/if\(!Air::homeHeard\(\)&&/if(0\&\&/'
job "wrong: a scan without an answer" broken askedBefore AirWorker.h 's/ if\(waiting\)post\(10\);//'
job "wrong: no news for macOS" broken stops AirWorker.h 's/background=nativeJoin=selectionClosed=false;\n notices=0;/background=nativeJoin=false;/'
job "wrong: tells everybody the network's name" broken told Air.h 's/case Country:return 2/return 2; case Country:return 1/'
job "wrong: hears nothing" broken silent Worker.h 's/Answers::received\}/pong_wifi_rx}/'
job "wrong: the radio rests while nobody answers" broken silent Worker.h 's/!Answers::awake&&//'
job "wrong: lets go without telling macOS" broken silent Watch.h 's/nw_wifi_let_go\(\);/;/'
job "wrong: repairs when it should count" broken silent Watch.h 's/watch\.mode=[^\n]*/watch.mode=opd2515_watch::kRepair;/'
job "wrong: the radio rests under AWDL" broken awdl Worker.h 's/ if\(rest\)pong_awdl_turn\(false\);//'
job "wrong: AWDL in a dark room" broken awdl Worker.h 's/pong_awdl_turn\(!counter\(&nw_wifi_rest\)&&/pong_awdl_turn(/'
job "wrong: AWDL with Wi-Fi off" broken awdl Worker.h 's/&&__atomic_load_n\(&Air::view\.on,__ATOMIC_RELAXED\)\);/);/'
job "wrong: AWDL stays while it rests" spoiled wifi/drivers/PongWifi/Awdl.cpp 's/nw_wifi_awdl_rest\(\);//'
job "wrong: AWDL's settings once only" spoiled wifi/drivers/PongWifi/Awdl.cpp 's/all\?Settings\|Channels\|Services:wanted/wanted/'
job "wrong: AWDL's queue without an end" spoiled wifi/drivers/PongWifi/Awdl.cpp 's/tail-head>=Depth/false/'
job "wrong: AWDL sends anywhere" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c 's/ \|\| ar->scan\.state != ATH11K_SCAN_RUNNING \|\| ar->scan\.roc_freq != what->chan->center_freq//'
job "wrong: AWDL sends where it only listens" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c 's/pong_awdl\) == 2/pong_awdl) == 9/'
job "wrong: AWDL on any channel" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c 's/ && nw_wifi_awdl_allowed\(mhz\)\) return channel/) return channel/'
job "wrong: AWDL where only listening is allowed" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c 's/NL80211_RRF_DFS \| NL80211_RRF_NO_IR/NL80211_RRF_DFS/'
job "wrong: AWDL before the station's scan" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c 's/else nw_awdl_bridge_preempt_roc\(NW_ROC_END_PREEMPT_SCAN\);//'
job "wrong: AWDL asks without a pause" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c 's/lx_now_ms\(\) \+ 500/0/'
job "wrong: AWDL's messages with names" spoiled wifi/drivers/PongWifi/ath11k/Awdl.c "s/ && \\*c != '%'\\) return;/) continue;/"
job "wrong: AWDL does not hear of its frames" spoiled gen/ath11k/wmi.c 's/nw_awdl_mgmt_tx_compl_hook\(tx_compl_param/(void)(tx_compl_param/;s/\(void\)\(([^,]*),[^;]*;/(void)($1);/'
job "wrong: AWDL's data without its answer" spoiled gen/ath11k/wmi.c 's/\t\tpong_awdl_data_sent\(ab, skb\);\n//'
job "wrong: AWDL's end of a visit not told" spoiled gen/ath11k/wmi.c 's/(int failed\)\n\{\n)[^\n]*/$1/'
job "wrong: AWDL's visit without its frames" spoiled gen/ath11k/mac.c 's/\t\targ->scan_f_promisc_mode = 1;\n//'
job "wrong: AWDL takes damaged frames" spoiled gen/ath11k/dp_rx.c 's/!ath11k_dp_rx_h_attn_msdu_done\(seen\) \|\| //'
job "wrong: AWDL takes any length" spoiled gen/ath11k/dp_rx.c 's/ \|\| len < ETH_HLEN \|\| at \+ len > DP_RX_BUFFER_SIZE//;s/ \|\| own \+ len - ETH_HLEN > room//;s/ \|\| len > room\)/)/'
job "wrong: AWDL takes the station's frames" spoiled gen/ath11k/dp_rx.c 's/!ether_addr_equal\(hdr->addr3, bssid\) \|\| //'
job "wrong: nothing put back" forgetful; job "wrong: variables outside the section" stray
go; exit $bad
