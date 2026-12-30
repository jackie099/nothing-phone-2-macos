/* SPDX-License-Identifier: MIT */
/* SM8475 Adreno 730 CP, ZAP (PAS 13), QSMMU V500 48-bit per-process context,
 * CP SMMU aperture, and SPI 300 IRQ bring-up wired to UniXNU's NativeAdreno. */
#include "PongAdrenoCp.h"
#include "PongAdrenoCpProfile.h"
#include "PongAdrenoSmmu.h"
#include "PongAdrenoZap.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoPwrup.h"
#include "AdrenoPM4.h"
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <mach/mach_time.h>
#include <machine/machine_routines.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>

extern "C" const uint8_t PongAdrenoSqeFirmware[], PongAdrenoZapMdt[], PongAdrenoZapCode[], PongAdrenoZapSignature[];
extern "C" const size_t PongAdrenoSqeFirmwareBytes, PongAdrenoZapMdtBytes, PongAdrenoZapCodeBytes, PongAdrenoZapSignatureBytes;
extern "C" uint64_t (*native_adreno_vm_now_us)(void);
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern "C" IOReturn armcpu_spi_mask(uint32_t, bool);
extern "C" int get_preemption_level(void);
// PongGpuIfpc.inc: whether the GPU's core (GX) may sleep, and the right to touch it
extern "C" {
unsigned pong_gx_enter(uint32_t);
unsigned pong_cx_enter(uint32_t);       // while the GPU has power at all (PongGpuPark.h), whether GX sleeps or not
void pong_gx_leave(unsigned);
bool pong_gx_may_sleep(void);
bool pong_gx_keep(void);                // GX stays up until pong_gx_drop(), over many calls and threads
void pong_gx_drop(void);
bool pong_gx_irq_enter(void);
void pong_gx_irq_leave(void);
unsigned pong_gx_irq_blocked(void);
const char *pong_gx_stay(void);
void pong_gx_allow(void);
}
namespace {
/* SM8475 DT gfx3d_user: SID 0 / mask 0x400; gfx3d_lpac: SID 1 / mask 0x400.
 * SQE boots LPAC before consuming the first PM4 packet; both share bank 0.
 * SID 2 / 0x402 belongs to gfx3d_secure and is never leased. */
constexpr uint16_t gpu_sids[] = {0, 0x400, 1, 0x401};
constexpr unsigned gpu_stream_count = sizeof(gpu_sids) / sizeof(*gpu_sids);
constexpr uint32_t SmmuContextFaultMask = 0xc00001feu;
extern "C" void native_adreno_gpu_interrupt(uint32_t);
extern "C" void native_adreno_gpu_hang();
extern "C" bool native_adreno_preempt_irq();
struct Device {
    NativeAdrenoSubmit *submit=nullptr;
    NativeAdrenoAbiDeviceInfo info{};
    NativeAdrenoRingClock clock{};
    bool publishing=false;
    PongCpOps ops{};
    NativeAdrenoGmuContextReport ctx_report{};
    NativeAdrenoGpuBuffer gpu_buffers[GpuBufferCount]{};
    volatile uint8_t *gpu_cpu[GpuBufferCount]{};
    NativeAdrenoMemory metadata;
    NativeAdrenoRing ring,second;       // the second is for work that lets the desktop go first (kern.pong_gpu_preempt)
    NativeAdrenoCpInit init;
    NativeAdrenoTimer timer;
    NativeAdrenoIrq irq;
    IOLock *scm_lock = nullptr;
    uint32_t irq_fatal = 0, irq_count = 0, irq_cp_status = 0, irq_protect_status = 0;
    uint32_t irq_gate = 0x80000000u, fence_irqs = 0;
    OSSharedPtr<IOMemoryMap> zap_map;
    PongZapState zap{};
    size_t bank_offset = 0;
    unsigned slots[gpu_stream_count] = {};      // the SMMU's places for gpu_sids
    unsigned input_bits = 0, output_bits = 0;
    bool prepared = false, started = false, poisoned = false, irq_attached = false;
    bool ifpc = false;      // the GMU was told of IFPC (pong-gpu-ifpc)
};

Device *gpu = nullptr;

// GX stays up while one of these lives. Each register does that for itself too (gpu_read), but one wait for the GMU is better than thirty.
struct Awake {
    const unsigned right=pong_gx_enter(0);
    Awake()=default;
    ~Awake() {pong_gx_leave(right);}
    Awake(const Awake &)=delete;
    Awake &operator=(const Awake &)=delete;
};

static uint64_t now(void *)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
static uint64_t vm_now() { return now(nullptr); }

static int idle(void *)
{
    if (gpu->irq_attached && ml_get_interrupts_enabled() && !ml_at_interrupt_context() && !get_preemption_level()) {
        const uint32_t before = __atomic_load_n(&gpu->irq_count, __ATOMIC_ACQUIRE);
        assert_wait_timeout(event_t(&gpu->irq_count), THREAD_UNINT, 1, NSEC_PER_MSEC);
        if (__atomic_load_n(&gpu->irq_count, __ATOMIC_ACQUIRE) != before)
            thread_wakeup(event_t(&gpu->irq_count));
        thread_block(THREAD_CONTINUE_NULL);
    } else {
        IODelay(20);
    }
    return 0;
}

static void note(const char *phase, unsigned result, uint64_t a = 0, uint64_t b = 0)
{
    gpu->ops.record(phase, result, a, b);
}

static uint32_t rd(uint32_t reg)
{
    uint32_t v = 0;
    if (gpu->ops.registers.read32(gpu->ops.registers.cookie, reg, &v)) gpu->poisoned = true;
    return v;
}
static bool wr(uint32_t reg, uint32_t value)
{
    return !gpu->ops.registers.write32(gpu->ops.registers.cookie, reg, value);
}
static bool wr64(uint32_t reg, uint64_t value)
{
    return wr(reg, uint32_t(value)) && wr(reg + 1, uint32_t(value >> 32));
}
static uint32_t sr(size_t at)
{
    uint32_t v = 0;
    if (gpu->ops.smmu.read32(gpu->ops.smmu.cookie, at, &v)) gpu->poisoned = true;
    return v;
}
static bool sw(size_t at, uint32_t v)
{
    return !gpu->ops.smmu.write32(gpu->ops.smmu.cookie, at, v);
}

static uint32_t classifyIrq(uint32_t status, uint32_t cp_status)
{
    constexpr uint32_t kKnown = (1u << 0) | (1u << 1) | (1u << 6) | (1u << 7) | (1u << 8) | (1u << 9) |
        (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 15) | (1u << 16) |
        (1u << 17) | (1u << 18) | (1u << 20) | (1u << 21) | (1u << 22) | (1u << 23) | (1u << 24) |
        (1u << 25) | (1u << 28) | (1u << 29) | (1u << 30) | (1u << 31);
    uint32_t flags = 0;
    if (status & (1u << 20)) flags |= NativeAdrenoIrqFence;
    if (status & (1u << 8)) flags |= NativeAdrenoIrqPreempt;
    if (status & (1u << 0)) flags |= NativeAdrenoIrqIdle;
    if (status & (1u << 23)) flags |= NativeAdrenoIrqHang;
    if (status & ((1u << 24) | (1u << 25))) flags |= NativeAdrenoIrqUche;
    if (status & ((1u << 1) | (1u << 6) | (1u << 7) | (1u << 22))) flags |= NativeAdrenoIrqBusError;
    if (status & ((1u << 28) | (1u << 29))) flags |= NativeAdrenoIrqSecurity;
    if ((status & (1u << 9)) && (cp_status & NativeAdrenoIrq::cpErrorMask())) flags |= NativeAdrenoIrqCpError;
    if (status & ~kKnown) flags |= NativeAdrenoIrqUnknown;
    // The hang detector alone is no fault once apps use the GPU: the hang check restarts it.
    if (flags & (NativeAdrenoIrqCpError | NativeAdrenoIrqUche | NativeAdrenoIrqBusError | NativeAdrenoIrqSecurity |
                 NativeAdrenoIrqUnknown | (gpu->publishing ? 0u : uint32_t(NativeAdrenoIrqHang))))
        flags |= NativeAdrenoIrqFatal;
    return flags;
}

// The hard IRQ acknowledges RBBM and latches its status and CP cause. Read
// the remaining state from the worker or under the service lock while GX is
// held. Never resume a stalled translation or clear a syndrome from here.
static uint64_t pair32(uint32_t hi, uint32_t lo)
{
    return (uint64_t(hi) << 32) | lo;
}

#include "PongHang.inc"
static bool faulted(bool stalled=false,bool preserve=false)
{
    if (!gpu || gpu->poisoned) return true;
    const size_t cb = gpu->bank_offset;
    const uint32_t fsr = sr(cb + 0x58), global = sr(0x48);
    const uint32_t irq = rd(GEN7_RBBM_INT_0_STATUS), cp = rd(GEN7_CP_HW_FAULT);
    const uint32_t cpirq = (irq & (1u << 9)) ? rd(GEN7_CP_INTERRUPT_STATUS) : 0;
    const uint32_t captured = __atomic_load_n(&gpu->irq_fatal, __ATOMIC_ACQUIRE);
    // Once apps use the GPU, a terminated page fault of an app (TF, AFF, PF, MULTI) is never fatal, also when it comes in between
    // pong_clear_user_fault and this check; the next check clears it. Before that every fault is ours and stops the bring-up.
    const uint32_t fault = fsr & SmmuContextFaultMask & ~(gpu->publishing ? 0x8000000eu : 0u);
    if (!stalled && !fault && !(global & 0x3ffu) && !cp && !captured &&
        !(classifyIrq(irq, cpirq) & NativeAdrenoIrqFatal)) return gpu->poisoned;

    // Read even for FSR = 0x400 (format only). FAR and FSYNR may then be stale.
    const uint64_t far = pair32(sr(cb + 0x64), sr(cb + 0x60));
    const uint32_t syn0 = sr(cb + 0x68), syn1 = sr(cb + 0x6c);
    const uint32_t live = (irq & (1u << 9)) ? cpirq : rd(GEN7_CP_INTERRUPT_STATUS);
    const uint32_t saved = __atomic_load_n(&gpu->irq_cp_status, __ATOMIC_ACQUIRE);
    const uint32_t cause = live | saved;
    const uint32_t protect = rd(GEN7_CP_PROTECT_STATUS) |
        __atomic_load_n(&gpu->irq_protect_status, __ATOMIC_ACQUIRE);
    const uint32_t bvProtect = rd(GEN7_CP_BV_PROTECT_STATUS);
    const uint32_t bvFault = rd(GEN7_CP_BV_HW_FAULT);
    const uint32_t rptr = rd(GEN7_CP_RB_RPTR), wptr = rd(GEN7_CP_RB_WPTR);
    // A7XX dword indices from registers/adreno/a6xx.xml. BV REM is
    // three words after BASE, unlike BR.
    const uint32_t bvRptr = rd(0xa66), status = rd(GEN7_RBBM_STATUS);
    const auto base = [](uint32_t reg){return pair32(rd(reg+1),rd(reg));};
    const uint64_t ib1 = base(GEN7_CP_IB1_BASE), ib2 = base(GEN7_CP_IB2_BASE);
    const uint32_t rem1 = rd(GEN7_CP_IB1_REM_SIZE), rem2 = rd(GEN7_CP_IB2_REM_SIZE);
    const uint64_t bv1 = base(0xa6d), bv2 = base(0xa71);
    const uint32_t brem1 = rd(0xa70), brem2 = rd(0xa74);
    const uint64_t roq = pair32(rd(0x949),rd(0x94a)), bvRoq = pair32(rd(0xa90),rd(0xa91));
    const uint32_t asid = sr(cb + 0x24) >> 16, context = sr(cb + 0x34);
    const uint32_t tcr = sr(cb + 0x30), tcr2 = sr(cb + 0x10), mair = sr(cb + 0x38);
    // KGSL gen7_cp_hw_err_callback. Select SQE status slot 1 only on
    // the reporting engine. This is a possible opcode, not a PC.
    uint32_t br=0,bv=0,valid=0;
    if ((cause & 1) && wr(GEN7_CP_SQE_STAT_ADDR,1)) {
        br=rd(GEN7_CP_SQE_STAT_DATA);
        if (!gpu->poisoned) valid|=1;
    }
    if ((cause & (1u<<13)) && wr(GEN7_CP_BV_SQE_STAT_ADDR,1)) {
        bv=rd(GEN7_CP_BV_SQE_STAT_DATA);
        if (!gpu->poisoned) valid|=2;
    }
    uint64_t addr=0;
    uint32_t count=0;
    const auto packet=gpu->ring.ibBefore(rptr,&addr,&count);
    note("CP/SMMU fault",stalled?2:1,pair32(fsr,global),pair32(irq|captured,cp));
    note("CP cause/protect",cause,pair32(protect,bvProtect),pair32(rptr,wptr));
    note("GPU CB0 FSR FAR FSYNR",fsr,far,pair32(syn0,syn1));
    note("GPU CB0 ASID CONTEXTIDR MAIR TCR TCR2",asid,pair32(context,mair),pair32(tcr,tcr2));
    note("CP HW_FAULT INTERRUPT_STATUS",cp,pair32(live,saved),pair32(bvFault,status));
    note("CP RB_RPTR WPTR",bvRptr,rptr,wptr);
    note("CP ring IB dwords",unsigned(packet),addr,count);
    note("CP IB1_BASE REM",rem1,ib1);
    note("CP IB2_BASE REM",rem2,ib2);
    note("CP ROQ IB1 IB2 BR BV",0,roq,bvRoq);
    note("CP BV IB1_BASE REM",brem1,bv1);
    note("CP BV IB2_BASE REM",brem2,bv2);
    note("CP SQE possible opcode BR BV",valid,br,bv);
    if (gpu->poisoned) note("FAIL incomplete fault snapshot",1);
    if(stalled && gpu->publishing)
        pongSnapshot(rptr,bvRptr,wptr,status,ib1,ib2,rem1,rem2,!packet && addr==ib1?count:0u);
    if(preserve && !gpu->poisoned && !fault && !(global&0x3ffu)
       && !cp && !captured && !bvFault && !protect && !bvProtect &&
       !(classifyIrq(irq,cpirq)&NativeAdrenoIrqFatal))return false;
    gpu->poisoned=true;
    return true;
}

// The interrupt came while GX was going down, so its handler could not look at it. It is a level and stays: masked at the GIC there, let
// in again here with GX held. Four in a row that way and something is wrong with the GMU.
static thread_call_t rescue_call;
static void rescue(thread_call_param_t,thread_call_param_t)
{
    struct Powered {
        const unsigned right=pong_cx_enter(GEN7_RBBM_INT_0_STATUS);
        ~Powered() {pong_gx_leave(right);}
    } powered;
    if (!powered.right) return;     // Parked: nothing is left to handle, and the way back lets the interrupt in again
    const Awake up;
    if (!up.right || pong_gx_irq_blocked()>=4) {
        __atomic_fetch_or(&gpu->irq_fatal, 0x80000000u, __ATOMIC_RELEASE);
        IOLog("pong-gpu: FAIL IRQ blocked by the GMU's fence, GX %s\n",up.right?"held":"not granted");
        native_adreno_gpu_interrupt(0);
        return;
    }
    const uint32_t before=__atomic_load_n(&gpu->irq_count,__ATOMIC_ACQUIRE);
    (void)armcpu_spi_mask(332,false);
    for (unsigned ms=0;ms<10 && __atomic_load_n(&gpu->irq_count,__ATOMIC_ACQUIRE)==before;ms++) IOSleep(1);
}

// The CP changed rings (CP_SW). What is left to do takes the driver's lock, so a thread does it, as a6xx_preempt_irq() does under its own.
static thread_call_t switch_call;
static void switched(thread_call_param_t,thread_call_param_t) {(void)native_adreno_preempt_irq();}

// ArmCpu registrations are permanent. Closing admission and draining all
// prior admissions is required before GX is released, including on error.
static void interrupt(void *)
{
    const uint32_t gate=__atomic_fetch_add(&gpu->irq_gate,1u,__ATOMIC_SEQ_CST);
    if (gate & 0x80000000u) {
        __atomic_fetch_sub(&gpu->irq_gate,1u,__ATOMIC_SEQ_CST);
        return;
    }
    if (!pong_gx_irq_enter()) {
        (void)armcpu_spi_mask(332,true);
        (void)thread_call_enter(rescue_call);
        __atomic_fetch_sub(&gpu->irq_gate,1u,__ATOMIC_SEQ_CST);
        return;
    }
    NativeAdrenoIrqResult result = {};
    const IOReturn status = gpu->irq.handle(&result);
    __atomic_fetch_add(&gpu->irq_count, 1, __ATOMIC_RELAXED);
    thread_wakeup(event_t(&gpu->irq_count));
    if (!status && (result.flags & NativeAdrenoIrqFence))
        __atomic_fetch_add(&gpu->fence_irqs, 1u, __ATOMIC_RELEASE);
    if (!status && (result.flags & NativeAdrenoIrqHang) && !(classifyIrq(result.status, result.cp_status) & NativeAdrenoIrqFatal)) {
        // Nothing in the GPU has moved for 0xcfffff cycles. As a6xx_fault_detect_irq() and the maker's driver: no second alarm, and the
        // hang check looks at once and restarts the GPU, which sets the mask anew.
        gpu->ops.registers.write32(gpu->ops.registers.cookie, GEN7_RBBM_INT_0_MASK, NativeAdrenoIrq::mask() & ~(1u << 23));
        gpu->ops.registers.barrier(gpu->ops.registers.cookie);
        native_adreno_gpu_hang();
    } else if (status || (result.flags & NativeAdrenoIrqFatal)) {
        __atomic_fetch_or(&gpu->irq_cp_status, result.cp_status, __ATOMIC_RELAXED);
        __atomic_fetch_or(&gpu->irq_protect_status, result.protect_status, __ATOMIC_RELAXED);
        __atomic_fetch_or(&gpu->irq_fatal, result.status ? result.status : 0x80000000u, __ATOMIC_RELEASE);
        gpu->ops.registers.write32(gpu->ops.registers.cookie, GEN7_RBBM_INT_0_MASK, 0);
        gpu->ops.registers.barrier(gpu->ops.registers.cookie);
    }
    pong_gx_irq_leave();
    if (!status && (result.flags & NativeAdrenoIrqPreempt)) (void)thread_call_enter(switch_call);
    native_adreno_gpu_interrupt(result.status);
    __atomic_fetch_sub(&gpu->irq_gate,1u,__ATOMIC_SEQ_CST);
}

/* Ring, memptrs, pwrup, SQE, and scratch are mapped Normal-NC in the SMMU and
 * write-combined on the CPU via IODeviceMemory, so only ordering is required. */
static int publish_ring(void *, const volatile uint32_t *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static int acquire_fence(void *, volatile uint32_t *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static bool wait_fence(uint32_t fence)
{
    const NativeAdrenoRingClock clock{nullptr, now, idle};
    uint32_t observed = 0;
    const auto result = gpu->ring.wait(fence, &clock, 500000, &observed);
    note("CP fence", result, fence, observed);
    if (result != NativeAdrenoRingFenceComplete) {
        note("CP fence fail", rd(GEN7_RBBM_INT_0_STATUS),
             (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR),
             (uint64_t(rd(GEN7_RBBM_STATUS)) << 32) | rd(GEN7_CP_HW_FAULT));
    }
    const bool failed = faulted();
    return result == NativeAdrenoRingFenceComplete && !failed;
}

static bool wait_bootstrap(uint32_t wptr, const char *phase)
{
    const uint64_t begin = now(nullptr);
    while (now(nullptr) - begin < 2000000) {
        if (faulted()) return false;
        if (rd(GEN7_CP_RB_RPTR) == wptr && !(rd(GEN7_RBBM_STATUS) & (1u << 23))) {
            note(phase, 0, wptr, rd(GEN7_RBBM_STATUS));
            return true;
        }
        IOSleep(1);
    }
    note(phase, 1, (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR),
         (uint64_t(rd(GEN7_RBBM_STATUS)) << 32) | rd(GEN7_CP_HW_FAULT));
    (void)faulted();
    return false;
}

static int scm4(uint32_t fn, uint32_t info, uint64_t p0, uint64_t p1, uint64_t p2, uint64_t p3,
                int32_t *transport, int64_t *result)
{
    if (!gpu || !gpu->scm_lock) return 1;
    IOLockLock(gpu->scm_lock);
    const uint64_t begin = now(nullptr);
    int rc = 1;
    for (unsigned busy = 0; busy < 200 && now(nullptr) - begin < 10000000ULL; ++busy) {
        uint64_t first = fn, a6 = 0;
        int64_t out_x0 = -1;
        int64_t out_x1 = 0;
        unsigned resumes = 0;
        for (; resumes < 100000 && now(nullptr) - begin < 10000000ULL;) {
            register uint64_t x0 __asm__("x0") = first;
            register uint64_t x1 __asm__("x1") = info;
            register uint64_t x2 __asm__("x2") = p0;
            register uint64_t x3 __asm__("x3") = p1;
            register uint64_t x4 __asm__("x4") = p2;
            register uint64_t x5 __asm__("x5") = p3;
            register uint64_t x6 __asm__("x6") = a6;
            register uint64_t x7 __asm__("x7") = 0;
            __asm__ volatile("smc #0"
                : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                :
                : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
            out_x0 = int64_t(x0);
            out_x1 = int64_t(x1);
            if (x0 == 1) {
                /* Exact Qualcomm SMCCC QCOM_SCM_INTERRUPTED resume: x0 = 1, x6 = session. */
                first = 1;
                a6 = x6;
                ++resumes;
                continue;
            }
            break;
        }
        if (out_x0 == -12) {
            IOSleep(30);
            continue;
        }
        if (out_x0 != 1) {
            *transport = int32_t(out_x0);
            *result = out_x1;
            rc = 0;
        }
        break;
    }
    IOLockUnlock(gpu->scm_lock);
    return rc;
}

static int scm(void *, uint32_t fn, uint32_t info, const uint64_t args[3], int32_t *transport, int64_t *result)
{
    int err=scm4(fn, info, args[0], args[1], args[2], 0, transport, result);
    note("PAS13 SCM",err?1:uint32_t(*transport),fn,uint64_t(*result));
    return err;
}

static int zap_ready(void *) { return gpu->ring.outstanding() || faulted(); }
static int zap_publish(void *, const PongZapMemory *, size_t)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static bool authorize()
{
    // The Pong GPU ucode reservation occupies the last 8K of a 16K page.
    // A kernel-only subrange. Never expose or initialize a rounded page.
    if (gpu->metadata.allocate(4096, gpu->output_bits, true, 4096) || gpu->metadata.makeWriteCombined()) {
        note("ZAP meta alloc fail", 1, gpu->output_bits);
        return false;
    }
    OSSharedPtr<IOMemoryDescriptor> memory(
        IOMemoryDescriptor::withPhysicalAddress(PongZapReservedPhysical, PongZapReservedBytes, kIODirectionInOut),
        OSNoRetain);
    if (memory)
        gpu->zap_map = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapWriteCombineCache), OSNoRetain);
    if (!gpu->zap_map || gpu->zap_map->getLength()!=PongZapReservedBytes ||
        (gpu->zap_map->getVirtualAddress()&0x3fff)!=(PongZapReservedPhysical&0x3fff)) {
        note("ZAP reserved map fail", 1, PongZapReservedPhysical, PongZapReservedBytes);
        return false;
    }
    PongZapConfig c = {
        PongAdrenoZapMdt, PongAdrenoZapMdtBytes,
        PongAdrenoZapSignature, PongAdrenoZapSignatureBytes, 2,
        PongAdrenoZapCode, PongAdrenoZapCodeBytes, 1,
        {static_cast<volatile uint8_t *>(gpu->metadata.mapping()), gpu->metadata.spans()[0].physical, 4096},
        {reinterpret_cast<volatile uint8_t *>(gpu->zap_map->getVirtualAddress()), PongZapReservedPhysical, PongZapReservedBytes}
    };
    PongZapOps ops = {nullptr, 64, zap_ready, zap_publish, scm};
    PongZapResult r = {};
    const auto status = PongAdrenoStartZap(&ops, &c, &gpu->zap, &r);
    note("PAS13 ZAP auth", status, (uint64_t(r.phase) << 32) | uint32_t(r.transport), uint64_t(r.secure_result));
    return status == PongZapSuccess;
}

// Worker only. Never take the console lock from interrupt() or its callbacks.
static bool cp_failed(const char *step, uint64_t a=0, uint64_t b=0)
{
    note(step,1,a,b);
    return false;
}

static IOReturn cp_error(const char *step, IOReturn status=kIOReturnIOError, uint64_t a=0, uint64_t b=0)
{
    note(step,unsigned(status),a,b);
    return status;
}

// System cache (PongLlcc.c): the number that the GPU's bus puts on its requests, as Linux's a7xx_llc_activate(). 0: no part of it.
static uint32_t gpu_slc;
static bool slc_route()
{
    const uint32_t id=__atomic_load_n(&gpu_slc,__ATOMIC_ACQUIRE);
    return wr(0x3c02,id*0x02108421u) && wr(0x3c01,id ? id<<10 | 1u<<8 : 0);     // GBIF_SCACHE_CNTL1, _CNTL0
}

static bool hardware_init()
{
    if (!wr(GEN7_GBIF_HALT, 0) || !wr(GEN7_RBBM_GBIF_HALT, 0)) return cp_failed("FAIL CP GBIF release");
    const uint32_t cx = rd(GEN7_GBIF_HALT), gx = rd(GEN7_RBBM_GBIF_HALT);
    note("GBIF released", 0, (uint64_t(cx) << 32) | gx,
         (uint64_t(rd(GEN7_GBIF_HALT_ACK)) << 32) | rd(GEN7_RBBM_GBIF_HALT_ACK));
    if (!wr(GEN7_RBBM_SECVID_TSB_CNTL, 0) || !wr64(GEN7_RBBM_SECVID_TSB_TRUSTED_BASE_LO, 0) ||
        !wr(GEN7_RBBM_SECVID_TSB_TRUSTED_SIZE, 0))
        return cp_failed("FAIL CP TSB setup");
    for (const auto &p : PongCpGbif)
        if (!wr(p[0], p[1])) return cp_failed("FAIL CP GBIF config",p[0]);
    if (gpu_slc && !slc_route()) return cp_failed("FAIL CP system cache route");
    if (!wr(GEN7_RBBM_INT_0_MASK, 0) || !wr(GEN7_UCHE_GBIF_GX_CONFIG, 0x10240e0) ||
        !wr(GEN7_RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffff) ||
        !wr64(GEN7_UCHE_TRAP_BASE_LO, 0x1fffffffff000ULL) ||
        !wr64(GEN7_UCHE_WRITE_THRU_BASE_LO, 0x1fffffffff000ULL) ||
        !wr(GEN7_UCHE_CACHE_WAYS, 0x800000) || !wr(GEN7_UCHE_CMDQ_CONFIG, 0x6690e) ||
        !wr(GEN7_CP_AHB_CNTL, 1) || !wr(GEN7_RBBM_PERFCTR_CNTL, 1))
        return cp_failed("FAIL CP UCHE setup");
    const uint32_t bank = (PongAdrenoHighestBankBit - 13) & 3;
    if (!wr(GEN7_RB_NC_MODE_CNTL, (1u << 11) | (1u << 4) | (bank << 1)) ||
        !wr(GEN7_TPL1_NC_MODE_CNTL, bank << 1) || !wr(GEN7_SP_NC_MODE_CNTL, (2u << 4) | (bank << 1)) ||
        !wr(GEN7_UCHE_MODE_CNTL, bank << 21) ||
        !wr(GEN7_RBBM_INTERFACE_HANG_INT_CNTL, (1u << 30) | 0xcfffff) || !wr(GEN7_UCHE_CLIENT_PF, 0x81) ||
        !wr(GEN7_RB_CMP_DBG_ECO_CNTL, rd(GEN7_RB_CMP_DBG_ECO_CNTL) | (1u << 11)) ||
        !wr(GEN7_RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE, 1) || !wr(GEN7_CP_PROTECT_CNTL, 11))
        return cp_failed("FAIL CP bank/protect setup");
    for (uint32_t pipe = 1; pipe <= 2; pipe++)
        if (!wr(GEN7_CP_APERTURE_CNTL_HOST, pipe << 12) || !wr(GEN7_GRAS_NC_MODE_CNTL, bank << 5))
            return cp_failed("FAIL CP aperture",pipe);
    if (!wr(GEN7_CP_APERTURE_CNTL_HOST, 0) || !wr(GEN7_RBBM_NC_MODE_CNTL, 1)) return cp_failed("FAIL CP aperture restore");
    for (const auto &p : PongCpProtect)
        if (!wr(p[0], p[1])) return cp_failed("FAIL CP protect",p[0]);
    if (!wr(GEN7_CP_APRIV_CNTL, 0x6f) || !wr(GEN7_CP_BV_APRIV_CNTL, 0xf) || !wr(GEN7_CP_LPAC_APRIV_CNTL, 0xf) ||
        !wr(GEN7_CP_CHICKEN_DBG, 1) || !wr(GEN7_CP_BV_CHICKEN_DBG, 1) || !wr(GEN7_CP_LPAC_CHICKEN_DBG, 1) ||
        !wr(GEN7_GPU_GMU_AO_GMU_CGC_MODE_CNTL, 0x20000) || !wr(GEN7_GPU_GMU_AO_GMU_CGC_DELAY_CNTL, 0x10111) ||
        !wr(GEN7_GPU_GMU_AO_GMU_CGC_HYST_CNTL, 0x5555))
        return cp_failed("FAIL CP APRIV/CGC");
    for (const auto &p : PongCpHwcg)
        if (!wr(p[0], p[1])) return cp_failed("FAIL CP HWCG",p[0]);
    if (!wr(GEN7_RBBM_CLOCK_CNTL, 0x8aa8aa82) || rd(GEN7_RBBM_CLOCK_CNTL) != 0x8aa8aa82) return cp_failed("FAIL CP clock control");
    // What the SQE writes back whenever GX comes up again (CP_ME_INIT names the list): first the registers that only IFPC loses, then those
    // that preemption loses too. The same registers as in KGSL's two lists for gen7. PongCpRestore lacks UCHE_GMEM_RANGE_MIN and _MAX.
    // Without IFPC the list stays as it was.
    constexpr unsigned known = sizeof(PongCpRestore) / sizeof(*PongCpRestore), protects = 48, most = 4 + protects;
    const unsigned count = gpu->ifpc ? known + 4 : known, sleepers = gpu->ifpc ? most : 0;
    uint32_t regs[known + 4] = {}, values[known + 4] = {}, sleep_regs[most] = {
        0xb604 /* TPL1_NC_MODE_CNTL */, 0x843 /* CP_DBG_ECO_CNTL */, 0x84f /* CP_PROTECT_CNTL */, 0x98d /* CP_AHB_CNTL */}, sleep_values[most] = {};
    for (unsigned i = 0; i < protects; i++) sleep_regs[4 + i] = 0x850 + i;     // CP_PROTECT_REG
    for (unsigned i = 0; i < count; i++) regs[i] = i < known ? PongCpRestore[i] : 0xe0b + (i - known);
    for (unsigned i = 0; i < count; i++) values[i] = rd(regs[i]);
    for (unsigned i = 0; i < sleepers; i++) sleep_values[i] = rd(sleep_regs[i]);
    const uint32_t dynamic[] = {0, GEN7_RBBM_PERFCTR_CNTL, 1};
    size_t written = 0;
    static uint8_t pwrup_buf[GpuPageBytes];
    bzero(pwrup_buf, sizeof(pwrup_buf));
    const NativeAdrenoPwrupCounts counts = {sleepers, count, 1};
    if (NativeAdrenoPwrupList::pack(counts, sleep_regs, sleep_values, regs, values, dynamic,
                                    pwrup_buf, sizeof(pwrup_buf), &written))
        return cp_failed("FAIL CP restore list pack");
    for (size_t i = 0; i < sizeof(pwrup_buf); ++i) gpu->gpu_cpu[3][i] = pwrup_buf[i];
    __asm__ volatile("dsb sy" ::: "memory");
    if (gpu->poisoned) return cp_failed("FAIL CP register readback");
    return true;
}
} // namespace

extern "C" int pong_pas1(unsigned cmd,uint64_t a,uint64_t b)
{
    if (cmd!=1 && cmd!=2 && cmd!=5) return -1;
    int32_t transport=-1;
    int64_t secure=-1;
    const unsigned info=cmd==1 ? 0x82 : cmd==2 ? 3 : 1;
    int rc=scm4(0x42000200u|cmd,info,1,a,b,0,&transport,&secure);
    IOLog("pong-adsp: PAS1 cmd=%u rc=%d x0=%d x1=%lld\n",cmd,rc,transport,(long long)secure);
    return rc || transport || secure;
}

// The sensor DSP is PAS id 12. Same three calls, same argument layout.
extern "C" int pong_pas12(unsigned cmd,uint64_t a,uint64_t b)
{
    if (cmd!=1 && cmd!=2 && cmd!=5) return -1;
    int32_t transport=-1;
    int64_t secure=-1;
    const unsigned info=cmd==1 ? 0x82 : cmd==2 ? 3 : 1;
    int rc=scm4(0x42000200u|cmd,info,12,a,b,0,&transport,&secure);
    IOLog("pong-slpi: PAS12 cmd=%u rc=%d x0=%d x1=%lld\n",cmd,rc,transport,(long long)secure);
    return rc || transport || secure;
}

// The video decoder's firmware is PAS id 9. Its calls come from a table with fixed arguments (Iris/PongIris.h, enum iris_scm):
// the caller only names one, and gives the address of the headers for the second. 0, or nonzero for a refusal.
extern "C" int pong_iris_scm(unsigned call,uint64_t metadata,int64_t *answer)
{
    static const struct {uint32_t function, info; uint64_t argument[4];} calls[]={
        {0x42000207, 1, {9}},                                                   // is it supported: answers 1
        {0x42000201, 0x82, {9}},                                                // headers and hashes, by address
        {0x42000202, 3, {9, 0x9fd00000, 0x700000}},                             // its memory
        {0x42000205, 1, {9}},                                                   // check and start
        {0x42000206, 1, {9}},                                                   // stop
        {0x42000c08, 4, {0, 0x25800000, 0x01000000, 0x24800000}},               // address layout, as in Linux (tz_cp_config)
    };
    if (call>=sizeof(calls)/sizeof(*calls) || (call==1)!=(metadata!=0)) return -1;
    const auto &c=calls[call];
    int32_t transport=-1;
    int64_t secure=-1;
    const int rc=scm4(c.function,c.info,c.argument[0],call==1 ? metadata : c.argument[1],c.argument[2],c.argument[3],&transport,&secure);
    IOLog("pong-iris: SCM %x rc=%d x0=%d x1=%lld\n",c.function,rc,transport,(long long)secure);
    *answer=secure;
    return rc || transport || secure!=(call==0);
}

// The GPU's four routes, each refused until its bank is ready.
static bool fault_routes(bool ex)
{
    for (unsigned i = 0; i < gpu_stream_count; i++)
        if (!sw(0xc00 + gpu->slots[i] * 4, 0x20000) ||
            !sw(0x800 + gpu->slots[i] * 4, (ex ? 0 : 0x80000000u) | gpu_sids[i]) ||
            !sw(0xc00 + gpu->slots[i] * 4, 0x20000 | (ex ? 1024 : 0)))
            return cp_failed("FAIL GPU program route",i,gpu->slots[i]);
    return true;
}
static bool flush_bank()
{
    const size_t bank = gpu->bank_offset;
    if (!sw(bank + 0x618, 0) || !sw(bank + 0x7f0, 0)) return cp_failed("FAIL GPU bank TLB invalidate");
    const uint64_t b = now(nullptr);
    while (sr(bank + 0x7f4) & 1u) {
        if (now(nullptr) - b >= 2000) return cp_failed("FAIL GPU bank TLB timeout");
        IODelay(1);
    }
    return !gpu->poisoned || cp_failed("FAIL GPU bank TLB status");
}
/* SM8475 qcom,qsmmu-v500 ACTLR = 0x32b. */
static bool set_actlr()
{
    constexpr uint32_t actlr = 0x32b;
    return sw(gpu->bank_offset + 4, actlr) && sr(gpu->bank_offset + 4) == actlr;
}

IOReturn PongAdrenoCpPrepare(const PongCpOps *ops)
{
    if (gpu || !ops || !ops->record) return kIOReturnBadArgument;
    gpu = new Device;
    if (!gpu) {
        ops->record("FAIL CP device allocation",1,0,0);
        return kIOReturnNoMemory;
    }
    gpu->ops = *ops;
    gpu->scm_lock = IOLockAlloc();
    if (!gpu->scm_lock) return cp_error("FAIL CP lock allocation",kIOReturnNoMemory);
    native_adreno_vm_now_us = vm_now;
    const uint32_t id0 = sr(0x20), id1 = sr(0x24), id2 = sr(0x28);
    if (gpu->poisoned) return cp_error("FAIL GPU read SMMU IDs");
    const unsigned count = id0 & 255;
    const unsigned pages = 1u << (((id1 >> 28) & 7) + 1);
    const bool ex = (id0 >> 8) & 1;
    const uint8_t bits[] = {32, 36, 40, 42, 44, 48};
    const unsigned code = (id2 >> 4) & 15;
    if ((id1 >> 31) || count < gpu_stream_count || !PongAdrenoSmmuFits(pages,id1 & 255,count) || code >= 6)
        return cp_error("FAIL GPU SMMU geometry",kIOReturnUnsupported,(uint64_t(id0)<<32)|id1,id2);
    gpu->output_bits = bits[code] > 40 ? 40 : bits[code];
    unsigned slots[gpu_stream_count] = {~0u, ~0u, ~0u, ~0u}, found = 0;
    for (unsigned i = 0; i < count; i++) {
        const uint32_t smr = sr(0x800 + 4 * i), sc = sr(0xc00 + 4 * i);
        if (gpu->poisoned) return cp_error("FAIL GPU existing route scan",kIOReturnIOError,i);
        const bool valid = ex ? !!(sc & 1024) : !!(smr & 0x80000000);
        if (!valid) continue;
        const uint32_t mask = (smr >> 16) & (ex ? 65535 : 32767), sid = smr & 65535;
        bool matches = false;
        for (uint16_t wanted : gpu_sids) matches |= !((sid ^ wanted) & ~mask & 65535);
        if (matches) {
            if ((mask != 0 && mask != 0x400) || (sid & ~0x401u) || found == gpu_stream_count)
                return cp_error("FAIL GPU conflicting route",kIOReturnBusy,i,smr);
            slots[found++] = i;
            if (!sw(0xc00 + 4 * i, 0x20000 | (ex ? 1024 : 0)))
                return cp_error("FAIL GPU fault route",kIOReturnIOError,i,smr);
        } else if (!(sc & 0x30000) && !(sc & 255)) {
            return cp_error("FAIL GPU bank in use",kIOReturnBusy,i,sc);
        }
    }
    for (unsigned i = 0; i < count && found < gpu_stream_count; i++) {
        const bool valid = ex ? !!(sr(0xc00 + 4 * i) & 1024) : !!(sr(0x800 + 4 * i) & 0x80000000);
        if (gpu->poisoned) return cp_error("FAIL GPU free route scan",kIOReturnIOError,i);
        bool leased = false;
        for (unsigned j = 0; j < found; j++) leased |= slots[j] == i;
        if (!valid && !leased) slots[found++] = i;
    }
    if (found != gpu_stream_count) return cp_error("FAIL GPU route count",kIOReturnNoResources,found,count);
    const size_t bank = size_t(pages) * 4096;
    gpu->bank_offset = bank;
    if (!sw(bank, 0) || sr(bank) || gpu->poisoned) return cp_error("FAIL GPU bank disable");
    if (!set_actlr()) return cp_error("FAIL GPU bank ACTLR");
    if ((sr(bank + 0x58) & SmmuContextFaultMask) || gpu->poisoned) return cp_error("FAIL GPU bank FSR");
    for (unsigned i = 0; i < gpu_stream_count; i++) gpu->slots[i] = slots[i];
    if (!fault_routes(ex)) return kIOReturnIOError;
    IOReturn status = NativeAdrenoGpuContextBringupStreams(
        &ops->smmu, 0, 2, slots, gpu_sids, gpu_stream_count, nullptr, &gpu->ctx_report);
    if (status) return cp_error("FAIL GPU context streams",status,gpu->ctx_report.step,gpu->ctx_report.routes_verified);
    if (sr(bank + 4) != 0x32b) {
        if (gpu->poisoned) return cp_error("FAIL GPU bank ACTLR read");
        if (!set_actlr()) return cp_error("FAIL GPU bank ACTLR restore");
        if (!flush_bank()) return kIOReturnIOError;
    }
    gpu->input_bits = NativeAdrenoGpuContextInputBits();
    if (gpu->ctx_report.output_bits) gpu->output_bits = gpu->ctx_report.output_bits;
    if (gpu->input_bits <= 32 || gpu->input_bits > 48)
        return cp_error("FAIL GPU context VA width",kIOReturnUnsupported,gpu->input_bits);
    status = NativeAdrenoGpuContextBuffers(gpu->gpu_buffers);
    if (status) return cp_error("FAIL GPU context buffers",status);
    for (unsigned i = 0; i < GpuBufferCount; ++i) {
        // Change the *whole owned CPU backing* to WC before device attach in
        // NativeAdrenoGpuContext and use that single mapping, even for 4K BOs.
        auto *ctx=NativeAdrenoGpuContextObject();
        if (!ctx || !ctx->buffer(i).mapping()) return cp_error("FAIL GPU buffer mapping",kIOReturnNotReady,i);
        gpu->gpu_cpu[i]=static_cast<volatile uint8_t *>(ctx->buffer(i).mapping());
    }
    if (PongAdrenoSqeFirmwareBytes < 8 || PongAdrenoSqeFirmwareBytes - 4 > gpu->gpu_buffers[0].bytes)
        return cp_error("FAIL GPU SQE size",kIOReturnBadArgument,PongAdrenoSqeFirmwareBytes,gpu->gpu_buffers[0].bytes);
    for (size_t i = 4; i < PongAdrenoSqeFirmwareBytes; ++i)
        gpu->gpu_cpu[0][i - 4] = PongAdrenoSqeFirmware[i];
    __asm__ volatile("dsb sy" ::: "memory");
    note("GPU ctx/SQE ready", unsigned(status),
         (uint64_t(gpu->input_bits) << 32) | gpu->output_bits,
         (uint64_t(gpu->ctx_report.step) << 32) | gpu->ctx_report.routes_verified);
    gpu->prepared = !status;
    return status;
}

// OOB_GPU and START, after which GX is up and its clocks run.
static IOReturn hold_core(PongGpuGmuDevice *gmu)
{
    PongGpuPowerResult power = {};
    const auto held = PongAdrenoGmuHoldGpu(gmu, &power);
    note("GX OOB/START", held, power.phase, power.firmware_error);
    if (held) return cp_error("FAIL GX OOB/START phase/transport",kIOReturnNotReady,power.phase,power.transport);
    const uint64_t began = now(nullptr);
    while ((rd(GEN7_GMU_GFX_PWR_CLK_STATUS) & 3) && now(nullptr) - began < 100000) IODelay(10);
    if (gpu->poisoned || (rd(GEN7_GMU_GFX_PWR_CLK_STATUS) & 3)) {
        note("GX power/clock not on", 1, rd(GEN7_GMU_GFX_PWR_CLK_STATUS));
        return kIOReturnNotReady;
    }
    note("GX clocks active",0);
    gpu->ifpc = gmu->ifpc==2;
    return kIOReturnSuccess;
}

IOReturn PongAdrenoCpStart(PongGpuGmuDevice *gmu)
{
    if (!gpu) return kIOReturnNotReady;
    if (!gpu->prepared || gpu->started || !gmu) return cp_error("FAIL CP start state",kIOReturnNotReady);
    if (const auto held = hold_core(gmu)) return held;
    if (!hardware_init()) {
        note("CP hw_init failed", 1);
        return kIOReturnIOError;
    }
    NativeAdrenoRingCache cache = {nullptr, publish_ring, acquire_fence};
    auto status = gpu->ring.attach(&gpu->ops.registers, &cache,
                                   const_cast<uint8_t *>(gpu->gpu_cpu[1]), gpu->gpu_buffers[1].bytes, gpu->gpu_buffers[1].iova,
                                   const_cast<uint8_t *>(gpu->gpu_cpu[2]), gpu->gpu_buffers[2].bytes, gpu->gpu_buffers[2].iova);
    if (status) return cp_error("FAIL CP ring attach",kIOReturnIOError,unsigned(status));
    // The CP has registers for one ring. It learns of the other one from that ring's record, in the switch.
    const auto *b = gpu->gpu_buffers;
    status = gpu->second.attachSecondary(&gpu->ops.registers, &cache, const_cast<uint8_t *>(gpu->gpu_cpu[9]), b[9].bytes, b[9].iova,
                                         const_cast<uint8_t *>(gpu->gpu_cpu[10]), b[10].bytes, b[10].iova);
    if (!status) status = gpu->ring.setPreempt(b[5].iova, b[7].iova, b[2].iova + 8);
    if (!status) status = gpu->second.setPreempt(b[6].iova, b[8].iova, b[10].iova + 8);
    if (status) return cp_error("FAIL CP second ring",kIOReturnIOError,unsigned(status));
    if (!wr64(GEN7_CP_BV_RB_RPTR_ADDR_LO, gpu->gpu_buffers[2].iova + 8) ||
        !wr64(GEN7_CP_SQE_INSTR_BASE_LO, gpu->gpu_buffers[0].iova) ||
        !wr(GEN7_CP_SQE_CNTL, 1))
        return cp_error("FAIL CP SQE registers");
    NativeAdrenoCpInitConfig config = {gpu->gpu_buffers[0].iova, gpu->gpu_buffers[3].iova, 1};
    uint32_t unused_fence = 0, fence = 0;
    status = gpu->init.run(&gpu->ops.registers, &gpu->ring, &config, &unused_fence, false);
    const uint32_t init_wptr = gpu->ring.writePointer();
    note("CP_ME_INIT submitted", unsigned(status), init_wptr, (uint64_t(rd(GEN7_CP_RB_RPTR)) << 32) | rd(GEN7_CP_RB_WPTR));
    if (status) return kIOReturnIOError; // CP_ME_INIT submitted already carries status
    if (!wait_bootstrap(init_wptr, "CP_ME_INIT drained")) return cp_error("FAIL CP ME_INIT drain");
    if (!authorize()) return kIOReturnNotPermitted;
    uint32_t words[2] = {};
    if (AdrenoPM4Type7(0x66, 1, words) != AdrenoPM4Success) return cp_error("FAIL CP nonsecure packet");
    if (gpu->ring.submitUnfenced(words, 2)) return cp_error("FAIL CP nonsecure submit");
    const uint32_t ns_wptr = gpu->ring.writePointer();
    if (!wait_bootstrap(ns_wptr, "CP nonsecure drained")) return cp_error("FAIL CP nonsecure drain");
    auto *scratch = reinterpret_cast<volatile uint32_t *>(gpu->gpu_cpu[4]);
    scratch[0] = 0;
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t write[4] = {0, uint32_t(gpu->gpu_buffers[4].iova), uint32_t(gpu->gpu_buffers[4].iova >> 32), 0x7300302};
    if (AdrenoPM4Type7(0x3d, 3, write) != AdrenoPM4Success) return cp_error("FAIL CP write packet");
    if (gpu->ring.submit(write, 4, &fence)) return cp_error("FAIL CP polled submit");
    if (!wait_fence(fence)) return cp_error("FAIL CP polled fence",kIOReturnIOError,fence);
    __asm__ volatile("dsb sy" ::: "memory");
    if (scratch[0] != write[3]) {
        note("CP nonsecure write incomplete", 1, scratch[0]);
        return kIOReturnIOError;
    }
    note("nonsecure write",0,scratch[0],fence);
    // Remove any pending IRQ from the polled fence before testing IRQ delivery.
    const uint32_t pending=rd(GEN7_RBBM_INT_0_STATUS);
    if (!wr(GEN7_RBBM_INT_CLEAR_CMD,pending) || faulted() ||
        (rd(GEN7_RBBM_INT_0_STATUS)&(1u<<20))) return cp_error("FAIL CP clear pending IRQ",kIOReturnIOError,pending);
    const char *irq_step="FAIL CP IRQ attach";
    status = gpu->irq.attach(&gpu->ops.registers);
    uint32_t route = 0;
    uint64_t affinity = 0;
    /* SM8475 GPU IRQ: GIC_SPI 300 (architectural INTID 332), level-high. */
    rescue_call = thread_call_allocate(rescue, nullptr);
    switch_call = thread_call_allocate_with_options(switched, nullptr, THREAD_CALL_PRIORITY_HIGH, THREAD_CALL_OPTIONS_ONCE);
    if (!rescue_call || !switch_call) return cp_error("FAIL CP IRQ threads",kIOReturnNoMemory);
    if (!status) {
        irq_step="FAIL CP IRQ route";
        status = armcpu_spi_attach(332, false, interrupt, nullptr, &route, &affinity);
    }
    if (!status) {
        __atomic_fetch_and(&gpu->irq_gate,0x7fffffffu,__ATOMIC_SEQ_CST);
        irq_step="FAIL CP IRQ mask";
        status = gpu->irq.programMask(nullptr);
    }
    note("GPU IRQ 332", unsigned(status), route, affinity);
    if (status) {
        wr(GEN7_RBBM_INT_0_MASK, 0);
        return cp_error(irq_step,status);
    }
    gpu->irq_attached = true;
    // CP_ALWAYS_ON_COUNTER is in GX. The GMU's counts the same clock and never sleeps, so it stands in while GX may (KGSL and Linux
    // read only that one on this GPU).
    NativeAdrenoTimeIo timer = {gpu->ops.registers.cookie,[](void *cookie,uint32_t reg,uint32_t *value) {
        if (reg-0x980u<2 && pong_gx_may_sleep()) reg+=0x1f888u-0x980u;
        return gpu->ops.registers.read32(cookie,reg,value);
    }};
    uint64_t before=0,after=0;
    if (gpu->timer.attach(&timer,NativeAdrenoTimeCp)) return cp_error("FAIL CP timer attach",kIOReturnNotReady);
    if (gpu->timer.read(&before) || !before) return cp_error("FAIL CP timer initial",kIOReturnNotReady);
    const uint32_t irq_before=__atomic_load_n(&gpu->fence_irqs,__ATOMIC_ACQUIRE);
    const uint32_t first=fence;
    write[3]^=0xffffffffu;
    if (gpu->ring.submit(write,4,&fence)) return cp_error("FAIL CP IRQ submit");
    if (fence==first) return cp_error("FAIL CP reused fence",kIOReturnIOError,fence);
    if (!wait_fence(fence)) return cp_error("FAIL CP IRQ fence",kIOReturnIOError,fence);
    const uint64_t begin=now(nullptr);
    while (__atomic_load_n(&gpu->fence_irqs,__ATOMIC_ACQUIRE)==irq_before && now(nullptr)-begin<100000)
        IOSleep(1);
    const unsigned hits=__atomic_load_n(&gpu->fence_irqs,__ATOMIC_ACQUIRE)-irq_before;
    __asm__ volatile("dsb sy" ::: "memory");
    const uint32_t observed=scratch[0];
    note("IRQ fence readback",hits?0:1,observed,hits);
    if (gpu->timer.read(&after)) return cp_error("FAIL CP timer final");
    if (after<=before) return cp_error("FAIL CP timer progress",kIOReturnIOError,before,after);
    if (observed!=write[3]) return cp_error("FAIL CP IRQ scratch",kIOReturnIOError,observed,write[3]);
    if (!hits) return cp_error("FAIL CP IRQ delivery",kIOReturnIOError,fence);
    if (!wait_bootstrap(gpu->ring.writePointer(),"final drain")) return cp_error("FAIL CP final drain");
    if (faulted()) return cp_error("FAIL CP final health");
    note("CP timer advanced",0,before,after);
    gpu->started=true;
    return kIOReturnSuccess;
}

// No interrupt from here on, no handler still inside, and the ring read to its end.
static bool quiet()
{
    if (!wr(GEN7_RBBM_INT_0_MASK,0) || rd(GEN7_RBBM_INT_0_MASK)) return cp_failed("FAIL CP IRQ disable");
    __atomic_fetch_or(&gpu->irq_gate,0x80000000u,__ATOMIC_SEQ_CST);
    const uint64_t begin=now(nullptr);
    while (__atomic_load_n(&gpu->irq_gate,__ATOMIC_SEQ_CST)!=0x80000000u) {
        if (now(nullptr)-begin>=100000) return cp_failed("FAIL CP IRQ drain");
        IOSleep(1);
    }
    if (faulted()) return cp_failed("FAIL CP quiesce health");
    const auto rptr=rd(GEN7_CP_RB_RPTR), wptr=gpu->ring.writePointer();
    if (rptr!=wptr || gpu->poisoned) return cp_failed("FAIL CP quiesce pointers",rptr,wptr);
    return true;
}

bool PongAdrenoCpQuiesce()
{
    if (!gpu) return false; // caller reports failure even without a record callback
    if (gpu->publishing || !gpu->prepared || !gpu->started || gpu->ring.outstanding()) return cp_failed("FAIL CP quiesce state");
    return quiet();
}

bool PongAdrenoCpStopContext()
{
    auto *ctx=NativeAdrenoGpuContextObject();
    if (!ctx) return cp_failed("FAIL GPU context missing");
    const auto status=ctx->stopPong(&gpu->ops.smmu);
    if (status) return cp_failed("FAIL GPU context stop",unsigned(status));
    return true;
}

// Service resources, power, IRQ and both banks stay live until reset.
extern "C" IOReturn native_adreno_publish(NativeAdrenoVm *,NativeAdrenoSubmit *,NativeAdrenoRing *,
    const NativeAdrenoRingClock *,const NativeAdrenoTimer *,const NativeAdrenoAbiDeviceInfo *,uint32_t,uint32_t);
extern "C" volatile uint32_t native_adreno_wc_enabled;
extern "C" bool pong_gpu_held_power();

// Now if the GPU runs, else when it starts. 0: done
extern "C" int pong_gpu_slc_route(unsigned id)
{
    if(id>31)return 1;
    __atomic_store_n(&gpu_slc,id,__ATOMIC_RELEASE);
    if(!gpu || !gpu->started)return 0;
    const Awake up;
    if(!up.right || !pong_gpu_held_power() || !slc_route())return 1;
    return rd(0x3c02)!=id*0x02108421u || rd(0x3c01)!=(id ? id<<10 | 1u<<8 : 0);
}
extern "C" bool pong_gpu_irq_failed()
{
    return gpu && __atomic_load_n(&gpu->irq_fatal,__ATOMIC_ACQUIRE);
}

// The hang check found the GPU at work after an alarm: hear the next one.
extern "C" void pong_gpu_hang_rearm()
{
    const Awake up;
    if(up.right && gpu && !gpu->poisoned && !pong_gpu_irq_failed())(void)wr(GEN7_RBBM_INT_0_MASK,NativeAdrenoIrq::mask());
}

// Why GX may not sleep now, or NULL. While it may, the ring's read pointer comes from memory, where the CP leaves it: see that it does.
extern "C" const char *pong_cp_may_sleep()
{
    if(!gpu || !gpu->started || !gpu->publishing)return "the CP does not run";
    if(gpu->poisoned || pong_gpu_irq_failed())return "the CP has failed";
    const auto *shadow=reinterpret_cast<volatile uint32_t *>(gpu->gpu_cpu[2]);
    for(unsigned n=0;n<200;n++) {
        const uint32_t before=*shadow;
        __asm__ volatile("dsb sy" ::: "memory");
        const uint32_t rptr=rd(GEN7_CP_RB_RPTR);
        __asm__ volatile("dsb sy" ::: "memory");
        if(gpu->poisoned)return "the CP's read pointer cannot be read";
        if(rptr && (rptr==before || rptr==*shadow))return nullptr;
        IOSleep(1);
    }
    return "the CP does not leave its read pointer in memory";
}

static uint32_t pong_user_faults;
extern "C" unsigned pong_gpu_fault_count(void)
{
    return __atomic_load_n(&pong_user_faults,__ATOMIC_RELAXED);
}
// A terminated page fault of an app is logged and cleared, and the GPU goes on, as in Linux's msm. No limit on their number: a harmless
// fault that is not cleared stops the GPU for every app.
static bool pong_clear_user_fault()
{
    if (!gpu || gpu->poisoned) return false;
    const size_t cb = gpu->bank_offset;
    const uint32_t fsr = sr(cb + 0x58), global = sr(0x48);
    if (!(fsr & SmmuContextFaultMask)) return false;
    constexpr uint32_t kBenign = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 31);  // TF, AFF, PF, MULTI; never SS (stall)
    if ((fsr & SmmuContextFaultMask & ~kBenign) || global || gpu->poisoned) return false;
    const uint32_t irq = rd(GEN7_RBBM_INT_0_STATUS), cp = rd(GEN7_CP_HW_FAULT), bvFault = rd(GEN7_CP_BV_HW_FAULT);
    const uint32_t cpirq = (irq & (1u << 9)) ? rd(GEN7_CP_INTERRUPT_STATUS) : 0;
    if (cp || bvFault || __atomic_load_n(&gpu->irq_fatal, __ATOMIC_ACQUIRE) ||
        (classifyIrq(irq, cpirq) & NativeAdrenoIrqFatal)) return false;
    const uint32_t n = __atomic_add_fetch(&pong_user_faults, 1u, __ATOMIC_RELAXED);
    const uint64_t far = pair32(sr(cb + 0x64), sr(cb + 0x60));
    const uint32_t syn0 = sr(cb + 0x68), syn1 = sr(cb + 0x6c), asid = sr(cb + 0x24) >> 16;
    const uint32_t rptr = rd(GEN7_CP_RB_RPTR), wptr = rd(GEN7_CP_RB_WPTR), busy = rd(GEN7_RBBM_STATUS);
    if (gpu->poisoned || !sw(cb + 0x58, fsr)) return false;  // FSR is write-one-to-clear
    __asm__ volatile("dsb sy" ::: "memory");
    if (n <= 16 || !(n & (n - 1)))
        IOLog("pong-gpu: user fault #%u fsr=%x far=%llx fsynr=%x:%x asid=%u rb=%x/%x status=%x terminated, GPU continues\n",
              n, fsr, (unsigned long long)far, syn0, syn1, asid, rptr, wptr, busy);
    return true;
}

