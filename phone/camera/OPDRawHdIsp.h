// SPDX-License-Identifier: BSD-2-Clause-Patent
// The lines that OPDPicture.h works on. After tools/tablet/OPDCamera/OPDRawHdIsp.h of
// https://github.com/GuangYiDing/OPPO-Pad-Mini-macOS-Release, pull request 453 as of ae8d92c4.
// Copyright (c) 2026, OPPO Pad Mini (OPD2515) Native macOS Port contributors.
//
//   row of the sensor (develop.c) -> green at the red and blue sites, along the direction with the smaller gradient
//                                 -> red and blue from the smooth differences R-G and B-G
//                                 -> 4-tap resampling
//                                 -> colour matrix
//
// greenRow(), colourRow() and buildTaps() are theirs. Changed for our sensors: the first line begins with green, only the columns that are
// shown are worked on, the products are of 16 bits (half the multiplications), the matrix is that of the camera. Halves and
// differences are one instruction each, resampleRow() looks its columns up in a table. Left out: the 8 bit output,
// the 1:1 cut-out, the lens shading. More than two pixels of the sensor to one of the picture are too many for 4 taps; develop.c makes those lines.
#ifndef OPD2515_RAW_HD_ISP_H
#define OPD2515_RAW_HD_ISP_H

#include "picture.h"
#include <arm_neon.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace opd2515_cam {
enum CamPicture : uint32_t {
    kCamPictureTime    = 1u << 0,   // less noise: average with the last pictures where nothing moves
    kCamPictureColours = 1u << 1,   // no spots of false colour in dim light
    kCamPictureSharp   = 1u << 2,   // sharpens without raising the noise
    kCamPicturePixels  = 1u << 5,   // single pixels that are always bright or dark
};
}

