/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Where the camera extension gets its pictures. The test pattern is one source, the kernel camera driver will be another one;
 * main.m knows only this file. One thread calls open, next..., close. */
#ifndef PONG_FRAME_SOURCE_H
#define PONG_FRAME_SOURCE_H
#include <stddef.h>
#include <stdint.h>

enum pong_pixels { PONG_420V, PONG_BGRA };  /* NV12 video range BT.709 | B G R A bytes, alpha 255 */

/* The caller's buffer. 420V: plane 0 is Y, plane 1 is CbCr at half size. BGRA: plane 0. Width and height are even. */
struct pong_picture {
    enum pong_pixels pixels;
    uint32_t width, height;
    uint8_t *plane[2];
    size_t stride[2];
};

struct pong_stamp {
    uint64_t number;   /* what the sensor made since open, from 0: a picture that nobody fetched in time leaves a gap */
    uint64_t host_ns;  /* when it was taken, on CLOCK_UPTIME_RAW */
};

struct pong_frame_source {
    const char *name;
    void *state;
    /* 0 or an errno. The size and pixels are those of every picture until close. */
    int (*open)(struct pong_frame_source *, enum pong_pixels, uint32_t width, uint32_t height, uint32_t fps);
    /* Wait for the next picture and write it. 0, ETIMEDOUT (call again), or another errno (the stream is broken). */
    int (*next)(struct pong_frame_source *, struct pong_picture *, struct pong_stamp *, uint32_t timeout_ms);
    void (*close)(struct pong_frame_source *);
};

struct pong_frame_source *pong_pattern_source(void);
#endif
