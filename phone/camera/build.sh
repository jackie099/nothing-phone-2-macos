#!/bin/zsh
# build.sh [OUT]: the camera extension (back, front and main camera) and its test app, packed in OUT/camera.tgz (default ../../out/camera). On the Mac.
#   TURN, FRONT_TURN, MAIN_TURN=0|90|180|270 (default 90 each): how far a sensor's picture is turned clockwise, see cameras.c
# macOS starts the extension only when its digest (OUT/cdhash) is in the trust bundle of the image: the hashes given to trust-append-module.py in ../../image/scripts/verify-pong-root-image.py.
set -e
cd ${0:A:h}
O=${1:-../../out/camera}; rm -rf $O; X=$O/PongCamera.systemextension A="$O/Pong Camera Test.app"
mkdir -p $X/Contents/MacOS $A/Contents/MacOS
SYS=(-framework Foundation -framework CoreMedia -framework CoreVideo)
CC=(xcrun clang -mmacosx-version-min=27.0 -O2 -Wall -Wextra -Wno-unused-parameter -Werror -fobjc-arc -I.)
$CC -arch arm64e -std=gnu++17 -c picture.cpp -o $O/picture.o
$CC -arch arm64e -DPONG_TURN=${TURN:-90} -DPONG_FRONT_TURN=${FRONT_TURN:-90} -DPONG_MAIN_TURN=${MAIN_TURN:-90} -I../../image/package/Gpu -o $X/Contents/MacOS/PongCamera \
  main.m sensor.c develop.c $O/picture.o auto.c cameras.c pattern.c $SYS -framework CoreMediaIO -lc++
rm $O/picture.o
cp Info.plist $X/Contents/
codesign --force --sign - --pagesize 16384 --entitlements entitlements.plist $X
$CC -arch arm64 -o $A/Contents/MacOS/pong-camtest client/pong-camtest.m pattern.c $SYS -framework AVFoundation -framework CoreGraphics -framework ImageIO
cp client/Info.plist $A/Contents/
codesign --force --sign - $A
codesign --verify --strict $X; codesign --verify --strict $A
cp org.unixnu.pong.camera.plist client/camtest $O/
codesign -dvvv $X 2>&1 | sed -n 's/^CDHash=//p' >$O/cdhash
COPYFILE_DISABLE=1 tar -C $O --uid 0 --gid 0 --uname root --gname wheel -czf $O/camera.tgz PongCamera.systemextension "Pong Camera Test.app" org.unixnu.pong.camera.plist camtest
echo "CDHash $(<$O/cdhash)"