// Worker before publication, then service threads under g.lock. Never invoked by the IRQ.
extern "C" IOReturn pong_gpu_held_check(uint32_t *hits)
{
    if(!gpu) {
        IOLog("pong-gpu: FAIL held device missing\n");
        return kIOReturnNotReady;
    }
    if(!gpu->prepared || !gpu->started)return cp_error("FAIL held CP state",kIOReturnNotReady);
    const auto gate=__atomic_load_n(&gpu->irq_gate,__ATOMIC_ACQUIRE);
    if(!gpu->irq_attached || (gate&0x80000000u))return cp_error("FAIL held IRQ gate",kIOReturnNotReady,gate);
    if(!pong_gpu_held_power())return kIOReturnNotReady;
    if(hits)*hits=__atomic_load_n(&gpu->fence_irqs,__ATOMIC_ACQUIRE);
    // On every submission. While GX may sleep, only what can be seen without it: the SMMU's faults (CX) and what the interrupt handler
    // caught. The CP reports its own errors by interrupt. Anything there: wake GX and look at all of it.
    if(pong_gx_may_sleep() && !gpu->poisoned && !pong_gpu_irq_failed() &&
       !(sr(gpu->bank_offset+0x58)&SmmuContextFaultMask) && !(sr(0x48)&0x3ffu) && !gpu->poisoned)return kIOReturnSuccess;
    const Awake up;
    if(!up.right)return cp_error("FAIL held GX wake",kIOReturnNotReady);
    (void)pong_clear_user_fault();
    if(faulted())return cp_error("FAIL held CP health");
    return kIOReturnSuccess;
}

