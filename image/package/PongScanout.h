// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "PongMode.h"
#include "NativeLegacyRequest.h"

namespace PongMode {
// Choose once, outside both loops. With an armed snapshot use the very same
// word for the pair stores and the normal RAM copy. Never reread a surface.
template<bool Copy>
static inline void pairedRows(volatile void *dst, uint64_t dstStride,
                              const void *src, uint64_t srcStride, uint32_t *snap) {
    constexpr unsigned Width = PanelW / 2, Height = PanelH / 2;
    for (unsigned y = 0; y < Height; ++y) {
        const auto *row = static_cast<const uint8_t *>(src) + y*srcStride;
        auto *line = static_cast<volatile uint8_t *>(dst) + 2*y*dstStride;
        auto *even = reinterpret_cast<volatile uint64_t *>(line);
        auto *odd = reinterpret_cast<volatile uint64_t *>(line + dstStride);
        for (unsigned x = 0; x < Width; ++x) {
            uint32_t pixel;
            __builtin_memcpy(&pixel, row + 4*x, sizeof(pixel));
            const uint64_t pair = pixel | (uint64_t(pixel) << 32);
            even[x] = pair;
            odd[x] = pair;
            if (Copy) snap[y * Width + x] = pixel;
        }
    }
}

// The sharp raster: each pixel once, two at a time.
template<bool Copy>
static inline void sameRows(volatile void *dst, uint64_t dstStride,
                            const void *src, uint64_t srcStride, uint32_t *snap) {
    for (unsigned y = 0; y < PanelH; ++y) {
        const auto *row = static_cast<const uint8_t *>(src) + y*srcStride;
        auto *line = reinterpret_cast<volatile uint64_t *>(static_cast<volatile uint8_t *>(dst) + y*dstStride);
        for (unsigned x = 0; x < PanelW / 2; ++x) {
            uint64_t pair;
            __builtin_memcpy(&pair, row + 8*x, sizeof(pair));
            line[x] = pair;
            if (Copy) __builtin_memcpy(snap + y*PanelW + 2*x, &pair, sizeof(pair));
        }
    }
}
template<bool Copy>
static inline void copyRows(volatile void *dst, uint64_t dstStride,
                            const void *src, uint64_t srcStride, uint32_t *snap) {
    if (zoom() == 1) sameRows<Copy>(dst, dstStride, src, srcStride, snap);
    else pairedRows<Copy>(dst, dstStride, src, srcStride, snap);
}

// A larger frame as the display controller's scaler shows it, for a snapshot: bilinear, the first pixel on the first, two
// channels at a time. The caller has checked that the source holds h rows. dst holds PanelW x PanelH.
static inline void shrink(uint32_t *dst, const uint8_t *src, uint64_t srcStride, unsigned w, unsigned h) {
    constexpr uint32_t Two = 0x00ff00ff;
    const uint64_t stepX = (uint64_t(w) << 21) / PanelW, stepY = (uint64_t(h) << 21) / PanelH;
    for (unsigned y = 0; y < PanelH; ++y) {
        const unsigned sy = unsigned(y * stepY >> 21), fy = unsigned(y * stepY >> 13) & 255;
        const auto *a = src + sy * srcStride, *b = sy + 1 < h ? a + srcStride : a;
        for (unsigned x = 0; x < PanelW; ++x) {
            const unsigned sx = unsigned(x * stepX >> 21), fx = unsigned(x * stepX >> 13) & 255, next = sx + 1 < w ? 4 : 0;
            uint32_t p[4], out = 0;
            __builtin_memcpy(&p[0], a + 4 * sx, 4);
            __builtin_memcpy(&p[1], a + 4 * sx + next, 4);
            __builtin_memcpy(&p[2], b + 4 * sx, 4);
            __builtin_memcpy(&p[3], b + 4 * sx + next, 4);
            for (unsigned c = 0; c < 16; c += 8) {
                const uint32_t up = ((p[0] >> c & Two) * (256 - fx) + (p[1] >> c & Two) * fx) >> 8 & Two;
                const uint32_t low = ((p[2] >> c & Two) * (256 - fx) + (p[3] >> c & Two) * fx) >> 8 & Two;
                out |= ((up * (256 - fy) + low * fy) >> 8 & Two) << c;
            }
            dst[y * PanelW + x] = out;
        }
    }
}

// Source and dest are already validated in IOSurface and logical mode
// coordinates respectively. Recheck the actual mappings before storing.
// A whole BGRA frame needs 1080*2412/2 aligned volatile 64-bit Device
// stores in both rasters. Never use SIMD in kernel context.
static inline bool blit(volatile void *dst, uint64_t dstBytes, uint64_t dstStride,
                        const void *src, uint64_t srcBytes, uint64_t srcStride,
                        const uint32_t source[4], const uint32_t dest[4],
                        bool half, const uint8_t *lut, uint32_t background, uint32_t *snap = nullptr) {
    if (!native_legacy_rect_in_bounds(dest, Width, Height)) return false;
    if (half || !native_legacy_is_full_rect(source, Width, Height) ||
        !native_legacy_is_full_rect(dest, Width, Height)) {
        const uint32_t z = zoom(), physical[] = {dest[0]*z, dest[1]*z, dest[2]*z, dest[3]*z};
        return native_legacy_blit_scaled(dst, dstBytes, dstStride, PanelW, PanelH,
                                         src, srcBytes, srcStride, source, physical,
                                         half, lut, background);
    }
    if ((uintptr_t(dst) | dstStride) & 7) return false;
    if (!native_legacy_scaled_layout(dst, dstBytes, dstStride, PanelW, PanelH,
                                     src, srcBytes, srcStride, 4, source, dest)) return false;
    if (snap) copyRows<true>(dst,dstStride,src,srcStride,snap);
    else copyRows<false>(dst,dstStride,src,srcStride,nullptr);
    return true;
}
} // namespace PongMode
