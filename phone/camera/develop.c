/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One way for all sizes. The four colours of a 2x2 cell (green 0, 1 | 2, green 3) are four small pictures of half the size, half a cell
 * apart. Each is sampled where the output pixel lies, between its four nearest values; the two greens are averaged. At full size
 * that is a bilinear demosaic, at half size and below it is one cell or a little more per pixel.
 * Numbers are 16 bits: raw values times 32, then 32767 for the brightest value of the sensor. */
#include "picture.h"
#include <arm_neon.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CELLS = RAW_MOST_WIDTH / 2, PAD = 16 };

struct step { uint8_t left[16], right[16]; int16_t part[8]; uint16_t from; };  /* eight output pixels out of 16 cells */
struct line { uint16_t row[2]; int16_t part; };

/* What one thread needs. */
struct room {
    int tag[2][4], plain_tag[2][4];                  /* which row of cells is in raw[parity][slot] and in plain */
    int16_t raw[2][4][2][CELLS + PAD];               /* unpacked: parity of the line, slot, even or odd pixel */
    int16_t plain[2][4][2][PAD + CELLS + PAD];       /* the same before broken pixels are replaced */
    int16_t cell[4][CELLS + PAD];                    /* between two rows */
    uint8_t rgb[3][16][RAW_MOST_WIDTH + PAD];              /* finished lines */
    uint8_t turned[3][RAW_MOST_WIDTH + PAD][16];
};
struct pong_develop {
    struct pong_size sensor;
    enum pong_pixels pixels;
    uint32_t w, h, strip, bands;                     /* before turning; lines that are finished together */
    bool sideways, back_x, back_y;
    struct pong_rect crop;
    uint32_t first, last;                            /* cells that are needed of a row, in blocks of eight */
    struct step *steps[2];                           /* for even and odd pixels of the sensor */
    struct line *lines[2];
    struct room *room;
    uint8_t gamma[3][64];                            /* low and high byte of the start, slope */
    struct pong_fine *fine;                          /* OPDPicture.h, or NULL */
};

static double srgb(double x) { return x <= 0 ? 0 : x >= 1 ? 1 : x <= .0031308 ? 12.92 * x : 1.055 * pow(x, 1 / 2.4) - .055; }

/* The curve as straight pieces, four to each doubling: exactly what the upper bits of a half precision number count. */
static void gamma_of(uint8_t t[3][64])
{
    memset(t, 0, 3 * 64);
    for (int i = 0; i <= 60; i++) {
        const double x = ldexp(1 + (i & 3) / 4., i >> 2), step = ldexp(.25, i >> 2), a = srgb(x / 32768), b = srgb((x + step) / 32768);
        const double over = (srgb((x + step / 2) / 32768) - (a + b) / 2) / 2;  /* the curve bends away from the chord */
        const uint16_t start = (uint16_t)lrint(fmin(a + over, 1) * 255 * 256);
        t[0][i] = (uint8_t)start, t[1][i] = (uint8_t)(start >> 8), t[2][i] = (uint8_t)lrint((b - a) * 255 * 256 / 32);
    }
}

static double where(const struct pong_develop *d, bool vertical, bool back, uint32_t i)
{
    const uint32_t n = vertical ? d->h : d->w, from = vertical ? d->crop.y : d->crop.x, size = vertical ? d->crop.h : d->crop.w;
    return from + ((back ? n - 1 - i : i) + .5) * size / n - .5;  /* in pixels of the sensor */
}
static int16_t split(double at, uint32_t cells, uint16_t *a, uint16_t *b)
{
    at = fmin(fmax(at, 0), cells - 1);
    *a = (uint16_t)at, *b = (uint16_t)(*a + 1u < cells ? *a + 1u : *a);
    return (int16_t)fmin(lrint((at - *a) * 32768), 32767);
}