#include "PongRecovery.inc"
static void pongCoherenceProbe(NativeAdrenoVm *vm);
static void pongPublishMetal();
// qcom_scm_set_gpu_smmu_aperture(0), as adreno_hw_init() calls it: the secure world lets the CP reach context bank 0 of the GPU's SMMU,
// so CP_SMMU_TABLE_UPDATE in the ring can switch the table. Asked first whether the call exists (QCOM_SCM_INFO_IS_CALL_AVAIL).
extern "C" volatile uint32_t native_adreno_cp_aperture[4];
static void openCpAperture()
{
    int32_t transport=0;
    int64_t result=0;
    // SMC64 SIP: SVC_INFO 0x06 / IS_CALL_AVAIL 0x01 about SVC_MP 0x0c / CP_SMMU_APERTURE_ID 0x1b
    int rc=scm4(0x42000601u,1,0x02000c1bu,0,0,0,&transport,&result);
    native_adreno_cp_aperture[0]=rc || transport?0x80000000u|uint32_t(rc?1:transport):uint32_t(result);
    native_adreno_cp_aperture[1]=0xffffffffu;
    if(rc || transport || !result)return;
    rc=scm4(0x42000c1bu,4,0xffff0000u,0xffffffffu,0xffffffffu,0xffffffffu,&transport,&result);
    native_adreno_cp_aperture[1]=rc?0xfffffffeu:uint32_t(transport);
}

