/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* From the sensor's RAW10 to a picture: black level, white balance, colour matrix, sRGB curve; centred crop, no stretching. */
#ifndef PONG_DEVELOP_H
#define PONG_DEVELOP_H
#include "cameras.h"
#include "frame_source.h"
#include <stdbool.h>

/* The largest sensor picture that fits, and the largest output. */
enum { RAW_MOST_WIDTH = 4096, RAW_MOST_HEIGHT = 3072, RAW_MOST_STRIDE = 5120 };

struct pong_raw {
    const uint8_t *data;  /* stride * height bytes of MIPI RAW10, four pixels in five bytes */
    bool blue_first;      /* the first line is G B G B, as our sensor is set; else G R G R */
    bool plain;           /* a test pattern: the values as they are */
    float red, blue;      /* white balance, relative to green */
    uint32_t black;       /* in 10 bits */
    const float (*matrix)[3];
};
struct pong_rect { uint32_t x, y, w, h; };

struct pong_develop;
/* 0, ENOMEM, or EINVAL for a size this cannot make: odd, under 16, over the sensor's, or more than seven times smaller; or a sensor
 * picture that is too large or has a strange shape. More than four times smaller shows only the middle of what would fit. */
int pong_develop_open(struct pong_develop **, struct pong_size sensor, enum pong_pixels, uint32_t width, uint32_t height, uint32_t turn);
void pong_develop(struct pong_develop *, const struct pong_raw *, const struct pong_picture *);
struct pong_rect pong_develop_crop(const struct pong_develop *);  /* the part of the sensor that is shown */
void pong_develop_close(struct pong_develop *);

static inline uint32_t pong_raw_at(const uint8_t *data, uint32_t stride, uint32_t x, uint32_t y)
{
    const uint8_t *p = data + y * stride + x / 4 * 5;
    return (uint32_t)p[x % 4] << 2 | (p[4] >> x % 4 * 2 & 3);
}
#endif
