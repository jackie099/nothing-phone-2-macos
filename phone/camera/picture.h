/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Between develop.c and picture.cpp, nobody else's. "Lines" are those of the finished picture before it is turned, in their final order. */
#ifndef PONG_PICTURE_H
#define PONG_PICTURE_H
#include "develop.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { PONG_SLICES = 4 };  /* a picture in so many parts, each with its own working memory: as many as there are fast cores. With 8 the slow ones
                            * took their share too and nothing was ready earlier: 76 ms of all cores for 1920x1080 instead of 47. */

struct pong_shape {
    struct pong_size sensor;
    struct pong_rect crop;
    uint32_t w, h;                   /* length and number of the lines */
    bool back_x, back_y, sideways;   /* they run against the sensor's; they become columns */
    const uint8_t (*gamma)[64];      /* gamma_of() */
};

/* develop.c, for one picture. All values are linear, 14 bits: 0 black, 16383 white. */
struct pong_lines;
/* A row of the sensor, its even and odd pixels, from the first to the last pair that pong_fine_open() asked for: black level and white balance
 * are done, noise below black stays below. repair: replace broken pixels. */
void pong_lines_row(const struct pong_lines *, uint32_t slice, uint32_t row, bool repair, int16_t *even, int16_t *odd);
/* A finished line after the colour matrix. The colours are sampled between cells, which is right for more than two pixels of the sensor to one. */
void pong_lines_line(const struct pong_lines *, uint32_t slice, uint32_t line, bool repair, int16_t *const rgb[3]);
void pong_turn(const uint8_t *from, size_t stride, uint8_t *to);  /* 16 lines of 16 bytes to 16 columns */
const int16_t (*pong_lines_matrix(const struct pong_lines *))[3];  /* times 8192 */
bool pong_lines_blue_first(const struct pong_lines *);

/* picture.cpp */
struct pong_fine;
struct pong_fine *pong_fine_open(const struct pong_shape *, uint32_t *first, uint32_t *last);  /* NULL: no memory. Pairs of pixels that it needs */
bool pong_fine_begin(struct pong_fine *, uint32_t gain);  /* false: no memory, make this picture without */
void pong_fine_slice(struct pong_fine *, const struct pong_lines *, uint32_t slice, const struct pong_picture *);  /* all of them, at the same time if you like */
void pong_fine_end(struct pong_fine *);
void pong_fine_close(struct pong_fine *);
#ifdef __cplusplus
}
#endif
#endif