// The five of PongGpuPark.inc, on the thread that holds the service lock. GX is held, but for PongAdrenoCpTranslate.
bool PongAdrenoCpPark()
{
    uint32_t fence=0;
    if(!gpu || !gpu->started || !gpu->publishing || !gpu->irq_attached || gpu->poisoned || pong_gpu_irq_failed())
        return gpu && cp_failed("FAIL park CP state");
    if(!gpu->submit->atRest() || gpu->ring.poisoned() || gpu->ring.idle(&gpu->clock,100000) ||
       gpu->ring.fenceValue(&fence) || fence!=gpu->ring.lastSubmitted())return cp_failed("FAIL park CP at work",fence,gpu->ring.lastSubmitted());
    return quiet();
}
void PongAdrenoCpPassIrq(bool on) {(void)armcpu_spi_mask(332,!on);}
bool PongAdrenoCpUnpark()
{
    __atomic_fetch_and(&gpu->irq_gate,0x7fffffffu,__ATOMIC_SEQ_CST);
    return !gpu->irq.programMask(nullptr) || cp_failed("FAIL park CP IRQ mask");
}
bool PongAdrenoCpTranslate()
{
    gpu->poisoned=false;        // The failures of the try before went with the power
    const size_t bank=gpu->bank_offset;
    auto *context=NativeAdrenoGpuContextObject();
    // As at the first start: the bank off, its routes refused, nothing old in the TLB, and only then the tables.
    if(!context || !sw(bank,0) || sr(bank) || !fault_routes(sr(0x20)>>8&1) || !sw(bank+0x58,~0u) || !flush_bank() || !set_actlr())
        return cp_failed("FAIL resume GPU bank");
    if(const auto status=context->powerBack())return cp_failed("FAIL resume GPU context",unsigned(status));
    return set_actlr() || cp_failed("FAIL resume GPU bank ACTLR");
}
bool PongAdrenoCpResume(PongGpuGmuDevice *gmu)
{
    if(hold_core(gmu))return false;
    // As adreno_hw_init() after each time without power. The CP switches the page tables only with it.
    openCpAperture();
    if(gpu->submit->tableMode()==2 && (native_adreno_cp_aperture[1] || !native_adreno_cp_aperture[0]))
        return cp_failed("FAIL resume CP aperture",native_adreno_cp_aperture[0],native_adreno_cp_aperture[1]);
    return !pongStartCp(&gpu->ring,gpu->ring.lastSubmitted());
}
// The switch's registers are in GX. The GMU drops a write to them that comes too late, as at the doorbell, and flags it with bit 1. GX is
// held during a switch, so this should not happen, but KGSL and Linux look all the same.
static int switchWrite(void *,uint32_t reg,uint32_t value)
{
    for(unsigned n=0;n<200;++n) {
        if(!wr(reg,value) || gpu->ops.registers.barrier(gpu->ops.registers.cookie))return 1;
        const uint32_t dropped=rd(GEN7_GMU_AHB_FENCE_STATUS)&2;
        if(gpu->poisoned)return 1;
        if(!dropped)return 0;
        if(!wr(GEN7_GMU_AHB_FENCE_STATUS_CLR,2))return 1;
        IODelay(10);
    }
    return 1;
}
static IOReturn twoRings()
{
    NativeAdrenoSubmit::PreemptSetup setup{};
    const auto &io=gpu->ops.registers;
    setup.io.cookie=setup.io.gmu_cookie=io.cookie;
    setup.io.write32=switchWrite;
    setup.io.read32=io.read32;
    setup.io.barrier=io.barrier;
    setup.io.gmu_write32=io.write32;
    setup.io.oob_acquire=[](void *) {return pong_gx_keep();};
    setup.io.oob_release=[](void *) {pong_gx_drop();};
    for(unsigned i=0;i<NativeAdrenoPreemptRingCount;++i) {
        setup.pages.record[i]=gpu->gpu_buffers[5+i].iova;
        setup.pages.smmu_info[i]=gpu->gpu_buffers[7+i].iova;
        setup.pages.record_cpu[i]=const_cast<uint8_t *>(gpu->gpu_cpu[5+i]);
        setup.pages.smmu_cpu[i]=const_cast<uint8_t *>(gpu->gpu_cpu[7+i]);
    }
    setup.now=now;
    if(const auto status=gpu->submit->setPreemption(&gpu->ring,&gpu->second,setup,true))return status;
    return gpu->submit->setPreemptionMode(3,true)?kIOReturnSuccess:kIOReturnUnsupported;       // as kern.pong_gpu_preempt=3
}