int pong_develop_open(struct pong_develop **out, struct pong_size sensor, enum pong_pixels pixels, uint32_t width, uint32_t height, uint32_t turn)
{
    const uint32_t RW = sensor.width, RH = sensor.height, CW = RW / 2, CH = RH / 2, most = RW > RH ? RW : RH;
    /* Sixteen pixels are unpacked at once, from twenty bytes. */
    if (RW % 16 || RH % 2 || RW < 64 || RH < 64 || RW > RAW_MOST_WIDTH || RH > RAW_MOST_HEIGHT || sensor.stride < RW / 4 * 5 || sensor.stride > RAW_MOST_STRIDE) return EINVAL;
    const bool sideways = turn % 180 == 90, back_x = turn == 180 || turn == 270, back_y = turn == 180 || turn == 90;
    const uint32_t w = sideways ? height : width, h = sideways ? width : height;
    if ((w | h) & 1 || w < 16 || h < 16 || w > most || h > most || turn % 90 || turn > 270) return EINVAL;
    struct pong_develop *d = calloc(1, sizeof *d);
    if (!d) return ENOMEM;
    *d = (struct pong_develop){ .sensor = sensor, .pixels = pixels, .w = w, .h = h, .sideways = sideways, .back_x = back_x, .back_y = back_y, .strip = sideways ? 16 : 2 };
    d->crop = (uint64_t)RW * h > (uint64_t)RH * w ? (struct pong_rect){ .w = RH * w / h, .h = RH } : (struct pong_rect){ .w = RW, .h = RW * h / w };
    if (d->crop.w > 7 * w || d->crop.h > 7 * h) return free(d), EINVAL;
    /* struct step reaches over 16 cells for 8 pixels, that is four times smaller. Smaller still shows only the middle. */
    if (d->crop.w > 4 * w || d->crop.h > 4 * h) d->crop.w = 4 * w, d->crop.h = 4 * h;
    d->crop.x = (RW - d->crop.w) / 2, d->crop.y = (RH - d->crop.h) / 2;
    /* A fast core makes 1280x720 in a few milliseconds. More goes to several. */
    d->bands = w * h > 1280 * 720 ? 4 : 1;
    const uint32_t blocks = (w + 7) / 8 + 1;
    bool good = (d->room = calloc(d->bands, sizeof *d->room)) != NULL;
    for (int k = 0; k < 2; k++) good &= (d->steps[k] = calloc(blocks, sizeof **d->steps)) && (d->lines[k] = calloc(h, sizeof **d->lines));
    if (!good) return pong_develop_close(d), ENOMEM;
    gamma_of(d->gamma);
    d->first = CW;
    for (int k = 0; k < 2; k++) {
        for (uint32_t b = 0; b < blocks; b++) {
            struct step *s = &d->steps[k][b];
            uint16_t at[8], next[8], low = (uint16_t)CW;
            for (uint32_t i = 0; i < 8; i++) {
                const uint32_t x = 8 * b + i < w ? 8 * b + i : w - 1;
                s->part[i] = split((where(d, false, back_x, x) - k) / 2, CW, &at[i], &next[i]);
                if (at[i] < low) low = at[i];
                if (next[i] >= d->last) d->last = next[i] + 1;
            }
            s->from = low < CW - 16 ? low : (uint16_t)(CW - 16);
            if (s->from < d->first) d->first = s->from;
            for (uint32_t i = 0; i < 8; i++)
                for (uint32_t byte = 0; byte < 2; byte++) {
                    s->left[2 * i + byte] = (uint8_t)(2 * (at[i] - s->from) + byte);
                    s->right[2 * i + byte] = (uint8_t)(2 * (next[i] - s->from) + byte);
                }
        }
        for (uint32_t y = 0; y < h; y++) d->lines[k][y].part = split((where(d, true, back_y, y) - k) / 2, CH, &d->lines[k][y].row[0], &d->lines[k][y].row[1]);
    }
    d->first &= ~7u, d->last = (d->last + 7) & ~7u;
    *out = d;
    return 0;
}

bool pong_develop_fine(struct pong_develop *d)
{
    /* The loops of OPDPicture.h take whole groups of eight pixels, picture.cpp turns sixteen lines at a time. */
    if (d->fine || d->w * d->h > 1920 * 1080 || d->w > 1920 || d->h > 1920 || d->w % 8 || (d->sideways && d->h % 16)) return d->fine;
    const struct pong_shape shape = { d->sensor, d->crop, d->w, d->h, d->back_x, d->back_y, d->sideways, d->gamma };
    struct room *room = calloc(PONG_SLICES, sizeof *room);
    uint32_t first = d->first, last = d->last;
    if (!room || !(d->fine = pong_fine_open(&shape, &first, &last))) return free(room), false;
    free(d->room);
    d->room = room;
    if (first < d->first) d->first = first & ~7u;
    if (last > d->last) d->last = (last + 7) & ~7u;
    return true;
}

