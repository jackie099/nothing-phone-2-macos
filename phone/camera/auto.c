/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "auto.h"
#include <math.h>

enum { COLUMNS = 64, ROWS = 48,
       LATE = 4,         /* the frame header names new values one or two frames before the sensor really uses them */
       PATIENCE = 15 };  /* pictures that are held back at most while the exposure is wrong */

struct seen { float level, red, blue; bool colour; };

/* One 2x2 cell at each point of a grid over the part that is shown. */
static struct seen look(const uint8_t *raw, uint32_t stride, uint32_t dark, bool blue_first, struct pong_rect r)
{
    uint32_t green = 0, clipped = 0, good = 0, sum[3] = { 0 };
    for (uint32_t j = 0; j < ROWS; j++) for (uint32_t i = 0; i < COLUMNS; i++) {
        const uint32_t x = (r.x + (2 * i + 1) * r.w / (2 * COLUMNS)) & ~1u, y = (r.y + (2 * j + 1) * r.h / (2 * ROWS)) & ~1u;
        const uint32_t g = (pong_raw_at(raw, stride, x, y) + pong_raw_at(raw, stride, x + 1, y + 1)) / 2, a = pong_raw_at(raw, stride, x + 1, y), b = pong_raw_at(raw, stride, x, y + 1);
        green += g, clipped += g >= 1000;
        if (g < dark + 16 || g >= 1000 || a >= 1000 || b >= 1000) continue;  /* noise, or not measured */
        good++, sum[0] += blue_first ? b : a, sum[1] += g, sum[2] += blue_first ? a : b;
    }
    const float cells = COLUMNS * ROWS, black = (float)good * dark, g = sum[1] - black;
    /* A clipped cell says less than it should: it counts twice. */
    struct seen s = { .level = green / cells - dark + (1023.f - dark) * clipped / cells, .colour = good > COLUMNS * ROWS / 8 };
    /* Grey world. Every sensor of this kind sees green best; more than four times would be a coloured scene, not a lamp. */
    if (s.colour) s.red = fminf(fmaxf(g / fmaxf(sum[0] - black, 1), 1), 4), s.blue = fminf(fmaxf(g / fmaxf(sum[2] - black, 1), 1), 4);
    return s;
}

/* Exposure first, gain for the rest. From 10 ms on in whole flicker periods. */
static void split(const struct pong_camera *c, float total, uint32_t *exposure, uint32_t *gain)
{
    float lines = total / c->gain[0];
    if (lines >= c->mains) lines = c->mains * fminf(floorf(lines / c->mains), c->exposure[1] / c->mains);
    if (total > lines * c->gain[1]) lines = c->exposure[1];
    *exposure = (uint32_t)fminf(fmaxf(lines, c->exposure[0]), c->exposure[1]);
    *gain = (uint32_t)lrintf(fminf(fmaxf(total / *exposure, c->gain[0]), c->gain[1]));
}

void pong_auto_start(struct pong_auto *a, const struct pong_camera *camera)
{
    const struct pong_auto last = *a;
    *a = (struct pong_auto){ .camera = camera, .exposure = last.exposure, .gain = last.gain, .red = last.red, .blue = last.blue, .same = LATE - 2 };
    if (!a->exposure) a->exposure = 2 * camera->mains, a->gain = 4 * camera->gain[0];  /* a room with some light */
}

bool pong_auto_frame(struct pong_auto *a, const uint8_t *raw, uint32_t stride, bool blue_first, struct pong_rect shown, uint32_t exposure, uint32_t gain)
{
    const uint32_t dark = a->camera->black;
    const struct seen s = look(raw, stride, dark, blue_first, shown);
    if (s.colour) {
        const float part = a->red ? .08f : 1;  /* about half a second; the first one at once */
        a->red += (s.red - a->red) * part, a->blue += (s.blue - a->blue) * part;
    }
    if (++a->frames >= PATIENCE) a->ready = true;
    if (exposure != a->exposure || gain != a->gain) {
        a->same = 0;
        return ++a->other % 30 == 0;  /* somebody else wrote */
    }
    a->other = 0;
    if (++a->same < LATE) return false;
    a->ev = log2f(.18f * (1023 - dark) / fmaxf(s.level, 1));  /* mid grey */
    if (fabsf(a->ev) < .5f) a->ready = true;
    if (fabsf(a->ev) < (a->moving ? .08f : .25f)) { a->moving = false; return false; }
    /* Half of the way each time is smooth to look at. As long as nobody looks, all of it. */
    const float step = fminf(fmaxf(a->ev, -4), 4) * (a->ready ? .5f : 1);
    split(a->camera, (float)exposure * gain * exp2f(step), &a->exposure, &a->gain);
    a->moving = a->exposure != exposure || a->gain != gain;
    if (!a->moving) a->ready = true;  /* at the limit: as good as it gets */
    a->same = 0;
    return a->moving;
}