IOReturn PongAdrenoCpPublishOffscreen()
{
    uint32_t irqs=0,fence=0;
    const auto health=pong_gpu_held_check(&irqs);
    if(health)return health;
    if(gpu->publishing)return cp_error("FAIL held duplicate",kIOReturnBusy);
    if(gpu->ring.outstanding() || gpu->ring.poisoned() || gpu->ring.fenceValue(&fence) ||
       !fence || fence!=gpu->ring.lastSubmitted() || !irqs)
        return cp_error("FAIL held M1 retirement",kIOReturnNotReady,fence,irqs);
    if(gpu->input_bits<=32 || gpu->input_bits>48 || !gpu->output_bits || gpu->output_bits>40)
        return cp_error("FAIL held VA/PA",kIOReturnUnsupported,gpu->input_bits,gpu->output_bits);
    auto *vm=NativeAdrenoGpuContextVm();
    if(!vm || !vm->ttbr0())return cp_error("FAIL held kernel VM",kIOReturnNotReady);
    gpu->submit=new NativeAdrenoSubmit;
    if(!gpu->submit)return cp_error("FAIL held submit allocation",kIOReturnNoMemory);
    const auto attached=gpu->submit->attach(vm,&gpu->ring);
    if(attached)return cp_error("FAIL held submit attach",attached);
    if(const auto two=twoRings())return cp_error("FAIL held second ring",two);
    gpu->publishing=true;
    native_adreno_wc_enabled=1;
    gpu->clock={nullptr,now,idle};
    // SM8475 UBWC 4.0: levels 2+3, 8 channels. GMEM has no A740 range offset.
    gpu->info={PongAdrenoChipId,PongAdrenoGmemBytes,0,0x1fffffffff000ULL,
        GpuClientVaStart,(UINT64_C(1)<<gpu->input_bits)-GpuClientVaStart,
        PongAdrenoHighestBankBit,6,1,4,NativeAdrenoDeviceClientIova,0};
    note("held CP fence and IRQ",0,fence,irqs);
    pongCoherenceProbe(vm);
    openCpAperture();
    note("held VA start and size",0,gpu->info.va_start,gpu->info.va_size);
    unsigned reset=1;
    PE_parse_boot_argn("pong-gpu-recover",&reset,sizeof reset);
    if(reset==1)native_adreno_set_restart(pongRestart,nullptr);
    const IOReturn s=native_adreno_publish(vm,gpu->submit,&gpu->ring,&gpu->clock,&gpu->timer,
                                             &gpu->info,gpu->input_bits,gpu->output_bits);
    note("offscreen ABI2 service",s,gpu->info.chip_id,gpu->info.gmem_bytes);
    if(!s)pongPublishMetal();
    return s;
}

