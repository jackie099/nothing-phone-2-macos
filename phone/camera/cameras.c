/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "cameras.h"
#include "tables.h"

/* Limits: cam_choice() in the driver's PongCameraPart.h; the tests compare them. Turn: the stock tree has roll 90 for the back and 270 for
 * the front sensor, but both are read out turned by 180 degrees (register 0x0101 = 3), and Linux shows both upright on this phone with the
 * same rotation property, 270 counter-clockwise. So both need the same turn, 90 clockwise. The main sensor has the back's roll, 90, the same
 * 0x0101 = 3 and the same 270 under Linux.
 * No picture is mirrored, the front's neither: 0x0101 = 3 flips both axes, which is a turn. An app that wants a mirror for its
 * preview makes it itself (AVCaptureConnection.videoMirrored), and an extension has no way to say that its pictures are mirrored already. */
const struct pong_camera pong_cameras[PONG_CAMERAS] = {
    [PONG_BACK] = { "Pong Back Camera", "back", "/dev/pong-camera", 0, PONG_TURN, 64, { 4, 4130 }, { 32, 2048 }, 1249, pong_matrix_back, { 2032, 1536, 2544 } },
    /* Black 64: libcamera's helper for this sensor, 64.0 measured on this phone. A line takes 4.3676 us (3768 clocks at 862.72 MHz, imx615.c). */
    [PONG_FRONT] = { "Pong Front Camera", "front", "/dev/pong-camera-front", 1, PONG_FRONT_TURN, 64, { 8, 7558 }, { 32, 512 }, 2290, pong_matrix_front, { 3280, 2462, 4112 } },
    /* Black 64: 64.0 measured on this phone. A line takes 8.7143 us (15616 clocks at 1792 MHz, imx890.c). */
    [PONG_MAIN] = { "Pong Main Camera", "main", "/dev/pong-camera-main", 2, PONG_MAIN_TURN, 64, { 8, 3764 }, { 32, 2048 }, 1148, pong_matrix_main, { 4096, 3070, 5120 } },
};
