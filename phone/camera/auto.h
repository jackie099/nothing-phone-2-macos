/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exposure, gain and white balance out of the pictures themselves. Knows neither the device nor the output format. */
#ifndef PONG_AUTO_H
#define PONG_AUTO_H
#include "develop.h"

struct pong_auto {
    const struct pong_camera *camera;
    uint32_t exposure, gain;     /* what the sensor should have */
    float red, blue;             /* white balance; 0: nothing measured yet */
    float ev;                    /* how much more light the last measured picture needed, in stops */
    bool ready;                  /* near enough to show pictures */
    bool moving;                 /* on the way: go on until it is right, not only roughly right */
    uint32_t frames, same, other;/* since the start; with our values in a row; with foreign ones in a row */
};

void pong_auto_start(struct pong_auto *, const struct pong_camera *);  /* a new stream; begins with the values of the last one */
/* A picture that was taken with these values. True: exposure and gain have changed (or did not arrive), write them. */
bool pong_auto_frame(struct pong_auto *, const uint8_t *raw, uint32_t stride, bool blue_first, struct pong_rect shown, uint32_t exposure, uint32_t gain);
#endif
