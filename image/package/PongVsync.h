// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once, by pong's build copy of NativeLegacyDisplay.cpp.
// The USB reader and IOKit method observer never take the provider gate.
#pragma once
extern "C" void pong_edge_prime_self(void); // osfmk/kern/sched_clutch.c
extern "C" {
unsigned pong_vsync_enabled = 1;
unsigned pong_display_now_ms(void);
extern int pong_rest; // PongCoreOff.c: kern.pong_rest, bit 0 = this clock
extern unsigned pong_display_blit_us;
void pong_smp_line(const char *);
void pong_vsync_note_vbl(void *, unsigned);
void pong_vsync_mark_state(void *, const OriginalLegacySwapRequest *, unsigned);
}

extern "C" {
// pong-frames: trace points in the kernel's own trace buffer, class 20 subclass 80. Silent unless kdebug is recording.
extern unsigned int kdebug_enable;
extern void kernel_debug(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
}
static inline void pongPoint(unsigned code, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) {
    if (__builtin_expect(kdebug_enable != 0, 0)) kernel_debug(0x14500000u | code << 2, a, b, c, d, 0);
}

namespace PongVsync {
struct Counter {
    unsigned n;
    unsigned get() const { return __atomic_load_n(&n, __ATOMIC_RELAXED); }
    void set(unsigned v) { __atomic_store_n(&n, v, __ATOMIC_RELAXED); }
    unsigned add(unsigned v = 1) { return __atomic_add_fetch(&n, v, __ATOMIC_RELAXED); }
};
static struct {
    Counter running, ticks, missed, vblanks, startCalls, started, ends, endOK, submitted, completed;
    Counter startError, endError, waits, waitError, pid, head, need, ready, blocked, last, presented;
    Counter clients, frameMask, frameSent, frameError, released, releaseError, timeouts, failed;
    Counter initial, request, powered, timerError;
    // All three elapsed-time totals use unsigned microseconds modulo 2^32.
    Counter timed, queueUs, workUs, maxUs;
    Counter early, rests, resumes;
    Counter cleared, aborted;     // the family dropped every swap (timeouts: after 5 s without a picture), or one
    Counter plane, pmState, pmWant, pmCaps, pmCalls, pmError, pmRoot, pmDom, pmMaps, pmRetry;
    Counter gamma, remap, matrix, device, mode, blank, irqSkip;
} counts;
static bool enabled() { return __atomic_load_n(&pong_vsync_enabled, __ATOMIC_RELAXED) != 0; }

// The panel runs at its 120 Hz timing from the boot loader on.
// kern.pong_dpu: 60, 90 or 120 = rate, 200..286 = tick this many 0.1 ms after
// the panel's own refresh, 10/11 = offer one fixed rate / 24 Hz up to the rate.
static unsigned rateHz = 120, phaseUs = 300, variableRate;
static struct { Counter locked, unlocked, periodUs, ageUs, hz; } pace;
static unsigned rate(unsigned boot) { return boot ? __atomic_load_n(&rateHz, __ATOMIC_RELAXED) : 0; }
static bool variable() { return __atomic_load_n(&variableRate, __ATOMIC_RELAXED) != 0; }
static bool request(unsigned n) {
    if (n == 60 || n == 90 || n == 120) __atomic_store_n(&rateHz, n, __ATOMIC_RELAXED);
    else if (n >= 200 && n <= 286) __atomic_store_n(&phaseUs, (n - 200) * 100, __ATOMIC_RELAXED);
    else if (n == 10 || n == 11) __atomic_store_n(&variableRate, n - 10, __ATOMIC_RELAXED);
    else return false;
    return true;
}

// No unaligned request reads, and no driver object addresses in shell output.
template<class T> static T load(const void *p, unsigned off) {
    T value;
    memcpy(&value, static_cast<const uint8_t *>(p) + off, sizeof(value));
    return value;
}
static unsigned word(const void *p, unsigned off) { return load<uint32_t>(p, off); }
static unsigned id(const OriginalLegacySwapRequest *p) { return word(p, 0x474); }
static bool subscribed(const void *p, unsigned type) { return load<const void *>(p, 0x2028 + 16 * type) != nullptr; }
static void power(const void *p) {
    counts.request.set(word(p, 0x21cc));
    counts.powered.set(word(p, 0x21d0));
}
static void listeners(const void *p) {
    counts.clients.set((subscribed(p, 3) << 3) | (subscribed(p, 5) << 5) | (subscribed(p, 7) << 7));
}

static void report(uint64_t nowUs) {
    static uint64_t lastUs;
    static unsigned lastCompleted, lastSubmitted, lastTicks;
    if (!lastUs) lastUs = nowUs;
    if (nowUs - lastUs < 10000000) return;
    unsigned t = counts.ticks.get(), s = counts.submitted.get(), c = counts.completed.get();
    char line[240];
    snprintf(line, sizeof(line),
             "pong-vsync: %llu ms ticks=%u submitted=%u completed=%u total=%u vblanks=%u frameinfo=%u "
             "clients=0x%x mask=0x%x power=%u/%u head=%u\n",
             (nowUs - lastUs) / 1000, t - lastTicks, s - lastSubmitted, c - lastCompleted, c,
             counts.vblanks.get(), counts.frameSent.get(), counts.clients.get(), counts.frameMask.get(),
             counts.request.get(), counts.powered.get(), counts.head.get());
    pong_smp_line(line); // same thread-only mirror as the SMP reporter, preserves pong-quiet
    lastUs = nowUs;
    lastTicks = t;
    lastSubmitted = s;
    lastCompleted = c;
}
} // namespace PongVsync

// 26C5035r IOMobileFramebufferUserClient selectors. A successful selector 5
// is distinct from slot 391 noticing a newly enqueued head or tail.
extern "C" void pong_vsync_method(uint32_t selector, int result, int pid) {
    auto &c = PongVsync::counts;
    pongPoint(4, selector, uint32_t(result), unsigned(pid));
    if (selector == 4) {
        c.startCalls.add();
        if (result) c.startError.set(result);
        else if (c.started.add() == 1) IOLog("pong-vsync: first start pid=%d\n", pid);
    } else if (selector == 5) {
        c.pid.set(pid);
        c.ends.add();
        if (result) c.endError.set(result);
        else c.endOK.add();
    } else if (selector == 6) {
        c.waits.add();
        if (result) c.waitError.set(result);
    }
}
extern "C" int pong_vsync_format(char *buf, size_t size) {
    const auto &c = PongVsync::counts;
    const int used = snprintf(buf, size,
        "ms=%u timed=%u queueUs=%u workUs=%u blitUs=%u maxUs=%u "
        "running=%u ticks=%u missed=%u vblanks=%u started=%u submitted=%u completed=%u frameinfo=%u release=%u "
        "clients=0x%x mask=0x%x initial=%u request=%u powered=%u "
        "plane=%u pmState=%u pmWant=%u pmCaps=0x%x pmCalls=%u pmErr=%x pmRoot=%u pmDom=0x%x pmMaps=%u pmRetry=%u pid=%u starts=%u ends=%u endOK=%u waits=%u "
        "head=%u need=0x%x ready=0x%x blocked=%u last=%u presented=%u timeouts=%u failed=%u "
        "errors(start/end/wait/frame/release/timer)=%x/%x/%x/%x/%x/%x",
        pong_display_now_ms(), c.timed.get(), c.queueUs.get(), c.workUs.get(),
        __atomic_load_n(&pong_display_blit_us, __ATOMIC_RELAXED), c.maxUs.get(),
        c.running.get(), c.ticks.get(), c.missed.get(), c.vblanks.get(), c.started.get(), c.submitted.get(),
        c.completed.get(), c.frameSent.get(), c.released.get(), c.clients.get(), c.frameMask.get(),
        c.initial.get(), c.request.get(), c.powered.get(), c.plane.get(), c.pmState.get(), c.pmWant.get(),
        c.pmCaps.get(), c.pmCalls.get(), c.pmError.get(), c.pmRoot.get(), c.pmDom.get(), c.pmMaps.get(), c.pmRetry.get(),
        c.pid.get(), c.startCalls.get(), c.ends.get(),
        c.endOK.get(), c.waits.get(), c.head.get(), c.need.get(), c.ready.get(), c.blocked.get(), c.last.get(),
        c.presented.get(), c.timeouts.get(), c.failed.get(), c.startError.get(), c.endError.get(),
        c.waitError.get(), c.frameError.get(), c.releaseError.get(), c.timerError.get());
    // Preserve the response if large counter values exhaust the 768-byte sysctl.
    if (used < 0 || (size_t)used >= size) return used;
    const int extra = snprintf(buf + used, size - used,
        " early=%u rests=%u resumes=%u srcCache=inherit gamma=%u remap=%u matrix=%u device=%u mode=%u blank=%u irqSkip=%u cleared=%u aborted=%u",
        c.early.get(), c.rests.get(), c.resumes.get(), c.gamma.get(), c.remap.get(), c.matrix.get(), c.device.get(), c.mode.get(), c.blank.get(), c.irqSkip.get(),
        c.cleared.get(), c.aborted.get());
    if (extra >= 0 && (size_t)extra < size - used) return used + extra;
    buf[used] = 0;
    return used;
}
