/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The better pictures: OPDPicture.h with the lines of develop.c or OPDRawHdIsp.h, and what it makes put into the caller's picture. */
#include "OPDPicture.h"
#include "picture.h"

static_assert(__cplusplus >= 201703L, "new does not know alignas() before");

using namespace opd2515_picture;

namespace {

/* Eight pixels, BT.709 video range. The colours of two by two pixels are the same, as when macOS converts such a picture itself. */
void bgra(const uint8_t *y, const uint8_t *uv, uint8_t *out, uint32_t w)
{
    const uint8x8_t black = vdup_n_u8(16), middle = vdup_n_u8(128);
    for (uint32_t x = 0; x < w; x += 8) {
        const uint8x8x2_t both = vuzp_u8(vld1_u8(uv + x), vdup_n_u8(0));
        const uint8x8_t cb = vzip1_u8(both.val[0], both.val[0]), cr = vzip1_u8(both.val[1], both.val[1]);
        /* Times 64: 255 / 219 for the luma, 255 / 224 and the factors of BT.709 for the colours. */
        const int16x8_t l = vqrdmulhq_n_s16(vreinterpretq_s16_u16(vshll_n_u8(vqsub_u8(vld1_u8(y + x), black), 7)), 19077);
        const int16x8_t u = vshlq_n_s16(vreinterpretq_s16_u16(vsubl_u8(cb, middle)), 7), v = vshlq_n_s16(vreinterpretq_s16_u16(vsubl_u8(cr, middle)), 7);
        const int16x8_t r = vqaddq_s16(l, vqrdmulhq_n_s16(v, 29372));
        const int16x8_t g = vqsubq_s16(vqsubq_s16(l, vqrdmulhq_n_s16(u, 3494)), vqrdmulhq_n_s16(v, 8731));
        const int16x8_t b = vqaddq_s16(vqaddq_s16(l, u), vqrdmulhq_n_s16(u, 1842));
        const uint8x8x4_t p = { { vqrshrun_n_s16(b, 6), vqrshrun_n_s16(g, 6), vqrshrun_n_s16(r, 6), vdup_n_u8(255) } };
        vst4_u8(out + 4 * x, p);
    }
}

/* w and h even, for BGRA w is a multiple of 8. */
void place(const pong_picture &to, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *luma, size_t luma_stride, const uint8_t *uv, size_t uv_stride)
{
    for (uint32_t i = 0; i < h; i++) {
        uint8_t *const out = to.plane[0] + (y + i) * to.stride[0];
        if (to.pixels == PONG_BGRA) bgra(luma + i * luma_stride, uv + i / 2 * uv_stride, out + 4 * x, w);
        else std::memcpy(out + x, luma + i * luma_stride, w);
    }
    if (to.pixels == PONG_420V) for (uint32_t i = 0; i < h / 2; i++) std::memcpy(to.plane[1] + (y / 2 + i) * to.stride[1] + x, uv + i * uv_stride, w);
}

/* Eight lines of eight pairs of bytes to eight columns. */
void turn_pairs(const uint8_t *from, size_t stride, uint8_t *to)
{
    uint16x8_t a[8], b[8];
    for (int i = 0; i < 8; i++) a[i] = vreinterpretq_u16_u8(vld1q_u8(from + i * stride));
    for (int pass = 0; pass < 3; pass++) {
        for (int i = 0; i < 4; i++) b[2 * i] = vzip1q_u16(a[i], a[i + 4]), b[2 * i + 1] = vzip2q_u16(a[i], a[i + 4]);
        std::memcpy(a, b, sizeof a);
    }
    for (int i = 0; i < 8; i++) vst1q_u8(to + 16 * i, vreinterpretq_u8_u16(a[i]));
}

/* Lines that become columns are collected: sixteen at a time go into the picture. */
struct Turned {
    uint8_t luma[16][kRowLen], uv[8][kRowLen];
    uint8_t luma_column[kRowLen][16], uv_column[kRowLen][16];
};

}  // namespace

struct pong_fine {
    explicit pong_fine(const pong_shape &s) : picture(s.gamma)
    {
        makeHdPlan(s, &plan);
        /* Out of four pixels of the sensor to one comes all the detail that the picture can show. Sharpening only does harm there. */
        if (s.crop.w <= 3 * s.w) parts |= kCamPictureSharp;
    }
    HdPlan plan;
    uint32_t parts = kCamPictureTime | kCamPictureColours | kCamPicturePixels;
    bool noisy = false;
    HdFrame frame = {};
    HdScratch scratch[PONG_SLICES];
    Turned turned[PONG_SLICES];
    Picture picture;
};

extern "C" pong_fine *pong_fine_open(const pong_shape *s, uint32_t *first, uint32_t *last)
{
    pong_fine *f = new (std::nothrow) pong_fine(*s);
    if (!f || f->plan.cells) return f;
    /* Two more pairs of columns on each side for the greens and the colours beside them, one for the search for broken pixels. */
    *first = f->plan.firstCell > 3 ? f->plan.firstCell - 3 : 0;
    *last = std::min(f->plan.firstCell + f->plan.cellCount + 3, s->sensor.width / 2);
    return f;
}
extern "C" void pong_fine_close(pong_fine *f) { delete f; }

extern "C" bool pong_fine_begin(pong_fine *f, uint32_t gain)
{
    f->frame = {};
    f->noisy = gain >= (f->noisy ? 3 * 32 : 4 * 32);
    return f->picture.begin(f->plan, f->noisy ? f->parts : 0, gain * 32, &f->frame);  /* without parts it forgets the pictures before */
}

extern "C" void pong_fine_slice(pong_fine *f, const pong_lines *lines, uint32_t slice, const pong_picture *to)
{
    HdFrame frame = f->frame;
    frame.source = lines;
    f->scratch[slice].slice = slice;
    const uint32_t n = f->plan.lineLen;
    Turned *const t = &f->turned[slice];
    f->picture.render(f->plan, frame, slice, &f->scratch[slice], [&](uint32_t pair, const uint8_t *a, const uint8_t *b, const uint8_t *uv) {
        if (!f->plan.upright) {
            const uint8_t *const line[2] = { a, b };
            for (uint32_t i = 0; i < 2; i++) std::memcpy(t->luma[i], line[i], n);
            place(*to, 0, 2 * pair, n, 2, t->luma[0], kRowLen, uv, 0);
            return;
        }
        const uint32_t at = pair % 8;
        std::memcpy(t->luma[2 * at], a, n), std::memcpy(t->luma[2 * at + 1], b, n), std::memcpy(t->uv[at], uv, n);
        if (at != 7) return;
        for (uint32_t x = 0; x < n; x += 16) pong_turn(&t->luma[0][x], kRowLen, t->luma_column[x]), turn_pairs(&t->uv[0][x], kRowLen, t->uv_column[x / 2]);
        place(*to, 2 * (pair - 7), 0, 16, n, t->luma_column[0], 16, t->uv_column[0], 16);
    });
}
extern "C" void pong_fine_end(pong_fine *f) { f->picture.end(); }