void pong_develop_close(struct pong_develop *d)
{
    if (!d) return;
    pong_fine_close(d->fine);
    for (int k = 0; k < 2; k++) free(d->steps[k]), free(d->lines[k]);
    free(d->room);
    free(d);
}
struct pong_rect pong_develop_crop(const struct pong_develop *d) { return d->crop; }

/* One line of the sensor to its even and odd pixels, times 32. Sixteen pixels are twenty bytes. */
static void unpack(const uint8_t *line, int16_t *even, int16_t *odd, uint32_t from, uint32_t to)
{
    /* Each 16 bit lane: the shared byte with the low bits below, the pixel's own byte above. From two loads, 4 bytes apart. */
#define PIXEL(n) (n) / 4 * 5 + 4 + ((n) / 4 * 5 + 4 > 15 ? 12 : 0), (n) / 4 * 5 + (n) % 4 + ((n) / 4 * 5 + (n) % 4 > 15 ? 12 : 0)
    static const uint8_t pick[2][16] = { { PIXEL(0), PIXEL(2), PIXEL(4), PIXEL(6), PIXEL(8), PIXEL(10), PIXEL(12), PIXEL(14) },
                                         { PIXEL(1), PIXEL(3), PIXEL(5), PIXEL(7), PIXEL(9), PIXEL(11), PIXEL(13), PIXEL(15) } };
    static const int16_t shift[2][8] = { { 5, 1, 5, 1, 5, 1, 5, 1 }, { 3, -1, 3, -1, 3, -1, 3, -1 } };
    const uint8x16_t p0 = vld1q_u8(pick[0]), p1 = vld1q_u8(pick[1]);
    const int16x8_t s0 = vld1q_s16(shift[0]), s1 = vld1q_s16(shift[1]);
    const uint16x8_t high = vdupq_n_u16(0x7f80), low = vdupq_n_u16(0x60);
    for (uint32_t c = from; c < to; c += 8) {
        const uint8_t *b = line + c / 2 * 5;
        const uint8x16x2_t two = { { vld1q_u8(b), vld1q_u8(b + 4) } };
        const uint16x8_t e = vreinterpretq_u16_u8(vqtbl2q_u8(two, p0)), o = vreinterpretq_u16_u8(vqtbl2q_u8(two, p1));
        vst1q_s16(even + c, vreinterpretq_s16_u16(vorrq_u16(vandq_u16(vshrq_n_u16(e, 1), high), vandq_u16(vshlq_u16(e, s0), low))));
        vst1q_s16(odd + c, vreinterpretq_s16_u16(vorrq_u16(vandq_u16(vshrq_n_u16(o, 1), high), vandq_u16(vshlq_u16(o, s1), low))));
    }
}

/* One colour of one row, with the rows of the same colour above and below. A pixel that lies further outside its eight neighbours than half of
 * what they lie apart, plus limit, takes the value of the nearest of them. A line or an edge has neighbours of its own kind and stays.
 * replaceOdd() in OPDRawHdIsp.h of the OPPO Pad Mini port. */
static void broken_pixels(const int16_t *up, const int16_t *c, const int16_t *down, uint32_t from, uint32_t to, int16_t limit, int16_t *out)
{
    /* The smallest and the largest of a column of three serve the pixels on both sides of it. */
    int16_t low3[PAD + CELLS + PAD + 8], high3[PAD + CELLS + PAD + 8];
    for (uint32_t i = from; i < to + 2; i += 8) {
        const int16x8_t a = vld1q_s16(up + i - 1), b = vld1q_s16(c + i - 1), d = vld1q_s16(down + i - 1);
        vst1q_s16(low3 + i, vminq_s16(vminq_s16(a, d), b)), vst1q_s16(high3 + i, vmaxq_s16(vmaxq_s16(a, d), b));
    }
    for (uint32_t i = from; i < to; i += 8) {
        const int16x8_t a = vld1q_s16(up + i), b = vld1q_s16(down + i);
        const int16x8_t low = vminq_s16(vminq_s16(a, b), vminq_s16(vld1q_s16(low3 + i), vld1q_s16(low3 + i + 2)));
        const int16x8_t high = vmaxq_s16(vmaxq_s16(a, b), vmaxq_s16(vld1q_s16(high3 + i), vld1q_s16(high3 + i + 2)));
        const int16x8_t v = vld1q_s16(c + i), far = vsraq_n_s16(vdupq_n_s16(limit), vsubq_s16(high, low), 1);
        const int16x8_t dark = vbslq_s16(vcgtq_s16(vsubq_s16(low, v), far), low, v);
        vst1q_s16(out + i, vbslq_s16(vcgtq_s16(vsubq_s16(v, high), far), high, dark));
    }
}

