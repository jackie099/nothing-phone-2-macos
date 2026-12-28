#!/bin/sh
# pong-video-up.sh (root cron, @reboot, and again from pong-desktop-up.sh if that came too late): the hardware video decoder for every program.
# It must be on before the desktop starts: a program asks VideoToolbox once, and one that started earlier decodes on the CPU for as long as it runs.
# The moving wallpaper did: 4K, 170 to 450 % CPU on the lock screen. Cron starts 3 s before the wallpaper; this takes about 0.1 s and touches no
# hardware, the first film does. Firmware from root's own directory. Pause: touch the pause file.
PATH=/usr/sbin:/usr/bin:/bin:/sbin
F=/private/var/root/.pong-iris/vpu20_4v.mbn
[ -r $F ] && [ ! -f /private/var/tmp/pong-video.pause ] && [ "$(sysctl -n kern.pong_vt 2>/dev/null)" = 0 ] || exit 0
sysctl -w kern.pong_iris_upload=1 >/dev/null 2>&1 && [ -c /dev/pongiris ] && cat $F > /dev/pongiris
sysctl -w kern.pong_iris_upload=0 >/dev/null 2>&1
sysctl -w kern.pong_vt=1 >/dev/null 2>&1
echo "$(date '+%F %T') $(sysctl -n kern.pong_vt)" > /private/var/log/pong-video-up.log
