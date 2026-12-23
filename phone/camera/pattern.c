/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "pattern.h"
#include <errno.h>
#include <mach/mach_time.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The number strip: white, black, 32 bits (high first), 4 check bits, black, white. */
enum { CELLS = 40, FIRST_BIT = 2, FIRST_CHECK = 34 };
#define STRIP_HEIGHT(h) ((h) / 16 & ~1u)

static uint8_t byte_of(double v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + .5); }

struct pong_colour pong_colour(uint8_t r, uint8_t g, uint8_t b)
{
    const double y = .2126 * r + .7152 * g + .0722 * b;
    return (struct pong_colour){ { b, g, r, 255 },
        { byte_of(16 + y * 219 / 255), byte_of(128 + (b - y) / 1.8556 * 224 / 255), byte_of(128 + (r - y) / 1.5748 * 224 / 255) } };
}

/* Everything is drawn on even coordinates, so that both formats show the same edges. */
void pong_fill(const struct pong_picture *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, struct pong_colour c)
{
    x &= ~1u, y &= ~1u, w &= ~1u, h &= ~1u;
    if (x >= p->width || y >= p->height || !w || !h) return;
    if (w > p->width - x) w = p->width - x;
    if (h > p->height - y) h = p->height - y;
    if (p->pixels == PONG_BGRA) {
        for (uint32_t row = y; row < y + h; row++) memset_pattern4(p->plane[0] + row * p->stride[0] + 4 * x, c.bgra, 4 * (size_t)w);
        return;
    }
    const uint8_t chroma[4] = { c.yuv[1], c.yuv[2], c.yuv[1], c.yuv[2] };
    for (uint32_t row = y; row < y + h; row++) memset(p->plane[0] + row * p->stride[0] + x, c.yuv[0], w);
    for (uint32_t row = y / 2; row < (y + h) / 2; row++) memset_pattern4(p->plane[1] + row * p->stride[1] + x, chroma, w);
}

void pong_pattern_still(const struct pong_picture *p)
{
    static const uint8_t bars[8][3] = { { 191, 191, 191 }, { 191, 191, 0 }, { 0, 191, 191 }, { 0, 191, 0 },
                                        { 191, 0, 191 },   { 191, 0, 0 },   { 0, 0, 191 },   { 24, 24, 24 } };
    const uint32_t w = p->width, h = p->height, ramp = h * 7 / 8;
    for (uint32_t i = 0; i < 8; i++)
        pong_fill(p, w * i / 8, 0, w / 8 + 2, ramp, pong_colour(bars[i][0], bars[i][1], bars[i][2]));
    for (uint32_t i = 0; i < 32; i++)
        pong_fill(p, w * i / 32, ramp, w / 32 + 2, h - (ramp & ~1u), pong_colour(i * 255 / 31, i * 255 / 31, i * 255 / 31));
}

static uint32_t check_of(uint32_t n)
{
    uint32_t c = 5;  /* so that an all-black or all-white strip is never valid */
    for (; n; n >>= 4) c ^= n & 15;
    return c;
}

static void digits(const struct pong_picture *p, uint32_t number)
{
    static const uint8_t font[10][7] = {
        { 14, 17, 19, 21, 25, 17, 14 }, { 4, 12, 4, 4, 4, 4, 14 },     { 14, 17, 1, 2, 4, 8, 31 }, { 31, 2, 4, 2, 1, 17, 14 },
        { 2, 6, 10, 18, 31, 2, 2 },     { 31, 16, 30, 1, 1, 17, 14 },  { 6, 8, 16, 30, 17, 17, 14 }, { 31, 1, 2, 4, 8, 8, 8 },
        { 14, 17, 17, 14, 17, 17, 14 }, { 14, 17, 17, 15, 1, 2, 12 } };
    const uint32_t dot = p->height / 40 & ~1u, wide = 8 * 6 * dot, left = (p->width - wide) / 2, top = p->height * 3 / 8;
    const struct pong_colour black = pong_colour(0, 0, 0), white = pong_colour(255, 255, 255);
    pong_fill(p, left - 2 * dot, top - dot, wide + 3 * dot, 9 * dot, black);
    for (int i = 7; i >= 0; i--, number /= 10)
        for (uint32_t row = 0; row < 7; row++)
            for (uint32_t col = 0; col < 5; col++)
                if (font[number % 10][row] >> (4 - col) & 1)
                    pong_fill(p, (left & ~1u) + (i * 6 + col) * dot, (top & ~1u) + row * dot, dot, dot, white);
}