// Locked service path only, after pong_gpu_held_check confirmed power.
extern "C" bool pong_gpu_held_stalled(bool preserve)
{
    const Awake up;
    return up.right && !faulted(true,preserve);
}

static IOReturn ibFailure(const char *why)
{
    (void)faulted(true);
    return cp_error(why);
}

// Use BR to copy four dwords through the actual process table, without
// interpreting any client packet. Destination is the driver's WC scratch.
// The marker is independent of data (even four zeroes is a valid sample).
static IOReturn sampleIb(const NativeAdrenoSubmitBuffer &ib,unsigned pass)
{
    const uint32_t last=uint32_t(ib.bytes/4-1);
    const uint32_t offsets[]={0,last?1u:0u,last>=16?16u:last,last};
    const uint32_t dst=GpuScratchIova+64, tag=0x706f6e00u+pass;
    auto *scratch=reinterpret_cast<volatile uint32_t *>(gpu->gpu_cpu[4])+16;
    uint32_t w[33]={};
    if(AdrenoPM4Type7(0x17,1,w)!=AdrenoPM4Success)return ibFailure("FAIL IB thread packet");
    w[1]=0x80000001; // sync BR
    for(unsigned i=0;i<4;++i) {
        uint32_t *p=w+2+6*i;
        const uint64_t src=ib.iova+4*offsets[i];
        if(AdrenoPM4Type7(0x73,5,p)!=AdrenoPM4Success)return ibFailure("FAIL IB copy packet");
        p[2]=dst+4*i;p[4]=uint32_t(src);p[5]=uint32_t(src>>32);
    }
    if(AdrenoPM4Type7(0x12,0,w+26)!=AdrenoPM4Success ||
       AdrenoPM4Type7(0x13,0,w+27)!=AdrenoPM4Success ||
       AdrenoPM4Type7(0x3d,3,w+28)!=AdrenoPM4Success ||
       AdrenoPM4Type7(0x12,0,w+32)!=AdrenoPM4Success)return ibFailure("FAIL IB marker packet");
    w[29]=dst+16;w[31]=tag;
    for(unsigned i=0;i<5;++i)scratch[i]=0;
    __asm__ volatile("dsb sy":::"memory");
    if(gpu->ring.submitUnfenced(w,33) || gpu->ring.idle(&gpu->clock,100000))
        return ibFailure("FAIL IB sample drain");
    __asm__ volatile("dsb sy":::"memory");
    if(faulted() || scratch[4]!=tag)return ibFailure("FAIL IB sample completion");
    const uint32_t first=scratch[0];
    IOLog("pong-gpu-ib: sample pass=%u head=%08x %08x line=%08x last=%08x\n",
          pass,first,scratch[1],scratch[2],scratch[3]);
    if(pass==2) {
        // A negative sanity check for a stale/truncated first packet, not
        // validation of the stream. The oracle remains a trusted client.
        uint32_t rebuilt=0;
        const uint32_t type=first>>28,n=first&(type==4?127u:0x3fffu);
        if((type!=4 && type!=7) || n>last ||
           (type==4?AdrenoPM4Type4((first>>8)&0x3ffff,n,&rebuilt):
                    AdrenoPM4Type7((first>>16)&127,n,&rebuilt))!=AdrenoPM4Success ||
           rebuilt!=first)return ibFailure("FAIL IB header");
    }
    return kIOReturnSuccess;
}

