// Included by the board-local ArmCpu overlay after the driver's globals.
// Single producer per counter. No allocation, console calls or locks on IRQ or idle paths.
#include <kern/clock.h>

extern "C" uint32_t pong_ramlog_drops(void);
extern "C" void pong_report_work(void);
extern "C" unsigned pong_smp_report;
extern "C" void pong_smp_line(const char *);
extern "C" uint64_t ml_cpu_up_processors;

namespace PongSmp {
struct Clock {
    uint64_t v, p, span;
    // An EL1 estimate of the effective offset. CNTVOFF_EL2 itself is inaccessible here.
    void read() {
        uint64_t v0, v1, phys;
        __asm__ volatile("isb\n\tmrs %0, cntvct_el0\n\tisb\n\tmrs %1, cntpct_el0\n\tisb\n\tmrs %2, cntvct_el0\n\tisb"
                         : "=&r"(v0), "=&r"(phys), "=&r"(v1) :: "memory");
        span = v1 - v0;
        v = v0 + span / 2;
        p = phys;
    }
};

struct alignas(128) Sample {
    Clock init;
    uint64_t mpidr, firstTick, firstIpi;
    uint32_t midr, hz, ctr, captured, idle, redistOffset;
    int32_t rc;
    uint32_t called;
};
static Sample samples[ARMCPU_SMP_SLOTS];

static void capture(unsigned id) {
    Sample &s = samples[id];
    s.mpidr = __builtin_arm_rsr64("MPIDR_EL1");
    s.midr = (uint32_t)__builtin_arm_rsr64("MIDR_EL1");
    s.hz = (uint32_t)__builtin_arm_rsr64("CNTFRQ_EL0");
    s.ctr = (uint32_t)__builtin_arm_rsr64("CTR_EL0");
    s.init.read();
    __atomic_store_n(&s.captured, 1U, __ATOMIC_RELEASE);
}

static void result(unsigned id, int32_t rc) {
    Sample &s = samples[id];
    __atomic_store_n(&s.rc, rc, __ATOMIC_RELAXED);
    __atomic_store_n(&s.called, 1U, __ATOMIC_RELEASE);
}

static inline void interrupt(unsigned slot, bool timer) {
    Sample &s = samples[slot];
    uint64_t *first = timer ? &s.firstTick : &s.firstIpi;
    if (__atomic_load_n(first, __ATOMIC_RELAXED) == 0)
        __atomic_store_n(first, counter(), __ATOMIC_RELEASE);
}

#include "PongFirst.h"

// Emit immutable startup facts again after the USB backlog wraps.
// A missing sample is distinct from a successful CPU_ON with result zero.
static void detail(unsigned id, uint32_t ready) {
    const Sample &s = samples[id];
    char line[384], rc[24];
    const bool sampled = __atomic_load_n(&s.captured, __ATOMIC_ACQUIRE);
    const bool online = (ready & (1U << id)) != 0;
    if (__atomic_load_n(&s.called, __ATOMIC_ACQUIRE))
        snprintf(rc, sizeof(rc), "%d", __atomic_load_n(&s.rc, __ATOMIC_RELAXED));
    else
        snprintf(rc, sizeof(rc), "%s", id == gBootLogicalId ? "boot" : "none");
    const uint64_t tick = __atomic_load_n(&s.firstTick, __ATOMIC_ACQUIRE);
    const uint64_t ipi = __atomic_load_n(&s.firstIpi, __ATOMIC_ACQUIRE);
    const ml_topology_cpu_t &cpu = ml_get_topology_info()->cpus[id];
    snprintf(line, sizeof(line),
             "\npong-smp cpu%u target=%x cluster=%u CPU_ON=%s fail=%u init=%u midr=%x mpidr=%llx hz=%u D/I=%u/%u "
             "pct=%llu vct=%llu off=%lld span=%llu gic=%u rd=%x firstTick=%llu firstIPI=%llu\n",
             id, cpu.phys_id, (unsigned)cpu.cluster_id, rc, armcpu_smp_fail[id], (unsigned)sampled,
             sampled ? s.midr : 0, sampled ? s.mpidr : 0, sampled ? s.hz : 0,
             sampled ? (4U << ((s.ctr >> 16) & 15)) : 0, sampled ? (4U << (s.ctr & 15)) : 0,
             sampled ? s.init.p : 0, sampled ? s.init.v : 0,
             sampled ? (int64_t)(s.init.p - s.init.v) : 0, sampled ? s.init.span : 0,
             (unsigned)online, online ? s.redistOffset : 0, tick, ipi);
    pong_smp_line(line);
}

static void report(void *, wait_result_t) {
    unsigned n = ml_get_topology_info()->num_cpus;
    if (n > ARMCPU_SMP_SLOTS) n = ARMCPU_SMP_SLOTS;
    // Let first IRQs arrive, then repeat details at +31s, +91s, etc.
    IOSleep(1000);
    for (unsigned seq = 0; ; ++seq) {
        if (!__atomic_load_n(&pong_smp_report, __ATOMIC_RELAXED)) {
            for (unsigned i = 0; i < 10; ++i) { IOSleep(1000); pong_report_work(); }
            continue;
        }
        const uint32_t ready = __atomic_load_n(&gCoreOnlineMask, __ATOMIC_ACQUIRE);
        Clock c;
        const boolean_t state = ml_set_interrupts_enabled(false);
        const unsigned cpu = ml_get_cpu_number_local();
        const uint64_t mat = mach_absolute_time();
        c.read();
        (void)ml_set_interrupts_enabled(state);
        uint64_t ns;
        absolutetime_to_nanoseconds(mat, &ns);
        char line[768];
        int used = snprintf(line, sizeof(line),
                            "\npong-smp seq=%u cpu=%u ms=%llu mat=%llu pct=%llu vct=%llu off=%lld span=%llu "
                            "smp=%u topo=%u ready=%x up=%llx done=%u tick/ipi/idle",
                            seq, cpu, ns / 1000000ULL, mat, c.p, c.v, (int64_t)(c.p - c.v), c.span,
                            armcpu_smp_requested, n, ready, __atomic_load_n(&ml_cpu_up_processors, __ATOMIC_RELAXED),
                            armcpu_cpu_init_completed);
        for (unsigned i = 0; i < n && used > 0 && (size_t)used < sizeof(line) - 2; ++i) {
            used += snprintf(line + used, sizeof(line) - used, " %u=%u/%u/%u", i,
                             armcpu_core_timer[i], armcpu_core_sgi[i],
                             __atomic_load_n(&samples[i].idle, __ATOMIC_RELAXED));
        }
        if (used > 0 && (size_t)used < sizeof(line) - 1) {
            used += snprintf(line + used, sizeof(line) - used, " ipiSent=%llu drainMax=%u longDrains=%u storm=%llu(%u) drops=%u",
                             __atomic_load_n(&armcpu_ipi_sent, __ATOMIC_RELAXED),
                             (unsigned)armcpu_irq_drain_most, (unsigned)armcpu_irq_long_drains,
                             // Interrupts switched off because they never ended, and the last one's number.
                             __atomic_load_n(&armcpu_spi_storm_count, __ATOMIC_ACQUIRE),
                             __atomic_load_n(&armcpu_spi_storm_id, __ATOMIC_RELAXED), pong_ramlog_drops());
        }
        if (used > 0 && (size_t)used < sizeof(line) - 1) {
            line[used] = '\n';
            line[used+1] = 0;
            pong_smp_line(line);
        }
        if (seq == 0 || seq % 6 == 3)
            for (unsigned i = 0; i < n; ++i) { detail(i, ready); replay(i); }
        for (unsigned i = 0; i < 10; ++i) { IOSleep(1000); pong_report_work(); }
    }
}
static void start() {
    thread_t t;
    if (kernel_thread_start(report, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    else IOLog("pong-smp reporter start failed\n");
}
}