static int16_t (*plain_of(const struct pong_develop *d, struct room *r, const uint8_t *data, int parity, uint32_t row))[PAD + CELLS + PAD]
{
    int16_t (*const to)[PAD + CELLS + PAD] = r->plain[parity][row & 3];
    if (r->plain_tag[parity][row & 3] != (int)row) {
        unpack(data + (2 * row + (uint32_t)parity) * d->sensor.stride, to[0] + PAD, to[1] + PAD, d->first, d->last);
        /* Beside the edge of the sensor lies the pixel from the other side. */
        for (int odd = 0; odd < 2; odd++) to[odd][PAD + d->first - 1] = to[odd][PAD + d->first + 1], to[odd][PAD + d->last] = to[odd][PAD + d->last - 2];
        r->plain_tag[parity][row & 3] = (int)row;
    }
    return to;
}

/* limit: for broken_pixels(), of the even and the odd pixels; NULL: they stay. */
static const int16_t *cells_of(const struct pong_develop *d, struct room *r, const uint8_t *data, int parity, uint32_t row, int odd, const int16_t limit[2])
{
    const int slot = row & 3;
    if (r->tag[parity][slot] != (int)row) {
        int16_t (*const to)[CELLS + PAD] = r->raw[parity][slot];
        if (limit) {
            const uint32_t end = d->sensor.height / 2 - 1;
            int16_t (*const up)[PAD + CELLS + PAD] = plain_of(d, r, data, parity, row ? row - 1 : 1), (*const c)[PAD + CELLS + PAD] = plain_of(d, r, data, parity, row),
                    (*const down)[PAD + CELLS + PAD] = plain_of(d, r, data, parity, row < end ? row + 1 : end - 1);
            for (int i = 0; i < 2; i++) broken_pixels(up[i] + PAD, c[i] + PAD, down[i] + PAD, d->first, d->last, limit[i], to[i]);
        } else {
            unpack(data + (2 * row + (uint32_t)parity) * d->sensor.stride, to[0], to[1], d->first, d->last);
        }
        r->tag[parity][slot] = (int)row;
    }
    return r->raw[parity][slot][odd];
}

static inline int16x8_t mla(int16x8_t a, int16x8_t b, int16_t n) { return vqrdmlahq_s16(a, b, vdupq_n_s16(n)); }

/* Eight pixels of one colour, between cells. */
static inline int16x8_t sample(const int16_t *cells, const struct step *s)
{
    const uint8x16x2_t c = vld1q_u8_x2((const uint8_t *)(cells + s->from));
    const int16x8_t a = vreinterpretq_s16_u8(vqtbl2q_u8(c, vld1q_u8(s->left))), b = vreinterpretq_s16_u8(vqtbl2q_u8(c, vld1q_u8(s->right)));
    return vqrdmlahq_s16(a, vsubq_s16(b, a), vld1q_s16(s->part));
}

struct colour { int16_t gain[3], matrix[3][3], limit[2][2]; int16x8_t shift[3]; bool plain; int red, blue; };  /* red, blue: which of the four */

static struct colour colour_of(const struct pong_raw *raw)
{
    struct colour c = { .plain = raw->plain, .red = raw->blue_first ? 2 : 1, .blue = raw->blue_first ? 1 : 2 };
    /* The smallest gain is one, so that what is too bright for the sensor stays white. */
    const float least = fminf(1, fminf(raw->red, raw->blue)), gains[3] = { raw->red / least, 1 / least, raw->blue / least };
    for (int i = 0; i < 3; i++) {
        const float g = fminf(gains[i], 14) * 32767 / ((1023 - raw->black) * 32);
        const int shift = ilogbf(g) + 1;
        c.gain[i] = (int16_t)fminf(lrintf(ldexpf(g, 15 - shift)), 32767), c.shift[i] = vdupq_n_s16((int16_t)shift);
        for (int k = 0; k < 3; k++) c.matrix[i][k] = (int16_t)lrintf(raw->matrix[i][k] * 8192);
        /* Outside its neighbours by 1.3 % of white a pixel is broken. By the line's parity and the pixel's. */
        const int16_t limit = (int16_t)lrintf(440 / g);
        if (i == 1) c.limit[0][0] = c.limit[1][1] = limit;
        else c.limit[(i ? c.blue : c.red) >> 1][(i ? c.blue : c.red) & 1] = limit;
    }
    return c;
}