void pong_pattern_moving(const struct pong_picture *p, uint32_t number)
{
    const struct pong_colour black = pong_colour(0, 0, 0), white = pong_colour(255, 255, 255);
    const uint32_t w = p->width, h = p->height, strip = STRIP_HEIGHT(h);
    /* One picture width in 4 s: a frame that is late or shown twice is a visible jerk. */
    pong_fill(p, (uint32_t)((uint64_t)number % 120 * w / 120), strip, w / 60 + 2, h - strip, white);
    digits(p, number);
    const uint64_t cells = 2ull << 38 | (uint64_t)number << 6 | (uint64_t)check_of(number) << 2 | 1;
    for (uint32_t i = 0; i < CELLS; i++)
        pong_fill(p, w * i / CELLS, 0, w / CELLS + 2, strip, cells >> (CELLS - 1 - i) & 1 ? white : black);
}

bool pong_pattern_read(const struct pong_picture *p, uint32_t *number)
{
    const uint32_t bytes = p->pixels == PONG_BGRA ? 4 : 1, green = p->pixels == PONG_BGRA ? 1 : 0;
    uint64_t cells = 0;
    for (uint32_t i = 0; i < CELLS; i++) {
        const uint32_t x = p->width * (2 * i + 1) / (2 * CELLS), y = STRIP_HEIGHT(p->height) / 2;
        uint32_t sum = 0;
        for (uint32_t k = 0; k < 9; k++) sum += p->plane[0][(y - 1 + k / 3) * p->stride[0] + (x - 1 + k % 3) * bytes + green];
        cells = cells << 1 | (sum > 9 * 127);
    }
    *number = (uint32_t)(cells >> 6);
    return cells >> 38 == 2 && (cells & 3) == 1 && (cells >> 2 & 15) == check_of(*number);
}

/* ---- the pattern as a source: one picture per period, on absolute deadlines */
struct pattern {
    struct pong_picture still;
    uint64_t start, ticks_per_s;  /* mach_absolute_time */
    uint64_t next;
    uint32_t fps;
    struct mach_timebase_info base;
};

static uint64_t ticks_at(const struct pattern *s, uint64_t n) { return s->start + n * s->ticks_per_s / s->fps; }

static void pattern_close(struct pong_frame_source *source)
{
    struct pattern *s = source->state;
    if (s) free(s->still.plane[0]);
    free(s);
    source->state = NULL;
}

static int pattern_open(struct pong_frame_source *source, enum pong_pixels pixels, uint32_t w, uint32_t h, uint32_t fps)
{
    struct pattern *s = calloc(1, sizeof *s);
    if (!s) return ENOMEM;
    source->state = s;
    const size_t stride = pixels == PONG_BGRA ? 4 * (size_t)w : w;
    uint8_t *data = malloc(stride * h * (pixels == PONG_BGRA ? 2 : 3) / 2);
    if (!data) return pattern_close(source), ENOMEM;
    s->still = (struct pong_picture){ pixels, w, h, { data, data + stride * h }, { stride, stride } };
    s->fps = fps;
    mach_timebase_info(&s->base);
    s->ticks_per_s = NSEC_PER_SEC * s->base.denom / s->base.numer;
    pong_pattern_still(&s->still);
    s->start = mach_absolute_time();
    return 0;
}

static int pattern_next(struct pong_frame_source *source, struct pong_picture *to, struct pong_stamp *stamp, uint32_t timeout_ms)
{
    struct pattern *s = source->state;
    const uint64_t now = mach_absolute_time(), limit = now + timeout_ms * s->ticks_per_s / 1000;
    /* Late by a whole period or more: that picture is lost, as it would be with a sensor. */
    if (now >= ticks_at(s, s->next + 1)) s->next = (now - s->start) * s->fps / s->ticks_per_s;
    const uint64_t due = ticks_at(s, s->next);
    if (due > limit) return mach_wait_until(limit), ETIMEDOUT;
    if (due > now) mach_wait_until(due);
    const uint32_t planes = to->pixels == PONG_BGRA ? 1 : 2;
    for (uint32_t i = 0; i < planes; i++)
        for (uint32_t row = 0; row < to->height >> i; row++)
            memcpy(to->plane[i] + row * to->stride[i], s->still.plane[i] + row * s->still.stride[i], s->still.stride[i]);
    pong_pattern_moving(to, (uint32_t)s->next);
    stamp->number = s->next++;
    stamp->host_ns = (uint64_t)((__uint128_t)due * s->base.numer / s->base.denom);
    return 0;
}

struct pong_frame_source *pong_pattern_source(void)
{
    static struct pong_frame_source source = { "test pattern", NULL, pattern_open, pattern_next, pattern_close };
    return &source;
}