extern "C" IOReturn pong_gpu_publish_ib(NativeAdrenoVm *vm,const NativeAdrenoSubmitBuffer *buffers,size_t count)
{
    // useVm completed under g.lock, the ABI already verified every range
    // and took references. The checks below are for a table that the CPU switches: then all is on the first ring.
    auto *ctx=NativeAdrenoGpuContextObject();
    uint64_t ttbr=0;
    // The GPU's own switch waits in the ring behind the jobs before it, so the bank may hold another table now.
    const bool cpu=gpu->submit->tableMode()!=2;
    if(!ctx || vm->ttbr0()>>48<16 || (cpu && (ctx->readTtbr0(&ttbr) || ttbr!=vm->ttbr0())))
        return ibFailure("FAIL IB process TTBR");
    const uint32_t fence=gpu->ring.lastSubmitted()+1;
    if(cpu && fence==3) {
        if(gpu->ring.idle(&gpu->clock,100000) || vm->invalidateTlb())return ibFailure("FAIL IB CB0 sync");
        if(sampleIb(buffers[0],1))return kIOReturnIOError;
    }
    if(vm->pongPublishSystem())return ibFailure("FAIL IB publish");
    if(cpu && fence==3 && sampleIb(buffers[0],2))return kIOReturnIOError;
    return kIOReturnSuccess;
}

// IO-coherence probe, from the sheng/SM8550 board's coherenceProbe() (kits/sheng/GpuPowerProbe.cpp) without its probe of the
// table walks, so every table page stays cleaned. Linux's a6xx_catalog marks the
// A730 ADRENO_QUIRK_HAS_CACHED_COHERENT and maps cached BOs with IOMMU_CACHE (write-back, inner shareable). Four kernel pages
// are imported and mapped write-back inner-shareable in the kernel VM, and both directions are proved against DRAM:
//   read:  the CPU stores new words over lines DRAM still holds old (seen through an uncached io mapping), the GPU copies the
//          page, and the copy in DRAM must hold the new words, which only the CPU's caches had;
//   write: the CPU holds clean lines of a page, the GPU copies other words over it, and plain cached loads (no invalidate)
//          must return the GPU's words.
// Only both proofs set native_adreno_io_coherent, and then native_adreno_owned_coherent too: Turnip gets the cached-coherent
// memory type without which the Metal runtime refuses the device. pong-coherent=0 skips the probe. Runs once, in the worker,
// before the service is published.
extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t phys_addr, vm_size_t size, unsigned int flags);
extern "C" void ml_io_unmap(vm_offset_t addr, vm_size_t size);
extern "C" volatile uint32_t native_adreno_io_coherent,native_adreno_owned_coherent;
extern "C" {uint32_t pong_gpu_coherence[8];}
static bool pongDramPage(uint64_t pa,uint32_t *out)
{
    const uint64_t mask=uint64_t(PAGE_SIZE)-1u;
    const vm_offset_t page=ml_io_map_unmappable(vm_offset_t(pa&~mask),PAGE_SIZE,0x7 /* VM_WIMG_IO */);
    if(!page)return false;
    const volatile uint32_t *src=reinterpret_cast<const volatile uint32_t *>(page+vm_offset_t(pa&mask));
    for(unsigned i=0;i<1024;++i)out[i]=src[i];
    ml_io_unmap(page,PAGE_SIZE);
    return true;
}
static bool pongGpuCopyPage(uint64_t src,uint64_t dst)
{
    uint32_t words[8]={},fence=0;
    if(AdrenoPM4Type7(0x75,5,&words[0])!=AdrenoPM4Success || AdrenoPM4Type7(0x12,0,&words[6])!=AdrenoPM4Success)return false;
    words[1]=1024;words[2]=uint32_t(src);words[3]=uint32_t(src>>32);words[4]=uint32_t(dst);words[5]=uint32_t(dst>>32);
    if(gpu->ring.submit(words,7,&fence))return false;
    return wait_fence(fence);
}
static void pongCoherenceProbe(NativeAdrenoVm *vm)
{
    uint32_t *k=pong_gpu_coherence;
    unsigned wanted=1,attempts=0;
    PE_parse_boot_argn("pong-coherent",&wanted,sizeof wanted);
    if(!wanted || !vm) {
        IOLog("pong-gpu: coherence skip arg=%u vm=%d\n",wanted,vm!=nullptr);
        return;
    }
    constexpr uint64_t kIova=0x18000000;
    constexpr size_t kBytes=4*4096;
    const size_t alloc=(kBytes+PAGE_SIZE-1u)&~(size_t(PAGE_SIZE)-1u);
    uint8_t *buf=static_cast<uint8_t *>(IOMallocAligned(alloc,PAGE_SIZE));
    NativeAdrenoMemory mem;
    uint64_t handle=0;
    IOReturn st=buf?mem.importTask(kernel_task,uint64_t(uintptr_t(buf)),kBytes,40,kBytes):kIOReturnNoMemory;
    k[0]=1;
    if(!st) {k[0]=2;st=vm->map(&mem,0,kIova,3,1,3,&handle);}
    uint64_t phys[4]={};
    for(size_t j=0;!st && j<mem.spanCount();++j)
        for(size_t at=0;at<mem.spans()[j].bytes;at+=4096)
            if((mem.spans()[j].offset+at)/4096<4)phys[(mem.spans()[j].offset+at)/4096]=mem.spans()[j].physical+at;
    static uint32_t words[1024];
    bool pass=false;
    if(!st && phys[0] && phys[1] && phys[2] && phys[3]) {
        k[0]=3;
        volatile uint32_t *S=reinterpret_cast<volatile uint32_t *>(buf),*D=S+1024,*R=S+2048,*T=S+3072;
        bool dirty=false;
        for(unsigned attempt=0;attempt<8 && !st && !dirty;++attempt) {
            attempts=attempt+1;
            for(unsigned i=0;i<1024;++i) {S[i]=0x11110000u|i;D[i]=0;R[i]=0x33330000u|i;T[i]=0x44440000u|i;}
            st=NativeAdrenoMaintainOwnedPages(buf,kBytes,NativeAdrenoCleanInvalidate);
            for(unsigned i=0;i<1024;++i)S[i]=0x22220000u|i;
            __asm__ volatile("dsb sy" ::: "memory");
            k[1]=0;
            if(!st && pongDramPage(phys[0],words))for(unsigned i=0;i<1024;i+=16)k[1]+=words[i]==(0x11110000u|i);
            dirty=k[1]>=48;
        }
        if(!st && dirty) {
            k[0]=4;
            if(pongGpuCopyPage(kIova,kIova+4096) && pongDramPage(phys[1],words)) {
                k[0]=5;
                for(unsigned i=0;i<1024;++i) {k[2]+=words[i]==(0x22220000u|i);k[3]+=words[i]==(0x11110000u|i);}
            }
        }
        if(!st && k[0]==5)st=NativeAdrenoMaintainOwnedPages(const_cast<uint32_t *>(T),4096,NativeAdrenoClean);
        uint32_t touch=0;
        for(unsigned i=0;i<1024;++i)touch+=T[i];
        __asm__ volatile("dsb sy" ::: "memory");
        if(!st && k[0]==5 && pongGpuCopyPage(kIova+8192,kIova+12288)) {
            k[0]=6;
            for(unsigned i=0;i<1024;++i)k[4]+=T[i]==(0x33330000u|i);
            if(pongDramPage(phys[3],words))for(unsigned i=0;i<1024;++i)k[5]+=words[i]==(0x33330000u|i);
        }
        (void)touch;
        pass=k[0]==6 && k[1]>=48 && k[2]==1024 && k[4]==1024 && k[5]==1024;
    }
    k[6]=uint32_t(st);
    if(handle)(void)vm->unmap(handle);
    if(buf)(void)NativeAdrenoMaintainOwnedPages(buf,kBytes,NativeAdrenoCleanInvalidate);
    (void)mem.release();
    if(buf)IOFreeAligned(buf,alloc);
    k[7]=pass;
    native_adreno_io_coherent=pass?1:0;
    native_adreno_owned_coherent=pass?1:0;
    IOLog("pong-gpu: coherence d%u/64 a%u r%u/%u w%u/%u s%x k%u -> %s\n",k[1],attempts,k[2],k[3],k[4],k[5],k[6],k[0],pass?"on":"off");
    note("IO coherence probe",pass?0:1,(uint64_t(k[2])<<32)|k[4],(uint64_t(k[1])<<32)|k[0]);
}

