// The GPU's own hang alarm (RBBM_HANG_DETECT): the interrupt handler of PongAdrenoCp.cpp and the hang check of NativeAdrenoPublish.cpp, cut out as
// they are, with the real decoder NativeAdrenoIrq, over a model of three registers. The alarm must bring a restart within a tenth of a second and
// close nothing; every other error still stops the GPU.
#undef NDEBUG
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "NativeAdrenoIrq.h"
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_CONTINUE_NULL nullptr
#define NSEC_PER_MSEC 1000000u
enum { GEN7_RBBM_INT_0_MASK = 0x38 };
constexpr uint32_t Hang = 1u << 23, Fence = 1u << 20;
using event_t = const volatile void *;
struct Stop {};
static uint32_t regs[0x1000];
static int rd32(void *, uint32_t r, uint32_t *v) { *v = regs[r]; return 0; }
static int wr32(void *, uint32_t r, uint32_t v) { if (r == 0x37) regs[0x201] &= ~v; else regs[r] = v; return 0; }
static bool wr(uint32_t r, uint32_t v) { return !wr32(nullptr, r, v); }
struct Gpu {
    bool publishing = true, poisoned = false;
    uint32_t irq_gate = 0, irq_count = 0, irq_fatal = 0, irq_cp_status = 0, irq_protect_status = 0, fence_irqs = 0;
    struct { NativeAdrenoRingIo registers{nullptr, wr32, rd32, [](void *) { return 0; }, nullptr, nullptr}; } ops;
    NativeAdrenoIrq irq;
} dev, *gpu = &dev;
struct Awake { bool right = true; };
static void *rescue_call, *switch_call = &switch_call;
static unsigned wakes, passes;
static bool pong_gx_irq_enter() { return true; }
static void pong_gx_irq_leave() {}
static void armcpu_spi_mask(int, bool) {}
static unsigned switches;
static bool thread_call_enter(void *call) { switches += call == switch_call; return true; }
static void thread_wakeup(event_t);
extern "C" bool pong_gpu_irq_failed() { return gpu->irq_fatal; }
extern "C" void native_adreno_gpu_interrupt(uint32_t) {}
extern "C" void native_adreno_gpu_hang();
#include "irq.inc"

static uint64_t ms;                       // the clock
static event_t waiting;
static unsigned left;
static void thread_wakeup(event_t e) { if (e == waiting) ++wakes; }
static void assert_wait_timeout(event_t e, int, unsigned n, unsigned) { waiting = e; left = n; }
static int current_thread() { return 0; }
static void clear_wait(int, int) { left = 0; }
static void (*whileAsleep)();             // what happens during a sleep: true time of an alarm
static void thread_block(void *) {
    const unsigned before = wakes;
    if (left && whileAsleep) { auto f = whileAsleep; whileAsleep = nullptr; f(); if (wakes != before) { ms += 1; waiting = nullptr; return; } }
    ms += left; waiting = nullptr;
}
static void IOLockLock(int) {}
static uint64_t stopAt;
static void IOLockUnlock(int) { if (ms >= stopAt) throw Stop{}; }
static void waitRetireIdleLocked() {}
static unsigned fatals, failures, restarts;
static uint64_t restartedAt;
static bool stopOnFatalLocked() { if (!pong_gpu_irq_failed()) return false; ++fatals; return true; }
static int pong_gpu_state() { return failures ? 6 : 5; }
static int pong_gpu_held_check(void *) { return pong_gpu_irq_failed(); }
static bool pong_gpu_held_stalled(bool may) { return may; }
static void pong_gpu_held_failed() { ++failures; }
static uint32_t native_adreno_recovery[8], native_adreno_stall[64], native_adreno_stall_capture_status, native_adreno_recover_log_count,
    native_adreno_recover_log[8][12];
enum { GpuTraceRecovery };
template <class... A> static void gpuTraceEvent(A...) {}
static char lines[4096];
static void recoveryLine(const char *t) { strcat(strcat(lines, t), "\n"); }
struct NativeAdrenoRecovery { IOReturn status = 0; uint32_t fence = 0, replayed = 0, completed = 0, fault_status = 0; void *guilty = nullptr; };
struct Submit {                           // the two looks of NativeAdrenoSubmit::hangCheck
    uint32_t fence = 7, last = 7, seen = 0;
    IOReturn hangCheck(bool *hung) { *hung = fence == seen && fence < last; seen = fence; return 0; }
    IOReturn recover(void *, void *, void *, NativeAdrenoRecovery *r, uint32_t) { ++restarts; restartedAt = ms; r->fence = fence + 1; fence = last; return gpu->irq.programMask(nullptr); }
    unsigned deadReason() { return 0; }
    bool lastRecoveryStranded() { return false; }
    uint32_t recoveryInfo(unsigned) { return 0; }
} submit;
struct { int lock; Submit *submit = &::submit; void *restart = &submit, *restart_cookie = nullptr, *vm = nullptr; struct Context { void readTtbr0(uint64_t *) {} } *context = nullptr;
    struct { uint64_t (*now_us)(void *) = nullptr; void *cookie = nullptr; } clock; unsigned fault_epoch = 0; struct { void noteFault() {} void noteSuspend() {} } status; } g;