/* Sixteen values of 0..32767 through the curve, to bytes. */
static inline uint8x16_t curve(const uint8x16x4_t t[3], int16x8_t a, int16x8_t b)
{
    const uint8x16_t x = vreinterpretq_u8_f16(vcvtq_f16_s16(a)), y = vreinterpretq_u8_f16(vcvtq_f16_s16(b));
    const uint8x16_t part = vuzp1q_u8(x, y), piece = vsubq_u8(vuzp2q_u8(x, y), vdupq_n_u8(60));
    const uint8x16_t low = vqtbl4q_u8(t[0], piece), high = vqtbl4q_u8(t[1], piece), slope = vqtbl4q_u8(t[2], piece);
    const uint16x8_t p = vsraq_n_u16(vreinterpretq_u16_u8(vzip1q_u8(low, high)), vmull_u8(vget_low_u8(slope), vget_low_u8(part)), 3);
    const uint16x8_t q = vsraq_n_u16(vreinterpretq_u16_u8(vzip2q_u8(low, high)), vmull_high_u8(slope, part), 3);
    return vqrshrn_high_n_u16(vqrshrn_n_u16(p, 8), q, 8);
}

/* To the bytes in r->rgb[][to], or to linear lines of 14 bits. */
static void develop_line(const struct pong_develop *d, struct room *r, const struct pong_raw *raw, const struct colour *c, uint32_t y, uint32_t to, bool repair, int16_t *const linear[3])
{
    for (int p = 0; p < 4; p++) {
        const struct line *l = &d->lines[p >> 1][y];
        const int16_t *const limit = repair ? c->limit[p >> 1] : NULL;
        const int16_t *a = cells_of(d, r, raw->data, p >> 1, l->row[0], p & 1, limit), *b = cells_of(d, r, raw->data, p >> 1, l->row[1], p & 1, limit);
        for (uint32_t i = d->first; i < d->last; i += 8) {
            const int16x8_t v = vld1q_s16(a + i);
            vst1q_s16(r->cell[p] + i, mla(v, vsubq_s16(vld1q_s16(b + i), v), l->part));
        }
    }
    uint8x16x4_t t[3];
    for (int i = 0; i < 3; i++) t[i] = vld1q_u8_x4(d->gamma[i]);
    const int16x8_t black = vdupq_n_s16((int16_t)(raw->black * 32)), zero = vdupq_n_s16(0);
    for (uint32_t x = 0; x < d->w; x += 16) {
        int16x8_t v[3][2];
        for (int half = 0; half < 2; half++) {
            const struct step *even = &d->steps[0][x / 8 + half], *odd = &d->steps[1][x / 8 + half];
            v[0][half] = sample(r->cell[c->red], c->red & 1 ? odd : even);
            v[1][half] = vrhaddq_s16(sample(r->cell[0], even), sample(r->cell[3], odd));
            v[2][half] = sample(r->cell[c->blue], c->blue & 1 ? odd : even);
            if (c->plain) continue;
            /* Noise around black keeps its sign until the end: cut off here, dark pictures would turn purple. */
            int16x8_t e[3];
            for (int i = 0; i < 3; i++) e[i] = vqshlq_s16(vqrdmulhq_n_s16(vsubq_s16(v[i][half], black), c->gain[i]), c->shift[i]);
            for (int i = 0; i < 3; i++) {
                const int16_t *m = c->matrix[i];
                v[i][half] = vmaxq_s16(vqshlq_n_s16(mla(mla(vqrdmulhq_n_s16(e[0], m[0]), e[1], m[1]), e[2], m[2]), 2), zero);
            }
        }
        if (linear) {
            for (int i = 0; i < 3; i++) vst1q_s16(linear[i] + x, vshrq_n_s16(v[i][0], 1)), vst1q_s16(linear[i] + x + 8, vshrq_n_s16(v[i][1], 1));
            continue;
        }
        for (int i = 0; i < 3; i++)
            vst1q_u8(r->rgb[i][to] + x, c->plain ? vqshrun_high_n_s16(vqshrun_n_s16(v[i][0], 7), v[i][1], 7) : curve(t, v[i][0], v[i][1]));
    }
}

