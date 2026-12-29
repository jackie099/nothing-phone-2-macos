#!/bin/sh
# pong-video-up.sh (root cron, @reboot, and again from pong-desktop-up.sh if that came too late): the hardware video decoder for every program.
# Since 29 December the kernel does this by itself as soon as the disk is there (package/Gpu/Iris/PongIrisControl.c); this is for older images and
# does nothing where kern.pong_vt is 1 already. Too late, a program such as the moving wallpaper decodes on the CPU for as long as it runs.
# Firmware from root's own directory. Pause, for both: touch the pause file.
PATH=/usr/sbin:/usr/bin:/bin:/sbin
F=/private/var/root/.pong-iris/vpu20_4v.mbn
[ -r $F ] && [ ! -f /private/var/tmp/pong-video.pause ] && [ "$(sysctl -n kern.pong_vt 2>/dev/null)" = 0 ] || exit 0
sysctl -w kern.pong_iris_upload=1 >/dev/null 2>&1 && [ -c /dev/pongiris ] && cat $F > /dev/pongiris
sysctl -w kern.pong_iris_upload=0 >/dev/null 2>&1
sysctl -w kern.pong_vt=1 >/dev/null 2>&1
echo "$(date '+%F %T') $(sysctl -n kern.pong_vt)" > /private/var/log/pong-video-up.log