static void publishSharedStatus() {}
static void fencePass(bool) { ++passes; }
using wait_result_t = int;
#include "hang.inc"

static void run(uint64_t until) { stopAt = ms + until; try { nativeAdrenoHangcheck(nullptr, 0); } catch (Stop) {} }
static void raise(uint32_t status, uint32_t cp = 0) { if (!(regs[0x38] & status)) return; regs[0x201] |= status; regs[0x823] = cp; interrupt(nullptr); }
int main() {
    assert(!dev.irq.attach(&dev.ops.registers) && !dev.irq.programMask(nullptr));
    const uint32_t full = NativeAdrenoIrq::mask();
    assert(regs[0x38] == full && (full & Hang));
    run(3000); assert(!restarts && passes <= 7);                                      // at rest: every half second, no more
    // A job that is stuck and the alarm in the middle of a sleep: restarted soon, and nothing is closed
    submit.last = 8; static uint64_t raised;
    whileAsleep = [] { ms += 100; raised = ms; raise(Hang); assert(regs[0x38] == (NativeAdrenoIrq::mask() & ~Hang) && !pong_gpu_irq_failed()); };
    submit.seen = 7;
    run(400); assert(restarts == 1 && !failures && !fatals && !dev.poisoned && regs[0x38] == full && restartedAt - raised <= 50);
    assert(strstr(lines, "hook=1 alarm=1"));
    // The same when the hang check had not yet seen this fence: two looks, 20 ms apart
    submit.fence = 9; submit.last = 10; submit.seen = 3;
    whileAsleep = [] { raised = ms; raise(Hang); };
    run(400); assert(restarts == 2 && restartedAt - raised <= 50);
    // An alarm between the look at the flag and the sleep is not slept over
    submit.fence = 11; submit.last = 12; submit.seen = 11; raise(Hang);
    const uint64_t t = ms; stopAt = ms; try { nativeAdrenoHangcheck(nullptr, 0); } catch (Stop) {} assert(ms == t && restarts == 3);
    // Without an alarm a stuck job is found as before, after at most a second
    submit.fence = 13; submit.last = 14; submit.seen = 0; run(1000); assert(restarts == 4 && strstr(lines, "hook=1 alarm=0"));
    // The GPU goes on by itself: no restart, ten short looks, then the alarm is heard again and the sleeps are long again
    raise(Hang); assert(!(regs[0x38] & Hang)); passes = 0; run(1500);
    assert(restarts == 4 && !failures && regs[0x38] == full && strstr(lines, "alarm without a hang") && passes <= 14);
    // A fence that comes with the alarm is still delivered, and an alarm that is already masked does not come twice
    const uint32_t fences = dev.fence_irqs; raise(Fence | Hang); assert(dev.fence_irqs == fences + 1 && !pong_gpu_irq_failed()); run(700);
    // The CP changed rings: a thread hears of it, once for each time
    assert(!switches); raise(1u << 8); assert(switches == 1 && !pong_gpu_irq_failed()); raise(Fence); assert(switches == 1);
    // A real error together with the alarm, or alone, stops the GPU as before
    raise(Hang | 1u << 24); assert(pong_gpu_irq_failed() && !regs[0x38]);
    dev.irq_fatal = 0; assert(!dev.irq.programMask(nullptr)); raise(1u << 9, 1); assert(pong_gpu_irq_failed() && !regs[0x38]);
    // While the driver starts, the alarm is an error too: nobody could restart the GPU then
    dev.irq_fatal = 0; dev.publishing = false; assert(!dev.irq.programMask(nullptr)); raise(Hang); assert(pong_gpu_irq_failed() && !regs[0x38]);
    dev.publishing = true; pong_gpu_hang_rearm(); assert(!regs[0x38]);                // a dead GPU stays quiet
    puts("PASS alarm: restart within 50 ms, none without a hang, fences delivered, other errors still stop the GPU");
}
