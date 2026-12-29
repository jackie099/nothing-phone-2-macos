// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Included once in the board's NativeLegacyDisplay.cpp build copy.
#include <sys/errno.h>
#include "PongMode.h"
#include "NativeLegacyRequest.h"

extern "C" int pong_fbsnap_tag(const void *, bool);
extern "C" int pong_metal_pid;

namespace PongSnap {
using namespace PongMode;
constexpr unsigned Header = 160, TimeoutMs = 3000;
constexpr size_t PackedBytes = 10665984; // 1080x2412 with its flags, in whole 16 KiB pages
struct Packet {
    char header[Header];
    uint32_t pixels[PackedBytes / 4];
};
// Every tool reads the small picture, one pixel per point. In the sharp
// raster it is the 2x2 average, and a larger read gets the whole frame.
constexpr size_t Small = Header + (PanelH / 2) * (PanelW / 2) * 4, Whole = Header + PanelH * PanelW * 4;
// A compressed front buffer goes out as it is, to a reader that asks for exactly this size.
constexpr size_t Raw = sizeof(Packet);
static_assert(Small == 2605120 && Whole == 10420000 && Raw == 10666144);
static inline size_t room() { return zoom() == 1 ? Raw : Small; }

// Only a root read can reserve the slot. One lazily allocated wired buffer
// stays preallocated for the life of the kernel. No VA from a surface or
// device mapping is saved. Writers never wait, allocate, hash or do copyout.
// An expired reader can leave the final wipe to a writer already in flight.
enum : unsigned { Free, Reader, Armed, Writing, Ready, Abandoned };
static unsigned state;
static Packet *packet;
static unsigned generation, start, row, capturedFrame;
static int capturedPid;
static bool fromGop, whole, packed;
static struct { unsigned bytes, pixels, pitch, flags; } layout;
static inline unsigned load() { return __atomic_load_n(&state, __ATOMIC_ACQUIRE); }
static inline void set(unsigned s) { __atomic_store_n(&state, s, __ATOMIC_RELEASE); }
static inline bool change(unsigned old, unsigned next) {
    return __atomic_compare_exchange_n(&state, &old, next, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
static inline int currentWS() { return __atomic_load_n(&pong_metal_pid, __ATOMIC_ACQUIRE); }
static inline bool threadOK() { return !ml_at_interrupt_context() && ml_get_interrupts_enabled(); }
static inline bool expired() { return pong_display_now_ms() - start >= TimeoutMs; }
static void clear() {
    memset(packet, 0, room());
    __asm__ volatile("" ::: "memory");
    set(Free);
}
static void publish(bool complete) {
    if (!change(Writing, complete ? Ready : Armed)) clear(); // Abandoned
}
static bool claim() {
    if (load() != Armed || !change(Armed, Writing)) return false;
    if (!expired()) return true;
    publish(false);
    return false;
}

struct Result {
    int error;
    const char *reason;
};

// Only the serialized display gate accesses this description. Every write
// revokes the old image first. A completed WS black fill qualifies on its
// own merits, never on the strength of an earlier surface.
struct Presented {
    unsigned frame;
    int pid;
    uint64_t pitch;
    bool blank, shrunk; // shrunk: the copy that is being made is of a larger surface, only strip() can read it back
    void invalidate() { pid = 0; blank = false; ++frame; }
    void filled(const void *request, uint64_t stride) {
        int tag = pong_fbsnap_tag(request, true);
        pid = tag > 0 && tag == currentWS() ? tag : 0;
        pitch = stride;
        blank = pid != 0;
    }
    // w and h: the surface. The whole of a larger one fills the panel as well, shrunk.
    int eligible(const void *request, uint32_t format, uint32_t planes,
                 const uint32_t src[4], const uint32_t dst[4], uint32_t w = Width, uint32_t h = Height) {
        shrunk = !native_legacy_is_full_rect(src, Width, Height);
        if (format != 0x42475241 || planes ||
            (shrunk && !(zoom() == 1 && native_legacy_is_full_rect(src, w, h))) ||
            !native_legacy_is_full_rect(dst, Width, Height)) return 0;
        int tag = pong_fbsnap_tag(request, false);
        return tag > 0 && tag == currentWS() ? tag : 0;
    }
    // Called after kickOnce's IRQ, readiness, allocation and descriptor checks.
    uint32_t *begin(int tag) {
        invalidate();
        return tag && !shrunk && threadOK() && claim() ? packet->pixels : nullptr;
    }
    // Only success after the paired stores and the presenter's DSB qualifies.
    void finish(int tag, uint64_t stride, uint32_t *sink, bool success) {
        pid = success ? tag : 0;
        pitch = stride;
        if (!sink) return;
        capturedPid = pid;
        capturedFrame = frame;
        fromGop = false;
        row = 0;
        publish(pid && pid == currentWS());
    }
    // Read existing GOP DRAM in bounded strips under the display gate.
    // Verify both horizontal and vertical replicas at every enlarged pixel.
    // Any newer presentation supersedes all partial results.
    Result strip(const volatile void *base, uint64_t pa, uint64_t bytes) {
        if (!threadOK()) return {EBUSY, "context"};
        if (packed) return {EIO, "linear"};
        if (!pid || pid != currentWS()) return {ECANCELED, "session"};
        if (!base || pa != 0xb8000000ULL || bytes > 0x2b00000 || (uintptr_t(base) | pitch) & 7 ||
            pitch < PanelW * 4 || pitch > bytes / PanelH || pitch * PanelH != bytes ||
            uintptr_t(base) > UINTPTR_MAX - bytes) return {EIO, "mapping"};
        if (!claim()) return {ETIMEDOUT, "claim"};
        if (capturedFrame != frame || capturedPid != pid) row = 0;
        capturedFrame = frame;
        capturedPid = pid;
        fromGop = true;
        const bool same = zoom() == 1;
        const unsigned rows = same ? 48 : 24, end = row + rows < Height ? row + rows : unsigned(Height);
        for (; same && row < end; ++row) {
            const auto *line = reinterpret_cast<const volatile uint64_t *>(
                static_cast<const volatile uint8_t *>(base) + row * pitch);
            for (unsigned x = 0; x < PanelW / 2; ++x) {
                const uint64_t a = line[x];
                if (blank && a != 0xff000000ff000000ULL) {
                    row = 0;
                    publish(false);
                    return {EIO, "blank-mismatch"};
                }
                memcpy(packet->pixels + row * PanelW + 2 * x, &a, sizeof(a));
            }
        }
        for (; row < end; ++row) {
            const auto *line = static_cast<const volatile uint8_t *>(base) + 2 * row * pitch;
            const auto *even = reinterpret_cast<const volatile uint64_t *>(line);
            const auto *odd = reinterpret_cast<const volatile uint64_t *>(line + pitch);
            for (unsigned x = 0; x < Width; ++x) {
                const uint64_t a = even[x], b = odd[x];
                if (a != b || uint32_t(a) != uint32_t(a >> 32) ||
                    (blank && a != 0xff000000ff000000ULL)) {
                    row = 0;
                    publish(false);
                    return {EIO, blank ? "blank-mismatch" : "replica-mismatch"};
                }
                packet->pixels[row * Width + x] = uint32_t(a);
            }
        }
        publish(row == Height);
        return {ETIMEDOUT, "partial"};
    }
};

// One primary display. The mutex protects only the command gate's lifetime.
// A reader tries the display workloop without waiting while holding it.
// Teardown drains at most the current strip before dropping the mapping.
static IOLock *lifetime;
static IOCommandGate *gate;
static OSObject *owner;
static void attach(OSObject *display, IOWorkLoop *loop, IOCommandGate::Action action) {
    if (!loop) return;
    IOLock *lock = __atomic_load_n(&lifetime, __ATOMIC_ACQUIRE);
    if (!lock) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return;
        if (__atomic_compare_exchange_n(&lifetime, &lock, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            lock = fresh;
        else IOLockFree(fresh);
    }
    IOCommandGate *next = IOCommandGate::commandGate(display, action);
    if (!next) return;
    if (loop->addEventSource(next) != kIOReturnSuccess) { next->release(); return; }
    IOLockLock(lock);
    if (!gate) {
        gate = next;
        owner = display;
        next = nullptr;
    }
    IOLockUnlock(lock);
    if (next) { loop->removeEventSource(next); next->release(); }
}
static void detach(OSObject *display) {
    IOLock *lock = __atomic_load_n(&lifetime, __ATOMIC_ACQUIRE);
    if (!lock) return;
    IOCommandGate *old = nullptr;
    IOLockLock(lock);
    if (owner == display) {
        old = gate;
        gate = nullptr;
        owner = nullptr;
    }
    IOLockUnlock(lock);
    if (old) {
        if (auto *loop = old->getWorkLoop()) loop->removeEventSource(old);
        old->release();
    }
}
static Result tryStrip() {
    IOLock *lock = __atomic_load_n(&lifetime, __ATOMIC_ACQUIRE);
    if (!lock) return {ENXIO, "no-display"};
    if (!IOLockTryLock(lock)) return {EBUSY, "display-busy"};
    Result result = {ENXIO, "no-gate"};
    if (gate && gate->attemptCommand(&result) != kIOReturnSuccess)
        result = {EBUSY, "gate-busy"};
    IOLockUnlock(lock);
    return result;
}

// CRC-32/ISO-HDLC over all panel BGRX bytes, in physical row order.
// Ignore unused alpha in both CRCs and the export. The compact payload
// carries one word per 2x2 block, and both CRCs are its own, also when the
// panel shows finer detail. Runs on the requesting thread.
static uint32_t table[256];
static uint32_t wordCRC(uint32_t crc, uint32_t pixel) {
    crc ^= pixel;
    for (unsigned i = 0; i < 4; ++i) crc = table[crc & 255] ^ (crc >> 8);
    return crc;
}
static void halve() {
    auto *out = packet->pixels; // never ahead of the pixels still to be read
    for (unsigned y = 0; y < PanelH; y += 2)
        for (unsigned x = 0; x < PanelW; x += 2) {
            const uint32_t *p = packet->pixels + y * PanelW + x;
            uint32_t even = 0x20002, odd = 0x20002; // two channels each, rounded
            for (unsigned i = 0; i < 4; ++i) {
                const uint32_t v = p[(i >> 1) * PanelW + (i & 1)];
                even += v & 0xff00ff;
                odd += (v >> 8) & 0xff00ff;
            }
            *out++ = ((even >> 2) & 0xff00ff) | (((odd >> 2) & 0xff00ff) << 8);
        }
}
static bool encode() {
    for (unsigned i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (unsigned b = 0; b < 8; ++b) c = (c >> 1) ^ ((c & 1) ? 0xedb88320U : 0);
        table[i] = c;
    }
    if (packed) {
        const auto *p = reinterpret_cast<const uint8_t *>(packet->pixels);
        uint32_t crc = ~0U;
        for (unsigned i = 0; i < layout.bytes; ++i) crc = table[(crc ^ p[i]) & 255] ^ (crc >> 8);
        const int n = snprintf(packet->header, Header, "PFBC 1080x2412 UBWC4 bytes=%u pixels=%u pitch=%u flags=%u gen=%u frame=%u pid=%d ms=%u crc=%08x",
            layout.bytes, layout.pixels, layout.pitch, layout.flags, generation, capturedFrame, capturedPid,
            pong_display_now_ms() - start, ~crc);
        if (n <= 0 || unsigned(n) >= Header) return false;
        memset(packet->header + n, ' ', Header - n);
        packet->header[Header - 1] = '\n';
        return true;
    }
    if (zoom() == 1 && !whole) halve();
    const unsigned z = whole ? 1 : 2, w = PanelW / z, h = PanelH / z;
    uint32_t raw = ~0U, panel = ~0U;
    for (unsigned i = 0; i < w * h; ++i) {
        auto &px = packet->pixels[i];
        px |= 0xff000000U;
        raw = wordCRC(raw, px);
    }
    for (unsigned y = 0; y < PanelH; ++y) {
        const auto *p = packet->pixels + (y / z) * w;
        for (unsigned x = 0; x < PanelW; ++x)
            panel = wordCRC(panel, p[x / z]);
    }
    int n = snprintf(packet->header, Header, whole ?
        "PFB1 1080x2412 BGRX stride=4320 zoom=1 panel=1080x2412 gen=%u frame=%u pid=%d via=%s ms=%u raw=%08x panelCRC=%08x" :
        "PFB1 540x1206 BGRX stride=2160 zoom=2 panel=1080x2412 gen=%u frame=%u pid=%d via=%s ms=%u raw=%08x panelCRC=%08x",
        generation, capturedFrame, capturedPid, fromGop ? "gop" : "cpu",
        pong_display_now_ms() - start, ~raw, ~panel);
    if (n <= 0 || unsigned(n) >= Header) return false;
    memset(packet->header + n, ' ', Header - n);
    packet->header[Header - 1] = '\n';
    return true;
}
static Result take(const void **data, size_t size) {
    if (size != Header && size != Small && ((size != Whole && size != Raw) || zoom() != 1)) return {EINVAL, nullptr};
    if (!threadOK()) return {EBUSY, nullptr};
    if (!change(Free, Reader)) return {EBUSY, "busy"};
    if (!packet) packet = static_cast<Packet *>(IOMallocData(room()));
    if (!packet) { set(Free); return {ENOMEM, "allocation"}; }
    ++generation;
    row = 0;
    whole = size == Whole;
    packed = size == Raw;
    start = pong_display_now_ms();
    set(Armed);
    // Give an arriving presentation first chance. Otherwise service the
    // request directly, even if no more swaps or vsync ticks ever arrive.
    Result status = {ETIMEDOUT, "writer"};
    for (unsigned i = 0; i < TimeoutMs / 5 && !expired(); ++i) {
        IOSleep(5);
        if (load() == Armed) status = tryStrip();
        if (load() == Ready) {
            if (capturedPid != currentWS()) { clear(); return {ECANCELED, "session"}; }
            if (!encode()) { clear(); return {EIO, "header"}; }
            if (capturedPid != currentWS()) { clear(); return {ECANCELED, "session"}; }
            *data = packet;
            return {0, nullptr};
        }
        if (status.error == EIO) break;
    }
    // A writer already in progress owns the wipe until it releases Free.
    if (__atomic_exchange_n(&state, Abandoned, __ATOMIC_ACQ_REL) == Writing)
        return {ETIMEDOUT, "writer"};
    clear();
    return status;
}
} // namespace PongSnap

extern "C" int pong_fbsnap_take(const void **data, size_t size, const char **reason) {
    const auto result = PongSnap::take(data, size);
    *reason = result.reason;
    return result.error;
}
extern "C" void pong_fbsnap_done(void) { PongSnap::clear(); }