namespace opd2515_hd {

constexpr int32_t  kWhite     = 16383; // linear white, 14 bit
constexpr int32_t  kFloor     = -4096; // noise goes below black, and stays there until after the colour matrix
constexpr uint32_t kMaxLine   = 1920u; // longest output line
constexpr uint32_t kMaxLines  = 1920u; // most output lines
constexpr uint32_t kPad       = 16u;   // columns around a row, for mirrored edges and whole-vector loops
constexpr uint32_t kHalfRow   = RAW_MOST_WIDTH / 2u + 2u * kPad;
constexpr uint32_t kHdSlices  = PONG_SLICES;

typedef uint8_t  U8x16 __attribute__((vector_size(16)));
typedef uint8_t  U8x8  __attribute__((vector_size(8)));
typedef uint16_t U16x8 __attribute__((vector_size(16)));
typedef int16_t  S16x8 __attribute__((vector_size(16)));

template <class V> static inline V loadV(const void *p) {
    V v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
template <class V> static inline void storeV(void *p, V v) { std::memcpy(p, &v, sizeof(v)); }

static inline S16x8 clampTo(S16x8 v, int32_t low, int32_t high) {
    const S16x8 l = S16x8{} + static_cast<int16_t>(low), h = S16x8{} + static_cast<int16_t>(high);
    v = (v < l) ? l : v;
    return (v > h) ? h : v;
}
// (a + b) / 2, a + b / 2 and a + |b - c| in one instruction each.
static inline S16x8 mid(S16x8 a, S16x8 b) { return reinterpret_cast<S16x8>(vhaddq_s16(reinterpret_cast<int16x8_t>(a), reinterpret_cast<int16x8_t>(b))); }
static inline S16x8 addHalf(S16x8 a, S16x8 b) { return reinterpret_cast<S16x8>(vsraq_n_s16(reinterpret_cast<int16x8_t>(a), reinterpret_cast<int16x8_t>(b), 1)); }
static inline U16x8 addDiff(U16x8 a, S16x8 b, S16x8 c) {
    return reinterpret_cast<U16x8>(vabaq_s16(reinterpret_cast<int16x8_t>(a), reinterpret_cast<int16x8_t>(b), reinterpret_cast<int16x8_t>(c)));
}
static inline U16x8 absDiff(S16x8 a, S16x8 b) {
    return reinterpret_cast<U16x8>(((a > b) ? a : b) - ((a > b) ? b : a));
}

// ---------------------------------------------------------------------------------------------------------------------
// Plan: geometry and filter tables of one stream

struct HdPlan {
    uint32_t rawW, rawH;
    uint32_t lineLen, lineCount;         // a line runs along a row of the sensor: an output row, or an output column if upright
    bool     upright, flipLine;
    bool     cells;                      // develop.c makes the lines
    uint32_t firstCell, cellCount;       // pairs of columns that are shown
    uint16_t linePos[kMaxLines];         // first of 4 source rows
    int16_t  lineTap[kMaxLines][4];      // Q15
    uint16_t smpPos[kMaxLine];           // first of 4 source columns, from firstCell on
    int16_t  smpTap[4][kMaxLine];        // Q15
    uint16_t eightPos[kMaxLine / 8u + 1u];                 // the smallest smpPos of eight, and where in two vectors from there each of them lies
    alignas(16) uint8_t eightPick[kMaxLine / 8u + 1u][16];
};

static inline double sinc(double x) {
    const double a = 3.14159265358979323846 * x;
    return (a < 1e-6 && a > -1e-6) ? 1.0 : std::sin(a) / a;
}

// Lanczos filter over 4 source pixels. When the picture gets smaller the sinc is widened by the scale, which weakens
// patterns finer than the output. 4 pixels cannot remove them: of 0.58 periods per output pixel 40 % of the contrast is
// left as a wrong pattern, of 0.74 periods 20 %. Beyond a scale of 2 it gets worse.
static inline void buildTaps(uint32_t n, uint32_t srcN, double first, double scale, bool flip,
                             uint16_t *pos, int16_t (*tap)[4]) {
    const double wide = (scale > 1.0) ? scale : 1.0;
    for (uint32_t i = 0u; i < n; ++i) {
        const double c = first + (static_cast<double>(i) + 0.5) * scale - 0.5;
        const int32_t s0 = static_cast<int32_t>(std::floor(c)) - 1;
        int32_t base = s0;
        if (base < 0) base = 0;
        if (base > static_cast<int32_t>(srcN) - 4) base = static_cast<int32_t>(srcN) - 4;
        double w[4] = { 0.0, 0.0, 0.0, 0.0 }, sum = 0.0;
        for (int32_t k = 0; k < 4; ++k) {
            const double x = static_cast<double>(s0 + k) - c; // -2..2
            const double d = sinc(x / wide) * sinc(x * 0.5);
            int32_t at = s0 + k - base; // samples past the edge count for the edge sample
            if (at < 0) at = 0;
            if (at > 3) at = 3;
            w[at] += d;
            sum += d;
        }
        const uint32_t o = flip ? (n - 1u - i) : i;
        for (uint32_t k = 0u; k < 4u; ++k) tap[o][k] = static_cast<int16_t>(std::min(std::lround(w[k] * 32768.0 / sum), 32767l));
        pos[o] = static_cast<uint16_t>(base);
    }
}

static inline void makeHdPlan(const pong_shape &s, HdPlan *p) {
    std::memset(p, 0, sizeof(*p));
    p->rawW = s.sensor.width; p->rawH = s.sensor.height;
    p->lineLen = s.w; p->lineCount = s.h;
    p->upright = s.sideways; p->flipLine = s.back_x;
    p->cells = s.crop.w > 2u * s.w || s.crop.h > 2u * s.h;
    if (p->cells) return;
    int16_t tap[kMaxLine][4];
    buildTaps(s.w, p->rawW, s.crop.x, static_cast<double>(s.crop.w) / s.w, s.back_x, p->smpPos, tap);
    buildTaps(s.h, p->rawH, s.crop.y, static_cast<double>(s.crop.h) / s.h, s.back_y, p->linePos, p->lineTap);
    p->firstCell = std::min(p->smpPos[0], p->smpPos[s.w - 1u]) / 2u;
    p->cellCount = (std::max(p->smpPos[0], p->smpPos[s.w - 1u]) + 3u) / 2u + 1u - p->firstCell;
    for (uint32_t i = 0u; i < s.w; ++i) {
        p->smpPos[i] = static_cast<uint16_t>(p->smpPos[i] - 2u * p->firstCell);
        for (uint32_t k = 0u; k < 4u; ++k) p->smpTap[k][i] = tap[i][k];
    }
    // At most 2 pixels of the sensor to one: eight outputs begin within 16 source columns.
    for (uint32_t i = 0u; i < s.w; i += 8u) {
        const uint32_t end = std::min(i + 8u, s.w), low = std::min(p->smpPos[i], p->smpPos[end - 1u]);
        p->eightPos[i / 8u] = static_cast<uint16_t>(low);
        for (uint32_t k = i; k < end; ++k) {
            p->eightPick[i / 8u][2u * (k - i)] = static_cast<uint8_t>(2u * (p->smpPos[k] - low));
            p->eightPick[i / 8u][2u * (k - i) + 1u] = static_cast<uint8_t>(2u * (p->smpPos[k] - low) + 1u);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Row kernels. They work on whole vectors and may write up to 8 values past the end of a row, which kPad has room for.

// Green at a red or blue site, for `n` sites from index 0.
//   gl/gr, gu/gd: the four green neighbours; c, cu/cd: this colour here, two rows above and two rows below.
// Each direction gives the mean of its two greens plus a quarter of the second derivative of the site's own colour (`lap` is half of it). The
// direction with the clearly smaller gradient wins. When they are close (within a quarter, or within 4 codes of the
// 10-bit sensor value, which is noise) the mean of both is taken: choosing would draw a maze into flat areas.
static inline void greenRow(const int16_t *c, const int16_t *gl, const int16_t *gr,
                            const int16_t *cu, const int16_t *cd, const int16_t *gu, const int16_t *gd,
                            uint32_t n, int16_t *outG, int16_t *outK) {
    const S16x8 none = {};
    const U16x8 zero = {}, noise = zero + static_cast<uint16_t>(64);
    for (uint32_t i = 0u; i < n; i += 8u) {
        const S16x8 vc = loadV<S16x8>(c + i);
        const S16x8 l = loadV<S16x8>(gl + i), r = loadV<S16x8>(gr + i);
        const S16x8 u = loadV<S16x8>(gu + i), d = loadV<S16x8>(gd + i);
        const S16x8 lapH = vc - mid(loadV<S16x8>(c + i - 1), loadV<S16x8>(c + i + 1));
        const S16x8 lapV = vc - mid(loadV<S16x8>(cu + i), loadV<S16x8>(cd + i));
        const U16x8 aH = absDiff(lapH, none), aV = absDiff(lapV, none);
        const U16x8 dH = addDiff(aH + aH, l, r);
        const U16x8 dV = addDiff(aV + aV, u, d);
        const S16x8 gH = addHalf(mid(l, r), lapH);
        const S16x8 gV = addHalf(mid(u, d), lapV);
        S16x8 g = addHalf(gH, gV - gH);
        g = (dH + noise < dV - (dV >> 2)) ? gH : g;
        g = (dV + noise < dH - (dH >> 2)) ? gV : g;
        g = clampTo(g, kFloor, kWhite);
        storeV(outG + i, g);
        storeV(outK + i, clampTo(vc - g, -kWhite, kWhite)); // two of them are added
    }
}

// All three colours of one RAW row.
//   own:  the site colour, gSite: green made there, gKnown: the measured green
//   k:    own colour - green on this row; ku/kd: the other colour - green on the rows above and below
//   side: +1 when the measured green lies right of the site, -1 when it lies left of it
// site* and green* receive the colours at the two kinds of column.
static inline void colourRow(const int16_t *own, const int16_t *gSite, const int16_t *gKnown,
                             const int16_t *k, const int16_t *ku, const int16_t *kd, int32_t side, uint32_t n,
                             int16_t *siteOwn, int16_t *siteG, int16_t *siteOther,
                             int16_t *greenOwn, int16_t *greenG, int16_t *greenOther) {
    for (uint32_t i = 0u; i < n; i += 8u) {
        const S16x8 g = loadV<S16x8>(gSite + i), gk = loadV<S16x8>(gKnown + i);
        const S16x8 v  = mid(loadV<S16x8>(ku + i), loadV<S16x8>(kd + i));
        const S16x8 v2 = mid(loadV<S16x8>(ku + i - side), loadV<S16x8>(kd + i - side));
        storeV(siteOwn + i, loadV<S16x8>(own + i));
        storeV(siteG + i, g);
        storeV(siteOther + i, clampTo(g + mid(v, v2), kFloor, kWhite));
        storeV(greenOwn + i, clampTo(gk + mid(loadV<S16x8>(k + i), loadV<S16x8>(k + i + side)), kFloor, kWhite));
        storeV(greenG + i, gk);
        storeV(greenOther + i, clampTo(gk + v, kFloor, kWhite));
    }
}

// Four rows -> one, even and odd columns joined. Not clamped, and neither is the next step: the positive taps add up to less than 1.2,
// so after both filters everything lies within -14000..26300.
static inline void blendRows(const int16_t *const e[4], const int16_t *const o[4], const int16_t t[4], uint32_t n, int16_t *out) {
    const int16x8_t w = vcombine_s16(vld1_s16(t), vdup_n_s16(0));
    for (uint32_t i = 0u; i < n; i += 8u) {
        int16x8x2_t r;
        r.val[0] = vqrdmulhq_laneq_s16(vld1q_s16(e[0] + i), w, 0);
        r.val[1] = vqrdmulhq_laneq_s16(vld1q_s16(o[0] + i), w, 0);
        r.val[0] = vqrdmlahq_laneq_s16(r.val[0], vld1q_s16(e[1] + i), w, 1);
        r.val[1] = vqrdmlahq_laneq_s16(r.val[1], vld1q_s16(o[1] + i), w, 1);
        r.val[0] = vqrdmlahq_laneq_s16(r.val[0], vld1q_s16(e[2] + i), w, 2);
        r.val[1] = vqrdmlahq_laneq_s16(r.val[1], vld1q_s16(o[2] + i), w, 2);
        r.val[0] = vqrdmlahq_laneq_s16(r.val[0], vld1q_s16(e[3] + i), w, 3);
        r.val[1] = vqrdmlahq_laneq_s16(r.val[1], vld1q_s16(o[3] + i), w, 3);
        vst2q_s16(out + 2u * i, r);
    }
}

// Resample one row: out[i] = sum of 4 neighbours from smpPos[i]. Eight outputs at a time: the same pick from the source, moved on by one
// column for each tap. Reads up to 18 values behind the smallest position.
static inline void resampleRow(const HdPlan &p, const int16_t *src, int16_t *out) {
    for (uint32_t i = 0u; i < p.lineLen; i += 8u) {
        const uint8x16_t pick = vld1q_u8(p.eightPick[i / 8u]);
        const int16_t *const from = src + p.eightPos[i / 8u];
        auto column = [&](uint32_t k) {
            const uint8x16x2_t two = { { vreinterpretq_u8_s16(vld1q_s16(from + k)), vreinterpretq_u8_s16(vld1q_s16(from + k + 8u)) } };
            return vreinterpretq_s16_u8(vqtbl2q_u8(two, pick));
        };
        int16x8_t s = vqrdmulhq_s16(column(0u), vld1q_s16(p.smpTap[0] + i));
        s = vqrdmlahq_s16(s, column(1u), vld1q_s16(p.smpTap[1] + i));
        s = vqrdmlahq_s16(s, column(2u), vld1q_s16(p.smpTap[2] + i));
        vst1q_s16(out + i, vqrdmlahq_s16(s, column(3u), vld1q_s16(p.smpTap[3] + i)));
    }
}

// The colour matrix (times 8192), red, green and blue of `n` pixels, and the end of what is below black or above white. Limited to white
// before, too, or what is burnt out in all three colours would not come out white.
static inline void matrixRow(const int16_t (*matrix)[3], uint32_t n, int16_t *const rgb[3]) {
    const int16x8_t low = vdupq_n_s16(kFloor), top = vdupq_n_s16(kWhite), zero = vdupq_n_s16(0);
    for (uint32_t i = 0u; i < n; i += 8u) {
        int16x8_t v[3];
        for (uint32_t c = 0u; c < 3u; ++c) v[c] = vshlq_n_s16(vminq_s16(vmaxq_s16(vld1q_s16(rgb[c] + i), low), top), 1);
        for (uint32_t c = 0u; c < 3u; ++c) {
            int16x8_t s = vqrdmulhq_n_s16(v[0], matrix[c][0]);
            s = vqrdmlahq_s16(s, v[1], vdupq_n_s16(matrix[c][1]));
            s = vqrdmlahq_s16(s, v[2], vdupq_n_s16(matrix[c][2]));
            vst1q_s16(rgb[c] + i, vminq_s16(vmaxq_s16(vqshlq_n_s16(s, 1), zero), top));
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// One slice of a frame

struct HdFrame {
    const pong_lines *source;
    int16_t           oddPixel; // not 0: broken pixels are replaced, see broken_pixels() in develop.c
};

// Working memory of one slice. Too large for a stack; keep one per slice for the life of the stream.
struct HdScratch {
    uint32_t slice;
    alignas(64) int16_t raw[8][2][kHalfRow];    // [row][even/odd column]
    alignas(64) int16_t green[4][kHalfRow];
    alignas(64) int16_t diff[4][kHalfRow];
    alignas(64) int16_t rgb[4][3][2][kHalfRow]; // even/odd columns
    alignas(64) int16_t wide[2u * kHalfRow];
    int32_t rawTag[8], greenTag[4], rgbTag[4];  // which row a slot holds, -1: none
};

class HdSlice {
public:
    HdSlice(const HdPlan &plan, const HdFrame &frame, HdScratch *s)
        : p_(plan), f_(frame), s_(s), matrix_(pong_lines_matrix(frame.source)), blueFirst_(pong_lines_blue_first(frame.source)), first_(kPad + plan.firstCell) {
        for (int32_t &t : s->rawTag) t = -1;
        for (int32_t &t : s->greenTag) t = -1;
        for (int32_t &t : s->rgbTag) t = -1;
    }

    // Line `l` as linear RGB in output order, after the colour matrix, 14 bit, 0..white. `out`: room for lineLen values, rounded up to 16.
    void linearLine(uint32_t l, int16_t *const out[3]) {
        if (p_.cells) { pong_lines_line(f_.source, s_->slice, l, f_.oddPixel != 0, out); return; }
        uint32_t slot[4];
        for (uint32_t k = 0u; k < 4u; ++k) slot[k] = rgbFor(static_cast<int32_t>(p_.linePos[l] + k));
        for (uint32_t c = 0u; c < 3u; ++c) {
            const int16_t *e[4], *o[4];
            for (uint32_t k = 0u; k < 4u; ++k) {
                e[k] = s_->rgb[slot[k]][c][0] + first_;
                o[k] = s_->rgb[slot[k]][c][1] + first_;
            }
            blendRows(e, o, p_.lineTap[l], p_.cellCount, s_->wide);
            resampleRow(p_, s_->wide, out[c]);
        }
        matrixRow(matrix_, p_.lineLen, out);
    }

private:
    // Reflect at the frame edge. The parity stays, so a red row is replaced by a red row.
    int32_t mirrorY(int32_t y) const {
        const int32_t h = static_cast<int32_t>(p_.rawH);
        return (y < 0) ? -y : ((y >= h) ? (2 * h - 2 - y) : y);
    }

    // Even or odd columns of RAW row y (may lie up to 2 rows outside the frame).
    const int16_t *rawRow(int32_t yAny, uint32_t odd) {
        const int32_t y = mirrorY(yAny);
        const uint32_t slot = static_cast<uint32_t>(y) & 7u;
        if (s_->rawTag[slot] != y) {
            s_->rawTag[slot] = y;
            pong_lines_row(f_.source, s_->slice, static_cast<uint32_t>(y), f_.oddPixel != 0, s_->raw[slot][0] + kPad, s_->raw[slot][1] + kPad);
            mirrorColumns(s_->raw[slot]);
        }
        return s_->raw[slot][odd];
    }

    // Column -1 is column 1, column -2 is column 2 ...
    void mirrorColumns(int16_t (*row)[kHalfRow]) const {
        int16_t *e = row[0], *o = row[1];
        const uint32_t end = kPad + p_.rawW / 2u;
        e[kPad - 1u] = e[kPad + 1u];
        o[kPad - 1u] = o[kPad];
        o[kPad - 2u] = o[kPad + 1u];
        e[end]      = e[end - 1u];
        e[end + 1u] = e[end - 2u];
        o[end]      = o[end - 2u];
    }

    // Green at the red or blue sites of row y, and the difference colour - green. Returns the ring slot.
    uint32_t greenFor(int32_t yAny) {
        const int32_t y = mirrorY(yAny);
        const uint32_t slot = static_cast<uint32_t>(y) & 3u;
        if (s_->greenTag[slot] != y) {
            s_->greenTag[slot] = y;
            const uint32_t site = siteOf(y);
            const uint32_t from = first_ - 1u;
            const int16_t *c     = rawRow(y, site) + from;
            const int16_t *known = rawRow(y, site ^ 1u) + from;
            greenRow(c, site ? known : known - 1, site ? known + 1 : known,
                     rawRow(y - 2, site) + from, rawRow(y + 2, site) + from,
                     rawRow(y - 1, site) + from, rawRow(y + 1, site) + from,
                     p_.cellCount + 2u, s_->green[slot] + from, s_->diff[slot] + from);
        }
        return slot;
    }

    // Three colours of source row y. Returns the ring slot.
    uint32_t rgbFor(int32_t y) {
        const uint32_t slot = static_cast<uint32_t>(y) & 3u;
        if (s_->rgbTag[slot] == y) return slot;
        s_->rgbTag[slot] = y;
        int16_t (*out)[2][kHalfRow] = s_->rgb[slot];
        const uint32_t up = greenFor(y - 1), here = greenFor(y), down = greenFor(y + 1);
        const uint32_t site = siteOf(y), known = site ^ 1u;
        const uint32_t own = ((y & 1) == 0) == blueFirst_ ? 2u : 0u, other = 2u - own;
        const uint32_t i = first_;
        colourRow(rawRow(y, site) + i, s_->green[here] + i, rawRow(y, known) + i,
                  s_->diff[here] + i, s_->diff[up] + i, s_->diff[down] + i, site ? -1 : 1, p_.cellCount,
                  out[own][site] + i, out[1][site] + i, out[other][site] + i,
                  out[own][known] + i, out[1][known] + i, out[other][known] + i);
        return slot;
    }

    // Red or blue: odd columns of even rows, even columns of odd rows.
    static uint32_t siteOf(int32_t y) { return (static_cast<uint32_t>(y) & 1u) ^ 1u; }

    const HdPlan  &p_;
    const HdFrame &f_;
    HdScratch     *s_;
    const int16_t (*matrix_)[3];
    const bool     blueFirst_;
    const uint32_t first_; // needed columns, as an index into the half rows
};

} // namespace opd2515_hd

#endif // OPD2515_RAW_HD_ISP_H
