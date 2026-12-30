// SPDX-License-Identifier: BSD-2-Clause-Patent
// The flash controller during a deep sleep (PongUfsPark.h). In one the main rail sinks: OPPO's port lost the link, and with it the disk, while the
// controller's clocks ran on. The link, its gear and the registers stay as the boot firmware made them, and nothing here knows about data.
//
// Both are called by the boot core with interrupts masked and every other core off: polling only, no locks, no prints. So no request can be under way
// that the driver in Ufs/ does not see at the doorbell.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include "PongUfsPark.h"

namespace {
volatile uint8_t *controller, *clocks;
PongUfsPark::State state;
struct Io {
    static uint32_t load(volatile uint8_t *b, uint32_t off) {
        uint32_t v = 0;
        __asm__ volatile("ldr %w0, [%1]\n\tdsb ld" : "=r"(v) : "r"(b + off) : "memory");
        return v;
    }
    static void store(volatile uint8_t *b, uint32_t off, uint32_t v) {__asm__ volatile("str %w0, [%1]\n\tdsb sy" : : "r"(v), "r"(b + off) : "memory");}
    uint32_t hc(uint32_t off) {return load(controller, off);}
    void hc(uint32_t off, uint32_t v) {store(controller, off, v);}
    uint32_t gcc(uint32_t off) {return load(clocks, off);}
    void gcc(uint32_t off, uint32_t v) {store(clocks, off, v);}
    uint64_t us() {   // the counter runs at 19.2 MHz
        uint64_t t = 0;
        __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(t));
        return t * 5 / 96;
    }
    void waitUs(uint32_t n) {const uint64_t t0 = us(); while (us() - t0 <= n) {}}
};
volatile uint8_t *mapped(uint64_t at, uint32_t size) {
    IODeviceMemory *memory = IODeviceMemory::withRange(at, size);
    IOMemoryMap *map = memory ? memory->map(IOOptionBits(kIOMapAnywhere) | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return map ? reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()) : nullptr;   // kept for good
}
}

extern "C" int pong_ufs_park_ready(void) {
    if (!controller) controller = mapped(0x1d84000, 0x3000);
    if (!clocks) clocks = mapped(PongUfsPark::kGcc, 0x1000);
    return controller && clocks ? 0 : -1;
}
extern "C" int pong_ufs_park(int stop) {   // 0 parked. stop: its clocks too, only then may the rails go
    Io io;
    return controller && clocks ? PongUfsPark::park(io, state, stop != 0) : -9;
}
extern "C" int pong_ufs_unpark(void) {     // 0 the link is back, 1 it was not parked, negative: the disk is gone
    Io io;
    return PongUfsPark::unpark(io, state);
}
