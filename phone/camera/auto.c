/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "auto.h"
#include <math.h>

/* The way to the right exposure is that of the OPPO Pad Mini port (Opd2515CameraExposure.h): every picture is measured, the middle counts
 * more, and because it is known what each picture was taken with, the goal does not depend on what is still on its way to the sensor.
 * So it can go there in small steps without passing it.
 * Measured on this phone: values that are written after picture n are in the header of n + 2 and in the light of n + 3, exposure and gain
 * together. So a picture was taken with what the header before it says. */
enum { COLUMNS = 64, ROWS = 48,
       ARRIVED = 10,     /* pictures after which written values must be in the header */
       PATIENCE = 15 };  /* pictures that are held back at most while the exposure is wrong */
static const float LEAVE = .1f, ARRIVE = .025f, UP = .375f, DOWN = .5625f;  /* stops. A burst of light hurts more than the dark */

/* From the middle to the corners, the same in every direction: a phone is held upright as often as across. */
static uint32_t weight(uint32_t column, uint32_t row)
{
    const int x = 2 * (int)(column / 4) - 15, y = 2 * (int)(row / 4) - 11, d = x * x + 2 * y * y;
    return d < 64 ? 8 : d < 150 ? 5 : d < 280 ? 3 : d < 400 ? 2 : 1;
}

struct seen { float level, red, blue; bool colour; };

/* One 2x2 cell at each point of a grid over the part that is shown. */
static struct seen look(const uint8_t *raw, uint32_t stride, uint32_t dark, bool blue_first, struct pong_rect r)
{
    uint32_t green = 0, clipped = 0, weights = 0, good = 0, sum[3] = { 0 };
    for (uint32_t j = 0; j < ROWS; j++) for (uint32_t i = 0; i < COLUMNS; i++) {
        const uint32_t x = (r.x + (2 * i + 1) * r.w / (2 * COLUMNS)) & ~1u, y = (r.y + (2 * j + 1) * r.h / (2 * ROWS)) & ~1u;
        const uint32_t g = (pong_raw_at(raw, stride, x, y) + pong_raw_at(raw, stride, x + 1, y + 1)) / 2, a = pong_raw_at(raw, stride, x + 1, y), b = pong_raw_at(raw, stride, x, y + 1);
        const uint32_t w = weight(i, j);
        green += w * g, clipped += w * (g >= 1000), weights += w;
        if (g < dark + 16 || g >= 1000 || a >= 1000 || b >= 1000) continue;  /* noise, or not measured */
        good++, sum[0] += blue_first ? b : a, sum[1] += g, sum[2] += blue_first ? a : b;
    }
    const float cells = weights, black = (float)good * dark, g = sum[1] - black;
    /* A clipped cell says less than it should: it counts twice. */
    struct seen s = { .level = green / cells - dark + (1023.f - dark) * clipped / cells, .colour = good > COLUMNS * ROWS / 8 };
    /* Grey world. Every sensor of this kind sees green best; more than four times would be a coloured scene, not a lamp. */
    if (s.colour) s.red = fminf(fmaxf(g / fmaxf(sum[0] - black, 1), 1), 4), s.blue = fminf(fmaxf(g / fmaxf(sum[2] - black, 1), 1), 4);
    return s;
}

/* Exposure first, gain for the rest. From 10 ms on in whole flicker periods; one more only when it fits easily, so that the time does not
 * change to and fro. */
static void split(const struct pong_camera *c, float total, uint32_t *exposure, uint32_t *gain)
{
    float lines = total / c->gain[0];
    if (lines >= c->mains) {
        const float now = *exposure / c->mains, most = c->exposure[1] / c->mains;
        lines = floorf(lines / c->mains);
        if (lines > now && now >= 1 && total / c->gain[0] < lines * c->mains * 17 / 16) lines--;
        lines = c->mains * fminf(lines, most);
    }
    if (total > lines * c->gain[1]) lines = c->exposure[1];
    *exposure = (uint32_t)fminf(fmaxf(lines, c->exposure[0]), c->exposure[1]);
    *gain = (uint32_t)lrintf(fminf(fmaxf(total / *exposure, c->gain[0]), c->gain[1]));
}

void pong_auto_start(struct pong_auto *a, const struct pong_camera *camera)
{
    const struct pong_auto last = *a;
    *a = (struct pong_auto){ .camera = camera, .exposure = last.exposure, .gain = last.gain, .red = last.red, .blue = last.blue };
    if (!a->exposure) a->exposure = 2 * camera->mains, a->gain = 4 * camera->gain[0];  /* a room with some light */
    a->want = (float)a->exposure * a->gain;
}

bool pong_auto_frame(struct pong_auto *a, const uint8_t *raw, uint32_t stride, bool blue_first, struct pong_rect shown, uint32_t sequence, uint32_t exposure, uint32_t gain)
{
    const struct pong_camera *const c = a->camera;
    const struct seen s = look(raw, stride, c->black, blue_first, shown);
    if (s.colour) {
        const float part = a->red ? .08f : 1;  /* about half a second; the first one at once */
        a->red += (s.red - a->red) * part, a->blue += (s.blue - a->blue) * part;
    }
    const uint32_t had[2] = { a->frames ? a->next[0] : exposure, a->frames ? a->next[1] : gain };
    /* A picture was missed and the values have changed: nobody knows in which of them. */
    const bool known = !a->frames || sequence == a->sequence + 1 || (had[0] == exposure && had[1] == gain);
    a->sequence = sequence, a->next[0] = exposure, a->next[1] = gain;
    if (++a->frames >= PATIENCE) a->ready = true;
    if (++a->since >= ARRIVED && (exposure != a->exposure || gain != a->gain)) return a->since = 0, true;  /* somebody else wrote */
    if (!known) return false;

    /* The product with which this picture would have been mid grey. One that is burnt out says only "at least so bright". */
    const float was = (float)had[0] * had[1], least = (float)c->exposure[0] * c->gain[0], most = (float)c->exposure[1] * c->gain[1];
    a->ev = log2f(.18f * (1023 - c->black) / fmaxf(s.level, 1));
    const float goal = fminf(fmaxf(was * exp2f(fmaxf(a->ev, -3)), least), most), off = log2f(goal / a->want);
    if (fabsf(log2f(goal / was)) < .5f) a->ready = true;  /* also at a limit: as good as it gets */
    if (fabsf(off) > LEAVE) a->moving = true;
    if (!a->moving) return false;
    if (fabsf(off) <= ARRIVE) a->want = goal, a->moving = false;
    else a->want *= exp2f(a->ready ? fminf(fmaxf(off / 4, -DOWN), UP) : off);  /* as long as nobody looks, at once */
    const uint32_t before[2] = { a->exposure, a->gain };
    split(c, a->want, &a->exposure, &a->gain);
    if (a->exposure == before[0] && a->gain == before[1]) return false;
    a->since = 0;
    return true;
}
