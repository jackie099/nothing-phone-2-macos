#!/bin/sh
# bluetoothd stops asking for the radio after about 20 s; the radio needs Wi-Fi first and is often later.
# Once per boot: radio ready (14), never opened, daemon up -> restart the daemon so that it asks again.
[ "$(/usr/sbin/sysctl -n kern.pong_bt 2>/dev/null)" = 14 ] || exit 0
case "$(/usr/sbin/sysctl -n kern.pong_bt_stats)" in *" opens=0 "*) ;; *) exit 0;; esac
b=$(/usr/sbin/sysctl -n kern.bootsessionuuid); s=/private/var/root/.pong-bt-nudge
[ "$(/bin/cat $s 2>/dev/null)" = "$b" ] && exit 0
echo "$b" > $s
/usr/bin/killall bluetoothd