/* Finished colours into the caller's picture at (x, y). w and h are even, w is at least 16; the last sixteen may be done twice. */
static void pack(const struct pong_picture *to, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *const rgb[3], size_t stride)
{
#define LAST(i) if ((i) + 16 > w && (i) < w) (i) = w - 16
    if (to->pixels == PONG_BGRA) {
        for (uint32_t row = 0; row < h; row++) {
            uint8_t *out = to->plane[0] + (y + row) * to->stride[0] + 4 * x;
            for (uint32_t i = 0; i < w; i += 16) {
                LAST(i);
                const uint8x16x4_t p = { { vld1q_u8(rgb[2] + row * stride + i), vld1q_u8(rgb[1] + row * stride + i), vld1q_u8(rgb[0] + row * stride + i), vdupq_n_u8(255) } };
                vst4q_u8(out + 4 * i, p);
            }
        }
        return;
    }
    /* BT.709, video range; as pong_colour() of the pattern */
    const uint8x8_t yr = vdup_n_u8(47), yg = vdup_n_u8(157), yb = vdup_n_u8(16);
    static const int16_t cb[3] = { -3298, -11094, 14392 }, cr[3] = { 14392, -13073, -1319 };  /* times 32768 */
    for (uint32_t row = 0; row < h; row += 2) {
        uint8_t *chroma = to->plane[1] + (y + row) / 2 * to->stride[1] + x;
        for (uint32_t i = 0; i < w; i += 16) {
            LAST(i);
            uint16x8_t sum[3];
            for (uint32_t k = 0; k < 2; k++) {
                uint8x16_t c[3];
                for (int n = 0; n < 3; n++) c[n] = vld1q_u8(rgb[n] + (row + k) * stride + i), sum[n] = k ? vpadalq_u8(sum[n], c[n]) : vpaddlq_u8(c[n]);
                const uint16x8_t a = vmlal_u8(vmlal_u8(vmull_u8(vget_low_u8(c[0]), yr), vget_low_u8(c[1]), yg), vget_low_u8(c[2]), yb);
                const uint16x8_t b = vmlal_u8(vmlal_u8(vmull_u8(vget_high_u8(c[0]), yr), vget_high_u8(c[1]), yg), vget_high_u8(c[2]), yb);
                vst1q_u8(to->plane[0] + (y + row + k) * to->stride[0] + x + i, vaddq_u8(vrshrn_high_n_u16(vrshrn_n_u16(a, 8), b, 8), vdupq_n_u8(16)));
            }
            int16x8_t s[3];
            for (int n = 0; n < 3; n++) s[n] = vreinterpretq_s16_u16(vshlq_n_u16(sum[n], 5));
            const int16x8_t middle = vdupq_n_s16(128 << 7);
            const int16x8_t u = mla(mla(mla(middle, s[0], cb[0]), s[1], cb[1]), s[2], cb[2]);
            const int16x8_t v = mla(mla(mla(middle, s[0], cr[0]), s[1], cr[1]), s[2], cr[2]);
            const uint8x8x2_t uv = { { vqrshrun_n_s16(u, 7), vqrshrun_n_s16(v, 7) } };
            vst2_u8(chroma + i, uv);
        }
    }
}

/* 16 lines of 16 bytes to 16 columns. */
void pong_turn(const uint8_t *from, size_t stride, uint8_t *to)
{
    uint8x16_t a[16], b[16];
    for (int i = 0; i < 16; i++) a[i] = vld1q_u8(from + (size_t)i * stride);
    for (int pass = 0; pass < 4; pass++) {      /* a perfect shuffle, four times */
        for (int i = 0; i < 8; i++) b[2 * i] = vzip1q_u8(a[i], a[i + 8]), b[2 * i + 1] = vzip2q_u8(a[i], a[i + 8]);
        memcpy(a, b, sizeof a);
    }
    for (int i = 0; i < 16; i++) vst1q_u8(to + 16 * i, a[i]);
}

