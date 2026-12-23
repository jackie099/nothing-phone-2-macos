/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The test picture: colour bars, a grey ramp, a bar that moves, the frame number as digits, and the same number as black and white
 * cells along the top edge, which a program can read back from the pixels in any size and format. */
#ifndef PONG_PATTERN_H
#define PONG_PATTERN_H
#include "frame_source.h"
#include <stdbool.h>

struct pong_colour { uint8_t bgra[4], yuv[3]; };
struct pong_colour pong_colour(uint8_t r, uint8_t g, uint8_t b);  /* BT.709, video range */

void pong_fill(const struct pong_picture *, uint32_t x, uint32_t y, uint32_t w, uint32_t h, struct pong_colour);
void pong_pattern_still(const struct pong_picture *);                   /* what does not move */
void pong_pattern_moving(const struct pong_picture *, uint32_t number);  /* on top of a fresh copy of the still part */
bool pong_pattern_read(const struct pong_picture *, uint32_t *number);  /* false: no intact number in this picture */
#endif
