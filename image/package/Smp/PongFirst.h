// Included inside PongSmp after Sample. The first call runs on the registering
// thread, later calls on the single scheduler completion thread. The reporter
// can read only immutable published attempts.
extern "C" uint32_t pong_smp_offline_mask;
extern "C" uint64_t pong_smp_clean(unsigned, unsigned);
// One 128-byte slot per Aff1, shared with start.s. CPU0 initializes once.
// Only fault=1 authorizes decoding an exception, including offset zero.
struct alignas(128) Trace {
    uint32_t step, offset;
    uint64_t esr, elr, far, spsr, sctlr;
    uint32_t fault, mask;
    uint64_t loaded, readback, kva, handler, tcr, ttbr0, cpacr, sp, mpidr;
};
static_assert(sizeof(Trace) == 128 && __builtin_offsetof(Trace, fault) == 48 &&
              __builtin_offsetof(Trace, mpidr) == 120, "start.s slot");
extern "C" Trace pong_smp_vector[];
static void issue(unsigned id, unsigned attempt);

struct Attempt {
    uint64_t start, cost;
    int32_t rc, before, after;
};
struct alignas(128) Boot {
    ArmCpu *cpu;
    uint64_t target, entry;
    bool hvc;
    uint32_t count, stage, outcome;
    uint64_t entered, root;
    uint32_t fix;
    Attempt calls[3];
};
static Boot boots[ARMCPU_SMP_SLOTS];

static void checked(const char *body) {
    // CRC-16/CCITT-FALSE over the exact ASCII body (no leading newline).
    uint16_t crc = 0xffff;
    for (const char *p = body; *p; ++p) {
        crc ^= static_cast<uint16_t>(*p) << 8;
        for (unsigned i = 0; i < 8; ++i)
            crc = static_cast<uint16_t>((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    char line[512];
    snprintf(line, sizeof(line), "\n%s #%04x\n", body, (unsigned)crc);
    pong_smp_line(line);
}

static void callLine(unsigned id, unsigned number) {
    const Attempt &a = boots[id].calls[number - 1];
    char body[144];
    snprintf(body, sizeof(body), "P3 c%u a%u rc=%d aff=%d/%d t=%llu dt=%llu",
             id, number, a.rc, a.before, a.after, a.start, a.cost);
    checked(body);
}

static int32_t aff(const Boot &b) {
    // PSCI AFFINITY_INFO64 at level zero, no power state changes.
    return static_cast<int32_t>(psciCall(b.hvc, 0xc4000004ULL, b.target, 0, 0));
}

static Trace *vectorLine(const Boot &b) {
    return pong_smp_vector + ((b.target >> 8) & 15);
}

static void checkpoint(unsigned id, const char *what, int32_t affinity) {
    Boot &b = boots[id];
    if (!__atomic_load_n(&b.count, __ATOMIC_ACQUIRE)) return;
    Trace *v = vectorLine(b);
    // Invalidate both clean aliases of the two-line slot. Never write it
    // again from the boot CPU, even on an ALREADY_ON retry.
    uintptr_t line = 4UL << ((__builtin_arm_rsr64("CTR_EL0") >> 16) & 15);
    for (uintptr_t p = (uintptr_t)v; p < (uintptr_t)(v + 1); p += line)
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
    const unsigned fault = __atomic_load_n(&v->fault, __ATOMIC_ACQUIRE);
    const unsigned step = __atomic_load_n(&v->step, __ATOMIC_ACQUIRE);
    const uint32_t stage = __atomic_load_n(&b.stage, __ATOMIC_ACQUIRE);
    const uint64_t tick = __atomic_load_n(&b.entered, __ATOMIC_RELAXED);
    char body[480];
    int used = snprintf(body, sizeof(body),
             "P3 c%u %s aff=%d v=%u s=%u fail=%u off=%x target=%llx pa=%llx C=%llu now=%llu fix=%u ex=%u",
             id, what, affinity, step, stage, armcpu_smp_fail[id],
             __atomic_load_n(&pong_smp_offline_mask, __ATOMIC_ACQUIRE), b.target, b.entry,
             tick, counter(), b.fix, fault);
    if (fault == 1 && used > 0 && (size_t)used < sizeof(body))
        snprintf(body + used, sizeof(body) - used,
                 " vec=%x esr=%llx elr=%llx far=%llx spsr=%llx sctlr=%llx esp=%llx",
                 v->offset, v->esr, v->elr, v->far, v->spsr, v->sctlr, v->sp);
    checked(body);
    snprintf(body, sizeof(body),
             "P3 c%u regs v=%u root=%llx/%llx/%llx tt0=%llx tcr=%llx fp=%llx va=%llx handler=%llx mpidr=%llx",
             id, step, b.root, v->loaded, v->readback, v->ttbr0, v->tcr, v->cpacr,
             v->kva, v->handler, v->mpidr);
    checked(body);
}
static const char *status(unsigned result) {
    return result == 1 ? "online" : result == 2 ? "offline" : result == 3 ? "online-slow" : "waiting";
}
static void replay(unsigned id) {
    Boot &b = boots[id];
    unsigned n = __atomic_load_n(&b.count, __ATOMIC_ACQUIRE);
    for (unsigned j = 1; j <= n; ++j) callLine(id, j);
    if (n) checkpoint(id, status(__atomic_load_n(&b.outcome, __ATOMIC_ACQUIRE)), b.calls[n-1].after);
}

extern "C" void pong_smp_timeout(unsigned id, unsigned attempt) {
    Boot &b = boots[id];
    if (!__atomic_load_n(&b.count, __ATOMIC_ACQUIRE)) return;
    checkpoint(id, "timeout", aff(b));
    // Never rerun cpu_start or rewrite the target thread or reset data.
    // A secondary executing C already owns the start. Do not restart it.
    if (attempt < 3 && !__atomic_load_n(&b.stage, __ATOMIC_ACQUIRE))
        issue(id, attempt + 1);
}
extern "C" void pong_smp_outcome(unsigned id, unsigned result) {
    Boot &b = boots[id];
    if (result == 2 && b.cpu) b.cpu->haltCPU();
    __atomic_store_n(&b.outcome, result, __ATOMIC_RELEASE);
    if (__atomic_load_n(&b.count, __ATOMIC_ACQUIRE))
        checkpoint(id, status(result), aff(b));
    else {
        char body[80];
        snprintf(body, sizeof(body), "P3 c%u %s no-CPU_ON", id, status(result));
        checked(body);
    }
}
extern "C" __attribute__((noreturn)) void pong_smp_park(unsigned id) {
    __atomic_store_n(&boots[id].stage, 9U, __ATOMIC_RELEASE);
    parkCore();
}
extern "C" void pong_smp_preflight(unsigned id) {
    Boot &b = boots[id];
    __atomic_store_n(&b.entered, counter(), __ATOMIC_RELAXED);
    __atomic_store_n(&b.stage, 1U, __ATOMIC_RELEASE);
    if (__atomic_load_n(&pong_smp_offline_mask, __ATOMIC_ACQUIRE) & (1U << id)) pong_smp_park(id);
    ArmCpu *cpu = __atomic_load_n(&b.cpu, __ATOMIC_ACQUIRE);
    if (!cpu) pong_smp_park(id);
    cpu->prepareSecondary();
    __atomic_store_n(&b.stage, 2U, __ATOMIC_RELEASE);
    if (__atomic_load_n(&pong_smp_offline_mask, __ATOMIC_ACQUIRE) & (1U << id)) pong_smp_park(id);
}
