/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A camera of the phone as a source: /dev/pong-camera, -front or -main of the kernel (src/package/Gpu/PongCameraDevice.h). */
#ifndef PONG_SENSOR_H
#define PONG_SENSOR_H
#include <stdbool.h>
#include "cameras.h"
#include "frame_source.h"

/* When the kernel does not give the sensor, or takes it away, the pictures come from the other source: a camera that shows a test
 * pattern says more than one that does not start. The next open tries the sensor again. One exception: EBUSY, somebody else has one of the
 * three cameras. That is an error of open and nothing else runs. Each of the three is one source; only one may be open at a time. */
struct pong_frame_source *pong_sensor_source(unsigned camera, struct pong_frame_source *instead);

struct pong_sensor_info {
    int error;                 /* why the other source runs, 0: the sensor does */
    uint32_t exposure, gain;   /* of the last picture */
    float red, blue, ev;
    double read_ms, develop_ms;
    bool fine;                 /* with less noise and more detail, see pong_develop_fine() */
};
struct pong_sensor_info pong_sensor_info(const struct pong_frame_source *);
#endif
