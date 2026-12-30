# The fingerprint sensor

A Goodix optical sensor under the display. It speaks only to its own signed program in Qualcomm's secure world, which takes the pictures, compares
them and keeps the templates. We load that program, hand it its files and make the light.

| Part | Where |
|---|---|
| Way into the secure world, sensor supply (L9C, 3.304 V) and reset | `image/package/Gpu/Tee/`: `/dev/pongtee`, root only, one opener, after `kern.pong_tee=1` |
| Panel at the sensor's brightness for at most 3 s | `kern.pong_finger_light=MS`, `image/package/Panel/Panel.h` |
| Where the finger is, also on a locked screen | `kern.pong_finger_touch` (root only), `image/package/Gpu/Tee/PongFinger.c` |
| Ring and white disc, over the lock screen too | `phone/finger/screen/` |
| The sensor program's client and its files | `phone/finger/goodix.c`, `goodix_files.c` |
| UniXNU's functions for their Touch ID service, on this sensor | `phone/finger/pong_goodix_bridge.c` |
| UniXNU's Touch ID service, unchanged | `phone/finger/daemon/` |

On the phone: `/private/var/root/.pong-finger/` with `firmware/` (the signed program) and `fs/` (its files: this phone's own calibration, copied from
Android's `persist` partition, and later the templates). Both are Nothing's or private: never in this repository.

## Facts

- Login: root object, operation 1 with a 13 byte credential. UniXNU's operation 5 is refused on this chip.
- The program needs 13 MB in one piece while it is loaded. A started macOS often has no such piece left (on 31 December already the start script came too
  late), so the kernel sets 18 MB aside while it starts its devices (`pong_tee_reserve()`) and keeps them. `kern.pong_tee=1` makes the device node.
- `SET_HMAC_KEY` answers 0x3ec, as under Linux. Everything else answers 0.
- A picture takes 160 ms, after 300 ms for the disc to settle. Loading the program and starting the sensor takes about 1 s, once.
- With a dark panel nothing is drawn and no finger is looked for: only the power key wakes the phone.

## State (31 December 2026)

Works on the phone: loading, starting, taking a picture, the light, ring over desktop and lock screen, start and end of an enrolment.
Not tried, needs a finger: enrolling, matching, deleting.

Not connected to macOS. Open:

1. The Touch ID service of macOS (`biometrickitd`) is protected by System Integrity Protection. UniXNU's image lays its own one over it.
2. What a finger may open. `sheng_fpc_arm_bio_unlock` and `sheng_fpc_add_acm_match` refuse until then, so a match opens nothing.