#include <IOKit/IOService.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
// Publish the Adreno accelerator for the original macOS Metal discovery (IOServiceMatching("IOAccelerator")
// -> MetalPluginName -> /Library/GPUBundles/NativeAdrenoMetal.bundle), as the sheng board's publishMetal() does on macOS
// (kits/sheng/GpuPowerProbe.cpp). The AGXAccelerator class derives from IOGraphicsFamily's IOAccelerator; its static
// initializer was taken out of __mod_init_func at build time and runs here, after that kext is loaded.
extern "C" void native_adreno_accelerator_static_init(void) __asm__("__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp");
extern "C" IOService *native_adreno_accelerator_allocate(void);
extern "C" unsigned native_adreno_accelerator_instance_size(void);
extern "C" kern_return_t OSKextLoadKextWithIdentifier(const char *);
extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" IOService *native_adreno_published_service();
extern "C" {volatile uint32_t pong_gpu_metal[4], pong_nmetal_stats[8]; IOService *pong_metal_accelerator;}
extern "C" unsigned pong_metal_mode;                // kern.pong_metal
static bool installed;
// load_init_program writes the bundles to Data, or finds them equal there,
// before it starts launchd (native_gpu_addon_install in kern_exec.c). This
// worker runs beside it. The counts are final once the Data status is set.
extern "C" {extern volatile int native_owner_data_status,native_gpu_addon_files,native_gpu_addon_written,native_gpu_addon_same,
    native_gpu_addon_failed,native_gpu_addon_error,native_gpu_bundle_protect_error;}
enum {BundleReady=1,BundleLate,BundleAddon,BundleFile,BundleProtect};   // pong_gpu_metal[3], boot= in kern.pong_nmetal
static unsigned pongV2Bundle()
{
    // WindowServer cannot start before the installer ends, so waiting for it here costs nothing.
    for(unsigned i=0;native_owner_data_status==-1;i++) {
        if(i==6000)return BundleLate;
        IOSleep(20);
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if(native_owner_data_status || native_gpu_addon_files!=15)return BundleAddon;
    if(native_gpu_addon_failed || native_gpu_addon_written+native_gpu_addon_same!=15)return BundleFile;
    return native_gpu_bundle_protect_error?BundleProtect:BundleReady;
}
static void pongPublishMetal()
{
    volatile uint32_t *m=pong_gpu_metal;
    unsigned wanted=1;
    PE_parse_boot_argn("pong-metal",&wanted,sizeof wanted);
    m[0]=1;
    if(!wanted) {IOLog("pong-gpu: metal accelerator skipped (pong-metal=0)\n");return;}
    if(wanted==2) {
        m[3]=pongV2Bundle();
        IOLog("pong-gpu: V2 bundle %s (%u): files=%d written=%d same=%d failed=%d err=%d protect=%d\n",
              m[3]==BundleReady?"ready":"not ready, legacy instead",m[3],native_gpu_addon_files,native_gpu_addon_written,
              native_gpu_addon_same,native_gpu_addon_failed,native_gpu_addon_error,native_gpu_bundle_protect_error);
        if(m[3]!=BundleReady)wanted=1;
    }
    const kern_return_t kext=OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
    m[1]=uint32_t(kext);
    IOReturn status=kIOReturnSuccess;
    IOService *accelerator=nullptr;
    do {
        if(kext) {status=kext;break;}
        const OSSymbol *name=OSSymbol::withCString("IOAccelerator");
        const OSMetaClass *parent=name?OSMetaClass::getMetaClassWithName(name):nullptr;
        OSSafeReleaseNULL(name);
        if(!parent || parent->getClassSize()!=136) {status=kIOReturnNotFound;break;}
        m[0]=2;
        void *handle=OSMetaClass::preModLoad(g_kernel_kmod_info.name);
        if(!handle) {status=kIOReturnNoResources;break;}
        native_adreno_accelerator_static_init();
        status=OSMetaClass::postModLoad(handle);
        if(status)break;
        if(native_adreno_accelerator_instance_size()!=136) {status=kIOReturnInvalid;break;}
        m[0]=3;
        accelerator=native_adreno_accelerator_allocate();
        if(!accelerator) {status=kIOReturnNoMemory;break;}
        if(!accelerator->init()) {accelerator->release();accelerator=nullptr;status=kIOReturnError;break;}
        if(!accelerator->setProperty("MetalPluginName",wanted==2?"NativeAdrenoMetalV2":"NativeAdrenoMetal")) {
            accelerator->release();accelerator=nullptr;status=kIOReturnError;break;
        }
        accelerator->setProperty("MetalPluginClassName","NativeAdrenoMetalDevice");
        accelerator->setProperty("IOGLBundleName","AppleMetalOpenGLRenderer");
        m[0]=4;
        IOService *parentService=native_adreno_published_service();
        // System Information lists the GPU that is the first child of a service named "sgx", by these two properties (as UniXNU-sheng 58f8ebb).
        // No device_type "sgx" there: with it the report names Apple as the vendor.
        accelerator->setProperty("model","Adreno 730");
        accelerator->setProperty("gpu-core-count",4,32);        // shader processors
        IOService *node=parentService?new IOService:nullptr;
        if(node && node->init()) {
            node->setName("sgx");
            if(node->attach(parentService)) {parentService=node;node->registerService();}
        }
        OSSafeReleaseNULL(node);                                // the registry holds it
        if(!parentService || !accelerator->attach(parentService)) {accelerator->release();accelerator=nullptr;status=kIOReturnNotAttached;break;}
        if(wanted==2) {
            installed=true;
            __atomic_store_n(&pong_nmetal_stats[0],1u,__ATOMIC_RELEASE);
            __atomic_store_n(&pong_metal_mode,2u,__ATOMIC_RELEASE);
        }
        __atomic_store_n(&pong_metal_accelerator,accelerator,__ATOMIC_RELEASE);
        accelerator->registerService();
        m[0]=5;
    } while(false);
    m[2]=uint32_t(status);
    IOLog("pong-gpu: metal accelerator stage=%u kext=%x status=%x\n",m[0],m[1],unsigned(status));
    note("metal accelerator",status?1:0,m[0],m[1]);
}

extern "C" unsigned pong_gpu_state(void);
extern "C" int pong_gpu_request(unsigned);
// Leave the existing accelerator registered and live clients alone. This
// property is consulted at discovery in each new Metal process.
extern "C" int pong_nmetal_install(void);
extern "C" unsigned pong_touch_state(void);
extern "C" int pong_nmetal_select(unsigned mode) {
    const bool v2=mode==2;
    if(v2==bool(__atomic_load_n(&pong_nmetal_stats[0],__ATOMIC_ACQUIRE)))return 0;
    IOService *acc=__atomic_load_n(&pong_metal_accelerator,__ATOMIC_ACQUIRE);
    if(!acc || pong_gpu_metal[0]!=5)return ENXIO;
    if(v2) {
        if(pong_gpu_state()!=5 || pong_touch_state()!=208)return EBUSY;
        if(!installed) {
            int error=pong_nmetal_install();
            if(error)return error;
            installed=true;
        }
        if(pong_gpu_state()!=5 || pong_touch_state()!=208)return EBUSY;
    }
    const char *plugin=v2?"NativeAdrenoMetalV2":"NativeAdrenoMetal";
    if(!acc->setProperty("MetalPluginName",plugin))return EIO;
    __atomic_store_n(&pong_nmetal_stats[0],uint32_t(v2),__ATOMIC_RELEASE);
    IOLog("pong-gpu: MetalPluginName=%s (next discovery)\n",plugin);
    return 0;
}

// Bring-up at boot (boot-arg pong-gpu-auto=0 leaves it out), the same two steps as sysctl kern.pong_gpu=1 then =3, started from the
// board's after-IOKitBSDInit probe so the accelerator is registered before WindowServer's Metal wait (30 s) runs out.
static unsigned pongGpuWaitWhile(unsigned busy,unsigned seconds)
{
    for(unsigned i=0;i<seconds*10 && pong_gpu_state()==busy;++i)IOSleep(100);
    return pong_gpu_state();
}
static void pongGpuAutoWorker(void *,wait_result_t)
{
    uint64_t t0=0,t1=0,t2=0;
    clock_get_uptime(&t0);
    int rc=pong_gpu_request(1);
    unsigned st=rc?pong_gpu_state():pongGpuWaitWhile(1,60);
    clock_get_uptime(&t1);
    if(!rc && st==0) {
        rc=pong_gpu_request(3);
        st=rc?pong_gpu_state():pongGpuWaitWhile(2,120);
    }
    clock_get_uptime(&t2);
    uint64_t a=0,b=0,c=0;
    absolutetime_to_nanoseconds(t0,&a);absolutetime_to_nanoseconds(t1,&b);absolutetime_to_nanoseconds(t2,&c);
    IOLog("pong-gpu: auto rc=%d state=%u start=%llums preflight=%llums held=%llums\n",rc,st,
          (unsigned long long)(a/1000000),(unsigned long long)((b-a)/1000000),(unsigned long long)((c-b)/1000000));
    thread_terminate(current_thread());
}
extern "C" void pong_llcc_start(void);              // PongLlcc.c
extern "C" void pong_tee_reserve(void);             // Tee/PongTee.c
extern "C" void pong_gpu_auto_probe(void)
{
    pong_llcc_start();
    pong_tee_reserve();
    unsigned on=1;
    PE_parse_boot_argn("pong-gpu-auto",&on,sizeof on);
    if(!on) {IOLog("pong-gpu: auto off (pong-gpu-auto=0)\n");return;}
    thread_t thread=nullptr;
    if(kernel_thread_start(pongGpuAutoWorker,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
    else IOLog("pong-gpu: auto worker start failed\n");
}
