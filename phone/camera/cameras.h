/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What this program knows about the three cameras. The size of a picture is not here: it comes with every frame, in the driver's header. */
#ifndef PONG_CAMERAS_H
#define PONG_CAMERAS_H
#include <stdint.h>

/* How far a sensor's picture has to be turned clockwise: 0, 90, 180 or 270, to be upright on a phone that stands. */
#ifndef PONG_TURN
#define PONG_TURN 90
#endif
#ifndef PONG_FRONT_TURN
#define PONG_FRONT_TURN 90
#endif
#ifndef PONG_MAIN_TURN
#define PONG_MAIN_TURN 90
#endif

struct pong_size { uint32_t width, height, stride; };
enum { PONG_BACK, PONG_FRONT, PONG_MAIN, PONG_CAMERAS };  /* the ultrawide on the back, the one in the display, the main one on the back */
struct pong_camera {
    const char *name, *word, *node;       /* for apps, for people at a shell, the kernel's device */
    uint32_t sensor;                      /* its number in the frame header */
    uint32_t turn, black;                 /* black level in 10 bits */
    uint32_t exposure[2], gain[2];        /* the driver's limits: lines, and 32 = 1x */
    uint32_t mains;                       /* lines in 10 ms: lamps on 50 Hz flicker 100 times a second */
    const float (*matrix)[3];             /* sensor to sRGB */
    struct pong_size usual;  /* what the driver makes today: for --bench and the tests only */
};
extern const struct pong_camera pong_cameras[PONG_CAMERAS];
#endif
