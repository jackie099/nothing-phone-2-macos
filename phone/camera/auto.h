/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exposure, gain and white balance out of the pictures themselves. Knows neither the device nor the output format. */
#ifndef PONG_AUTO_H
#define PONG_AUTO_H
#include "develop.h"

struct pong_auto {
    const struct pong_camera *camera;
    uint32_t exposure, gain;     /* what the sensor should have */
    float want;                  /* the product of both, before it was rounded */
    float red, blue;             /* white balance; 0: nothing measured yet */
    float ev;                    /* how much more light the last measured picture needed, in stops */
    bool ready;                  /* near enough to show pictures */
    bool moving;                 /* on the way: go on until it is right, not only roughly right */
    uint32_t frames, since;      /* since the start; since values were written */
    uint32_t sequence, next[2];  /* of the last frame, and what its header said */
};

void pong_auto_start(struct pong_auto *, const struct pong_camera *);  /* a new stream; begins with the values of the last one */
/* A picture with the number and the values of its header. True: exposure and gain have changed (or did not arrive), write them. */
bool pong_auto_frame(struct pong_auto *, const uint8_t *raw, uint32_t stride, bool blue_first, struct pong_rect shown, uint32_t sequence, uint32_t exposure, uint32_t gain);
#endif
