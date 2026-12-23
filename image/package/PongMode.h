// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <pexpert/pexpert.h>
// Firmware scanout and Berlin coordinates stay in physical pixels. Legacy,
// the default surface, timing, EDID and WS all use one raster, chosen once per
// boot (pong-zoom). macOS has 540x1206 points either way:
//   1  1080x2412 at two pixels per point, shown 1:1
//   2  540x1206 at one, enlarged by the display controller
namespace PongMode {
constexpr unsigned PanelW = 1080, PanelH = 2412, DefaultZoom = 1;
static_assert(!(PanelW & 1) && !(PanelH & 1));
static inline unsigned zoom() {
    static unsigned once; // zero until somebody has read the argument
    unsigned z = __atomic_load_n(&once, __ATOMIC_RELAXED);
    if (!z) {
        unsigned v = 0;
        z = PE_parse_boot_argn("pong-zoom", &v, sizeof(v)) && (v == 1 || v == 2) ? v : DefaultZoom;
        __atomic_store_n(&once, z, __ATOMIC_RELAXED);
    }
    return z;
}
static inline unsigned scale() { return 2 / zoom(); } // pixels per point
// Sides of the raster. They read like the constants they were.
namespace {
struct Side {
    unsigned panel;
    __attribute__((always_inline)) operator unsigned() const { return panel / zoom(); }
};
constexpr Side Width = {PanelW}, Height = {PanelH};
}
// macOS keeps the chosen display mode under the display's UUID. The sharp
// raster needs one of its own: the settings saved by the other raster name
// a 540x1206 mode at 1x, which its mode list has as well.
static inline void tag(uint8_t uuid[16]) {
    if (zoom() == 1) uuid[15] ^= 1;
}
static inline bool logical(unsigned w, unsigned h) {
    return w == Width && h == Height;
}
static inline unsigned fromPanel(unsigned physical) { return physical / zoom(); }
} // namespace PongMode