static void forget(struct room *r) { memset(r->tag, -1, sizeof r->tag), memset(r->plain_tag, -1, sizeof r->plain_tag); }

static void band(const struct pong_develop *d, struct room *r, const struct pong_raw *raw, const struct colour *c, const struct pong_picture *to, uint32_t from, uint32_t end)
{
    forget(r);
    for (uint32_t at = from; at < end; at += d->strip) {
        const uint32_t y = at + d->strip > d->h ? d->h - d->strip : at;     /* the last strip may repeat some lines */
        for (uint32_t i = 0; i < d->strip; i++) develop_line(d, r, raw, c, y + i, i, false, NULL);
        if (!d->sideways) {
            pack(to, 0, y, d->w, d->strip, (const uint8_t *[3]){ r->rgb[0][0], r->rgb[1][0], r->rgb[2][0] }, sizeof r->rgb[0][0]);
            continue;
        }
        for (int n = 0; n < 3; n++)
            for (uint32_t x = 0; x < d->w; x += 16) pong_turn(&r->rgb[n][0][x], sizeof r->rgb[n][0], r->turned[n][x]);
        pack(to, y, 0, 16, d->w, (const uint8_t *[3]){ r->turned[0][0], r->turned[1][0], r->turned[2][0] }, 16);
    }
}

struct pong_lines { const struct pong_develop *d; const struct pong_raw *raw; const struct colour *c; };

void pong_lines_row(const struct pong_lines *s, uint32_t slice, uint32_t row, bool repair, int16_t *even, int16_t *odd)
{
    const struct pong_develop *d = s->d;
    const struct colour *c = s->c;
    const int parity = row & 1;
    const int16x8_t black = vdupq_n_s16((int16_t)(s->raw->black * 32)), low = vdupq_n_s16(-4096), white = vdupq_n_s16(16383);
    for (int k = 0; k < 2; k++) {
        const int16_t *from = cells_of(d, &d->room[slice], s->raw->data, parity, row / 2, k, repair ? c->limit[parity] : NULL);
        const int place = 2 * parity + k, i = place == c->red ? 0 : place == c->blue ? 2 : 1;
        const int16x8_t shift = vsubq_s16(c->shift[i], vdupq_n_s16(1));
        int16_t *const to = k ? odd : even;
        for (uint32_t x = d->first; x < d->last; x += 8)
            vst1q_s16(to + x, vminq_s16(vmaxq_s16(vqshlq_s16(vqrdmulhq_n_s16(vsubq_s16(vld1q_s16(from + x), black), c->gain[i]), shift), low), white));
    }
}
void pong_lines_line(const struct pong_lines *s, uint32_t slice, uint32_t line, bool repair, int16_t *const rgb[3])
{
    develop_line(s->d, &s->d->room[slice], s->raw, s->c, line, 0, repair, rgb);
}
const int16_t (*pong_lines_matrix(const struct pong_lines *s))[3] { return s->c->matrix; }
bool pong_lines_blue_first(const struct pong_lines *s) { return s->raw->blue_first; }

bool pong_develop(struct pong_develop *d, const struct pong_raw *raw, const struct pong_picture *to)
{
    const struct colour c = colour_of(raw), *colour = &c;
    if (d->fine && !raw->plain && pong_fine_begin(d->fine, raw->gain)) {
        const struct pong_lines source = { d, raw, colour }, *lines = &source;
        dispatch_apply(PONG_SLICES, DISPATCH_APPLY_AUTO, ^(size_t i) {
            forget(&d->room[i]);
            pong_fine_slice(d->fine, lines, (uint32_t)i, to);
        });
        pong_fine_end(d->fine);
        return true;
    }
    const uint32_t strips = (d->h + d->strip - 1) / d->strip;
    if (d->bands == 1) return band(d, d->room, raw, colour, to, 0, d->h), false;
    dispatch_apply(d->bands, DISPATCH_APPLY_AUTO, ^(size_t i) {
        const uint32_t from = strips * (uint32_t)i / d->bands * d->strip, end = strips * (uint32_t)(i + 1) / d->bands * d->strip;
        band(d, &d->room[i], raw, colour, to, from, end < d->h ? end : d->h);
    });
    return false;
}
