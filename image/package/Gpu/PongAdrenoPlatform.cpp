/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pong A730v3. Adapted from Liuqin iPadOS 27 cold GMU/CP startup.
 * The state-5 worker owns live DCVS. */
#include <sys/errno.h>
#include "PongAdrenoZap.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include "PongGovernor.h"
#include "../Adsp/PongQuiet.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <kern/clock.h>
#include <machine/machine_routines.h>
#include <mach/mach_time.h>
#include <kern/thread.h>
#include <kern/task.h>
#include <libkern/c++/OSSharedPtr.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "PongAdrenoGmu.h"
#include "PongAdrenoClocks.h"
#include "PongAdrenoSmmu.h"
#include "PongAdrenoRegisters.h"
#include "PongAdrenoCp.h"
#include "PongGpuPark.h"

extern "C" const uint8_t PongAdrenoGmuFirmware[];
extern "C" const size_t PongAdrenoGmuFirmwareBytes;
extern "C" const uint8_t PongAdrenoZapMdt[];
extern "C" const size_t PongAdrenoZapMdtBytes;
extern "C" int get_preemption_level(void);
namespace {
struct Mapping {
    IOMemoryMap *keep = nullptr;
    uintptr_t cpu = 0;
    uint64_t pa = 0;
    size_t bytes = 0;
};
// Of a GMU register in windows[PongGpuGmu], which begins 0x68000 bytes into the GPU's registers.
static constexpr size_t gmOffset(uint32_t reg) {return reg*4-0x68000;}
struct Memory {
    IOBufferMemoryDescriptor *keep = nullptr;
    uint8_t *cpu = nullptr;
    uint64_t pa = 0;
    size_t bytes = 0;
};

static Mapping windows[PongGpuWindowCount], gcc, rsc, db;
static Memory cache, dummy, hfi, logmem, tables;
static PongClockState clocks;
static PongGpuGmuDevice gmu;
static PongAdrenoSmmuSession context;
static ArmSmmu4KConfig table_config;
static ArmSmmu4KResult table_result;
static ArmSmmu4KRange ranges[4];
static unsigned char visited[32];
static ArmSmmu4KAuditRegion region;
static ArmSmmu4KAuditConfig audit;
static ArmSmmu4KContextConfig config;
static ArmSmmu4KIo smmu_io;
static uint64_t bank_offset;
static unsigned parents_ready;

static const char *firstFailure;     // since PongGpuPark.inc last cleared it
static void record(const char *phase,unsigned result,uint64_t a=0,uint64_t b=0)
{
    if(result && !firstFailure)firstFailure=phase;
    IOLog("pong-gpu: %s result=%u a=0x%llx b=0x%llx\n",phase,result,
        (unsigned long long)a,(unsigned long long)b);
}

static bool map(Mapping &m, uint64_t physical, size_t bytes)
{
    const size_t off=physical&16383;
    const size_t length=(off+bytes+16383)&~size_t(16383);
    OSSharedPtr<IOMemoryDescriptor> memory(
        IOMemoryDescriptor::withPhysicalAddress(physical-off, length, kIODirectionInOut), OSNoRetain);
    if (memory)
        m.keep = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    if (!m.keep) return false;
    if(!m.keep->getVirtualAddress() || m.keep->getLength()!=length) return false;
    m.cpu = m.keep->getVirtualAddress()+off;
    m.pa=physical;
    m.bytes = bytes;
    return m.cpu != 0;
}

extern "C" int pong_gpu_ld32(uintptr_t,uint32_t *);
extern "C" int pong_gpu_ld64(uintptr_t,uint64_t *);
extern "C" int pong_gpu_st32(uintptr_t,uint32_t);
extern "C" int pong_gpu_st64(uintptr_t,uint64_t);
// First denied MMIO latches the operation and the physical address. A
// callback in flight can fail without ever taking the console lock in IRQ.
static uint64_t denied;
static uint64_t failure() {return __atomic_load_n(&denied,__ATOMIC_ACQUIRE);}
static void refuse(const Mapping &m,size_t at,unsigned op)
{
    uint64_t empty=0;
    __atomic_compare_exchange_n(&denied,&empty,(uint64_t(op)<<56)|(m.pa+at),false,
                                __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
// Shut while the GPU is parked (PongGpuPark.inc). Whoever comes by themselves takes a right first (GxRight), so that it does not shut under
// them; the others are kept out by a lock of their own. away() is the last look, and no fault of the bus: nothing is latched.
static PongGpuGate gpuGate;
static uint64_t me() {return uint64_t(uintptr_t(current_thread()));}
static bool away(const Mapping &m,size_t at)
{
    if (!gpuGate.shut() || gpuGate.mine(me()) || &m<windows || &m>=windows+PongGpuWindowCount) return false;
    gpuGate.refuse(m.pa+at);
    return true;
}
static bool bad() {return failure() || (gpuGate.shut() && !gpuGate.mine(me()));}
static uint32_t rd(const Mapping &m, size_t at)
{
    uint32_t v=0;
    if (away(m,at)) return 0;
    if (!failure() && (!m.cpu || (at&3) || m.bytes<4 || at>m.bytes-4 ||
        pong_gpu_ld32(m.cpu+at,&v))) refuse(m,at,1);
    return v;
}
static void wr(const Mapping &m,size_t at,uint32_t v)
{
    if (away(m,at)) return;
    if (!failure() && (!m.cpu || (at&3) || m.bytes<4 || at>m.bytes-4 ||
        pong_gpu_st32(m.cpu+at,v))) refuse(m,at,2);
}

static int barrier(void *)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

static uint64_t microseconds()
{
    clock_sec_t s;
    clock_usec_t u;
    clock_get_system_microtime(&s, &u);
    return uint64_t(s) * 1000000 + u;
}

static int now(void *, uint64_t *out)
{
    *out = microseconds();
    return 0;
}

static int wait(void *, unsigned us)
{
    IODelay(us);
    return 0;
}

static void clean(const void *memory, size_t bytes)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const uintptr_t line = 4u << ((ctr >> 16) & 15);
    uintptr_t at = reinterpret_cast<uintptr_t>(memory);
    const uintptr_t end = at + bytes;
    for (at &= ~(line - 1); at < end; at += line)
        __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static bool allocate(Memory &m, size_t bytes)
{
    const size_t backing=(bytes+16383)&~size_t(16383);
    m.keep = IOBufferMemoryDescriptor::inTaskWithOptions(
        kernel_task,
        IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone),
        backing, 16384);
    if (!m.keep) return false;
    IOByteCount contiguous = 0;
    m.cpu = static_cast<uint8_t *>(m.keep->getBytesNoCopy());
    m.pa = m.keep->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
    m.bytes = bytes;
    if (!m.cpu || !m.pa || (m.pa & 16383) || contiguous < backing || m.pa + backing > (UINT64_C(1) << 36))
        return false;
    bzero(m.cpu, backing);
    clean(m.cpu, backing);
    return true;
}

static bool poll(const Mapping &m, size_t at, uint32_t mask, uint32_t wanted, unsigned us)
{
    const uint64_t begin = microseconds();
    for (unsigned n = 0; n < us && microseconds() - begin < us; n++) {
        const uint32_t word=rd(m,at);
        if (failure()) return false;
        if ((word & mask) == wanted) return true;
        IODelay(1);
    }
    return false;
}

// No DT/fuse or VM information is inferred by probing undocumented MMIO.
// The request must match Pong's 16K/4K profile before any clock changes.
static unsigned state, cancel, preflight_done;
static bool cancelled() {return __atomic_load_n(&cancel,__ATOMIC_ACQUIRE)!=0;}
static uint32_t db_copy[0x20000/4];
static PongPowerInputs inputs;
static PongPowerTables power;
static uint32_t old_mx,old_cx;
static uint32_t our_mx,our_cx;
static bool voted, clocks_attempted;
static uint32_t old_vote,old_cx_ctl;
#include "PongActiveVote.inc"

static bool vote_parents()
{
    uint32_t now_mx=0,now_cx=0;
    if (!active_vote(true,now_mx,now_cx)) return false;
    // 500 MHz GMU OPP is SVS. Preserve any higher inherited APSS floor.
    const unsigned vote=power.performance[54];
    uint32_t mx=(vote>>8)&255,cx=vote&255;
    if (now_mx>mx) mx=now_mx;
    if (now_cx>cx) cx=now_cx;
    if (mx==now_mx && cx==now_cx) return true;
    if (!active_vote(false,mx,cx)) return false;
    old_mx=now_mx;old_cx=now_cx;
    our_mx=mx;our_cx=cx;
    voted=true;
    return true;
}
// What vote_parents() raised goes back, unless somebody voted since: then it is theirs.
static bool unvote_parents()
{
    uint32_t mx=0,cx=0;
    if (!voted) return true;
    if (!active_vote(true,mx,cx)) return false;
    if (mx==our_mx && cx==our_cx && !active_vote(false,old_mx,old_cx)) return false;
    voted=false;
    return true;
}

static int clock_read(void *, PongClockWindow w, size_t at, uint32_t *v)
{
    const Mapping &m = (w == PongClockGcc) ? gcc : windows[PongGpuClock];
    if (at > m.bytes - 4) return 1;
    *v = rd(m, at);
    return bad()?1:0;
}

static int clock_write(void *, PongClockWindow w, size_t at, uint32_t v)
{
    const Mapping &m = (w == PongClockGcc) ? gcc : windows[PongGpuClock];
    if (at > m.bytes - 4) return 1;
    wr(m, at, v);
    return bad()?1:0;
}

static int clock_prerequisite(void *)
{
    /* SM8475 GCC GPLL0 (LUCID_EVO) is HW-FSM voted via APCS vote 0x62018 bit 0:
     * check PLL_LOCK_DET (bit 31) and 600 MHz L/ALPHA rate, NOT SW OUTCTRL/OPMODE. */
    const uint32_t mode = rd(gcc, 0), opmode = rd(gcc, 4);
    const uint64_t rate = 19200000ULL * ((rd(gcc, 0x10) & 0xffff) * 65536ULL + (rd(gcc, 0x14) & 0xffff)) / 65536ULL;
    if (!parents_ready || !(mode & 0x80000000u) || rate != 600000000ULL) {
        record("GPLL0 prereq fail", parents_ready, (uint64_t(mode) << 32) | opmode, rate);
        return 1;
    }
    return 0;
}

static const PongClockOps clock_ops={nullptr,clock_read,clock_write,barrier,now,wait,clock_prerequisite};

struct CxTrace {
    struct { const char *block; uint32_t at, value; bool delayed; } field[1+PongCxBranchCount];
    unsigned count;
};
static bool sleeps();          // PongGpuIfpc.inc: GX may be off now
static uint64_t cx_missing;     // the last clock that was off: its register and what that said
static bool cx_live(CxTrace *trace=nullptr)
{
    if (bad() || !parents_ready || !clocks.ready) return false;
    bool ok=true;
    for (unsigned i=0;i<PongCxBranchCount;++i) {
        if (i==PongCxFirstGpucc) {
            const uint32_t power=rd(windows[PongGpuClock],0x953c);
            if (failure()) return false;
            if (trace) trace->field[trace->count++]={"GPUCC",0x953c,power,false};
            if (!(power&0x80000000u)) return false;
        }
        const auto &b=PongCxBranches[i];
        const bool delayed=b.halt==PongHaltDelay;
        if (!delayed && (sleeps() || gpuGate.shut())) {
            // With GX off, for a nap or on the way down, nobody may want a clock that the hardware switches by itself (bit 1). Enabled
            // (bit 0) is what counts then, as in Linux's clk_branch.
            const uint32_t value=rd(b.window==PongClockGcc ? gcc : windows[PongGpuClock],b.offset);
            if (failure()) return false;
            if (!(value&0x80000000u) || (value&3)==3) continue;
        }
        // ready includes the 10 us after each DELAY request. Never probe
        // those branches again, including on the IRQ and teardown paths.
        PongClockResult sample{};
        if (!delayed) {
            const auto status=PongAdrenoWaitCxBranch(&clock_ops,i,&sample);
            if (failure() || (status && status!=PongClockTimeout)) return false;
            if (status) {
                ok=false;
                __atomic_store_n(&cx_missing,uint64_t(b.offset)<<32 | sample.value,__ATOMIC_RELAXED);
            }
        }
        if (trace) trace->field[trace->count++]={b.window==PongClockGcc ? "GCC" : "GPUCC",
            b.offset,delayed ? clocks.before[i] : sample.value,delayed};
        // Only the first trace finishes a powered GPUCC snapshot on timeout.
        if (!ok && (!trace || b.window==PongClockGcc)) return false;
    }
    return ok && !failure();
}
// The caller has a right to GX (PongGpuIfpc.inc), or it may be off by the time this is answered.
static uint32_t gx_waits;
static bool gx_live()
{
    if(!cx_live() || !gmu.gpu_held)return false;
    // While the GMU changes the clock, it says for some microseconds that there is none.
    for(unsigned n=0;rd(windows[PongGpuGmu],gmOffset(0x1f8d0))&3;n++) {
        if(n==20 || failure())return false;
        IODelay(1);
        __atomic_fetch_add(&gx_waits,1u,__ATOMIC_RELAXED);
    }
    return !failure();
}

struct Powered {
    const bool right;
    explicit Powered(size_t smmu):right(gpuGate.enter(me(),windows[PongGpuSmmu].pa+smmu)) {}
    ~Powered() {if(right)gpuGate.leave(me());}
    Powered(const Powered &)=delete;
    Powered &operator=(const Powered &)=delete;
};
static int smmu_read(void *, size_t at, uint32_t *v)
{
    const Powered on(at);
    if (!on.right || !cx_live() || at > windows[PongGpuSmmu].bytes - 4) return 1;
    *v = rd(windows[PongGpuSmmu], at);
    return bad()?1:0;
}

static int smmu_read64(void *, size_t at, uint64_t *v)
{
    const Powered on(at);
    if (!on.right || !cx_live() || at > windows[PongGpuSmmu].bytes - 8) return 1;
    const Mapping &m=windows[PongGpuSmmu];
    if(!away(m,at) && !failure() && ((at&7) || pong_gpu_ld64(m.cpu+at,v))) refuse(m,at,3);
    return bad()?1:0;
}

static int smmu_write(void *, size_t at, uint32_t v)
{
    const Powered on(at);
    if (!on.right || !cx_live() || at > windows[PongGpuSmmu].bytes - 4) return 1;
    wr(windows[PongGpuSmmu], at, v);
    return bad()?1:0;
}

static int smmu_write64(void *, size_t at, uint64_t v)
{
    const Powered on(at);
    if (!on.right || !cx_live() || at > windows[PongGpuSmmu].bytes - 8) return 1;
    const Mapping &m=windows[PongGpuSmmu];
    if(!away(m,at) && !failure() && ((at&7) || pong_gpu_st64(m.cpu+at,v))) refuse(m,at,4);
    return bad()?1:0;
}

static int read_table(void *, uint64_t pa, uint64_t *out)
{
    if (pa < tables.pa || pa - tables.pa > tables.bytes - 8 || (pa & 7)) return 1;
    *out = *reinterpret_cast<const uint64_t *>(tables.cpu + (pa - tables.pa));
    return 0;
}

// Only the worker reports failures. MMIO callbacks and IRQs never print.
static bool failed(const char *step, uint64_t a=0, uint64_t b=0)
{
    record(step,1,a,b);
    return false;
}

static unsigned gmu_slots[2]={~0u,~0u};      // the SMMU's places for the GMU's two streams
// The GMU's bank off and with nothing old in it, its two routes refused, the SMMU itself on.
static bool clear_gmu_bank(bool ex)
{
    const Mapping &m = windows[PongGpuSmmu];
    const unsigned bank = 1;
    wr(m, bank_offset, 0);
    if (rd(m, bank_offset) != 0 || failure()) return failed("FAIL GMU bank disable",bank);
    wr(m, bank_offset + 0x618, 0);
    wr(m, bank_offset + 0x7f0, 0);
    if (!poll(m, bank_offset + 0x7f4, 1, 0, 2000)) return failed("FAIL GMU bank TLB sync",bank);
    const uint32_t fsr=rd(m, bank_offset + 0x58);
    if ((fsr & 0xc00001feu) || failure()) return failed("FAIL GMU bank FSR",bank,fsr);
    wr(m, bank_offset + 4, 0x32b);
    const uint32_t actlr=rd(m, bank_offset + 4);
    if (actlr != 0x32b) return failed("FAIL GMU bank ACTLR",bank,actlr);
    // PTM and VMIDPNE (0x1800) as in Linux's arm_smmu_device_reset(), "disable TLB broadcasting": the driver invalidates by the registers.
    // The firmware leaves the SMMU among those that have to answer each TLBI of the CPUs, which it could not without its clocks.
    const uint32_t scr = (rd(m, 0) & ~9u) | 0x1c06u | (ex ? 8u : 0u);
    wr(m, 0, scr);
    if (failure()) return failed("FAIL SMMU SCR0",scr);
    for (unsigned i = 0; i < 2; i++) {
        wr(m, 0xc00 + 4 * gmu_slots[i], 0x20000);
        wr(m, 0x800 + 4 * gmu_slots[i], (ex ? 0 : 0x80000000u) | (i ? 0x405u : 5u));
        wr(m, 0xc00 + 4 * gmu_slots[i], 0x20000 | (ex ? 1024 : 0));
        if (failure()) return failed("FAIL GMU program route",i,gmu_slots[i]);
    }
    return true;
}
// From the tables in memory, which start_smmu() built once.
static bool start_gmu_bank()
{
    PongAdrenoSmmuResult result = {};
    const auto status = PongAdrenoSmmuStart(&smmu_io, 0x03da0000, PongAdrenoSmmuGmu, 1, gmu_slots,
                                            &config, &audit, 4096, &context, &result);
    record("GMU native4K context", status, 1, result.phase);
    if (status != ArmSmmu4KSuccess) {
        record("GMU stream state", status, result.streams.scr0, result.streams.global_fault);
    }
    if (status == ArmSmmu4KStateMismatch) {
        const auto &v = result.context.readback;
        record("GMU mismatch CBAR/CBA2R", status, v.cbar, v.cba2r);
        record("GMU mismatch TCR/TCR2", status, v.tcr, v.tcr2);
        record("GMU mismatch SCTLR/MAIR", status, v.sctlr, (uint64_t(v.mair1) << 32) | v.mair0);
        record("GMU mismatch roots", status, v.ttbr0, v.ttbr1);
    }
    return status == ArmSmmu4KSuccess;
}

static bool start_smmu()
{
    const Mapping &m = windows[PongGpuSmmu];
    const uint32_t id0 = rd(m, 0x20), id1 = rd(m, 0x24), id2 = rd(m, 0x28);
    const uint32_t gfsr = rd(m, 0x48);
    if (failure()) return failed("FAIL SMMU read IDs/GFSR");
    record("GPU SMMU actual IDs", gfsr, (uint64_t(id0) << 32) | id1, id2);
    const unsigned groups = id0 & 255, banks = id1 & 255;
    if ((id1 >> 31) || groups < 2 || banks < 2 || gfsr) {
        record("FAIL SMMU IDs/GFSR", 1, gfsr, (uint64_t(groups) << 32) | banks);
        return false;
    }
    const unsigned pages = 1u << (((id1 >> 28) & 7) + 1);
    const bool ex = (id0 >> 8) & 1;
    // Never inspect TTBRs, CBARs or control words in an unrelated bank.
    // Cold isolated GPU SMMU only, never a live or ambiguous route.
    if (!PongAdrenoSmmuFits(pages,banks,groups) ||
        (id2&15)<1 || ((id2>>4)&15)<1)
        return failed("FAIL SMMU geometry", pages, id2);
    for(unsigned i=0;i<groups;i++) {
        const uint32_t smr=rd(m,0x800+4*i),sc=rd(m,0xc00+4*i);
        if (failure()) return failed("FAIL SMMU route scan",i);
        if (!(ex ? !!(sc&1024) : !!(smr&0x80000000u))) continue;
        const uint32_t mask=(smr>>16)&(ex?65535:32767),sid=smr&65535;
        const unsigned base=sid&~0x400u;
        if ((mask && mask!=0x400) || (base!=0 && base!=1 && base!=5) || !(sc&0x30000)) {
            record("refuse foreign SMMU route",1,smr,sc);
            return false;
        }
    }
    if (rd(m,pages*4096)&1) return failed("FAIL live GPU bank",0);
    if (rd(m,(pages+1)*4096)&1) return failed("FAIL live GMU bank",1);
    if (failure()) return failed("FAIL SMMU bank check");
    unsigned (&slots)[2] = gmu_slots, found = 0;
    for (unsigned i = 0; i < groups; i++) {
        const uint32_t smr = rd(m, 0x800 + 4 * i), s2cr = rd(m, 0xc00 + 4 * i);
        if (failure()) return failed("FAIL GMU existing route scan",i);
        const bool valid = ex ? !!(s2cr & 1024) : !!(smr & 0x80000000);
        if (!valid) continue;
        const uint32_t mask = (smr >> 16) & (ex ? 65535 : 32767), sid = smr & 65535;
        const bool matches = !((sid ^ 5) & ~mask & 65535) || !((sid ^ 0x405) & ~mask & 65535);
        if (!matches) continue;
        if ((mask != 0 && mask != 0x400) || (sid & ~0x400u) != 5)
            return failed("FAIL GMU route mask/SID",i,smr);
        wr(m, 0xc00 + 4 * i, 0x20000 | (ex ? 1024 : 0));
        const uint32_t route = rd(m, 0xc00 + 4 * i);
        if (route != (0x20000u | (ex ? 1024u : 0u))) return failed("FAIL GMU fault route",i,route);
        if (found < 2) slots[found++] = i;
        else return failed("FAIL GMU extra route",i,smr);
    }
    for (unsigned i = 0; i < groups && found < 2; i++) {
        const uint32_t smr = rd(m, 0x800 + 4 * i), s2cr = rd(m, 0xc00 + 4 * i);
        if (failure()) return failed("FAIL GMU free route scan",i);
        const bool valid = ex ? !!(s2cr & 1024) : !!(smr & 0x80000000);
        if (!valid && i != slots[0]) slots[found++] = i;
    }
    if (found != 2) return failed("FAIL GMU route count",found,groups);
    bank_offset = uint64_t(pages + 1) * 4096;
    if (!clear_gmu_bank(ex)) return false;
    if (!allocate(cache, 0xffc000)) return failed("FAIL GMU cache allocation");
    if (!allocate(dummy, 0x2000)) return failed("FAIL GMU dummy allocation");
    if (!allocate(hfi, 0x4000)) return failed("FAIL GMU HFI allocation");
    if (!allocate(logmem, 0x4000)) return failed("FAIL GMU log allocation");
    if (!allocate(tables, 32 * 4096)) return failed("FAIL GMU table allocation");
    Memory *shared_pages[] = {&dummy, &hfi, &logmem};
    for (unsigned i=0; i<sizeof(shared_pages)/sizeof(*shared_pages); ++i) {
        Memory *shared=shared_pages[i];
        const NativeAdrenoPhysicalSpan span = {0, shared->pa, (shared->bytes+16383)&~size_t(16383)};
        const auto status=NativeAdrenoSetPagesCacheMode(&span, 1, true);
        if (status) return failed("FAIL GMU shared cache mode",i,unsigned(status));
    }
    Memory *mem[] = {&cache, &dummy, &hfi, &logmem};
    const uint64_t iovas[] = {0x4000, 0x60000000, 0x60002000, 0x60006000};
    for (unsigned i = 0; i < 4; i++) ranges[i] = {iovas[i], mem[i]->pa, mem[i]->bytes, i ? 3u : 15u, 0, 2};
    table_config = {32, 36, tables.pa, 8192};
    const auto built=ArmSmmu4KBuild(&table_config, ranges, 4, reinterpret_cast<uint64_t *>(tables.cpu), 32, &table_result);
    if (built) return failed("FAIL GMU page tables",built);
    clean(tables.cpu, tables.bytes);
    region = {ranges, 4, 32, 32 * 512, visited, sizeof(visited)};
    audit = {{nullptr, read_table}, &region, nullptr};
    config = {};
    config.lower = &table_config;
    config.lower_tables = &table_result;
    config.id0 = id0;
    config.id2 = id2;
    config.asid = 1;
    config.continue_after_fault = 1;
    smmu_io = {nullptr, m.bytes, smmu_read, smmu_read64, smmu_write, smmu_write64, barrier};
    return start_gmu_bank();
}

static int healthy(void *)
{
    if (!cx_live() || !context.ready) return 1;
    if (rd(windows[PongGpuSmmu], 0x48) & 0x3ffu) return 1;
    if (rd(windows[PongGpuSmmu], bank_offset + 0x58) & 0xc00001feu) return 1;
    return bad()?1:0;
}

#include "PongGpuIfpc.inc"

// The Core window is GX, but for GBIF_HALT: that one works while GX is off.
static bool in_gx(unsigned w,size_t at) {return w==PongGpuCore && at!=0x3c45u*4;}
static int gpu_read(void *, unsigned w, size_t at, uint32_t *v)
{
    if (w >= PongGpuWindowCount || at > windows[w].bytes - 4) return 1;
    const GxRight gx(in_gx(w,at),uint32_t((windows[w].pa+at-0x03d00000)/4));
    if (!gx.right || !cx_live() || (in_gx(w,at) && !gx_live())) return 1;
    *v = rd(windows[w], at);
    return bad()?1:0;
}

static int gpu_write(void *, unsigned w, size_t at, uint32_t v)
{
    if (w >= PongGpuWindowCount || at > windows[w].bytes - 4) return 1;
    const GxRight gx(in_gx(w,at),uint32_t((windows[w].pa+at-0x03d00000)/4));
    if (!gx.right || !cx_live() || (in_gx(w,at) && !gx_live())) return 1;
    wr(windows[w], at, v);
    return bad()?1:0;
}

static int publish(void *, void *owned_cpu, size_t bytes)
{
    clean(owned_cpu, bytes);
    return 0;
}

// gpu_read and gpu_write ask for GX themselves where a register is part of it.
static int cp_read(void *, uint32_t reg, uint32_t *value)
{
    if (reg!=0x1f8d0 && !live()) return 1;
    const uint64_t pa = 0x03d00000ULL + uint64_t(reg) * 4;
    const unsigned order[] = {PongGpuCore, PongGpuAo, PongGpuRscc, PongGpuGmu};
    for (unsigned w : order) {
        if (pa >= PongAdrenoWindows[w].physical && pa + 4 <= PongAdrenoWindows[w].physical + windows[w].bytes)
            return gpu_read(nullptr, w, size_t(pa - PongAdrenoWindows[w].physical), value);
    }
    return 1;
}

static int cp_write(void *, uint32_t reg, uint32_t value)
{
    if (reg!=0x1f8d0 && !live()) return 1;
    if (reg==0x807) {
        // CP_RB_WPTR, the doorbell. While GX may sleep it is not worth an OOB each time: the GMU drops a write that comes too late and says so.
        const bool held=ifpc.held();
        const bool ok=held ? gx_live() && !ifpcOps.doorbell(nullptr,value) : ifpc.ring(value);
        if (held) ifpc.leave(IfpcHold);
        pong_quiet_ring(PongQuietGpu); // Work for the GPU, so also for its clock (scale())
        return ok?0:1;
    }
    const uint64_t pa = 0x03d00000ULL + uint64_t(reg) * 4;
    const unsigned order[] = {PongGpuCore, PongGpuAo, PongGpuRscc, PongGpuGmu};
    for (unsigned w : order) {
        if (pa >= PongAdrenoWindows[w].physical && pa + 4 <= PongAdrenoWindows[w].physical + windows[w].bytes)
            return gpu_write(nullptr, w, size_t(pa - PongAdrenoWindows[w].physical), value);
    }
    return 1;
}

static bool preflight()
{
    NativeAdrenoCpuState cpu{};
    const IOReturn page=NativeAdrenoQueryCpuPages(&cpu);
    record("CPU page and SMMU granule",page,cpu.kernel_page_bytes,4096);
    if (page || cpu.kernel_page_bytes!=16384) return failed("FAIL preflight CPU pages",page,cpu.kernel_page_bytes);
    PongZapPlan zap{};
    auto zs=PongAdrenoPlanZap(PongAdrenoZapMdt,PongAdrenoZapMdtBytes,&zap);
    record("Pong PAS13 plan",zs,zap.segment_bytes,zap.signature_bytes);
    if(zs || zap.load_file_index!=1 || zap.signature_file_index!=2 ||
       zap.segment_bytes!=2236 || zap.signature_bytes!=3896 || zap.image_span>PongZapReservedBytes)
        return failed("FAIL preflight PAS13 plan",zs,zap.image_span);
    if(!db.cpu && !map(db,0x80860000,0x20000)) return failed("FAIL preflight cmd-db mapping");
    for(size_t i=0;i<sizeof(db_copy)/4;i++) db_copy[i]=rd(db,4*i);
    if(failure()) return failed("FAIL preflight cmd-db read",failure());
    auto status=PongAdrenoReadPowerInputs(reinterpret_cast<uint8_t *>(db_copy),
                   sizeof(db_copy),PongAdrenoChipId,&inputs);
    if(!status) status=PongAdrenoBuildPowerTables(&inputs,PongAdrenoBootPowerLevel,&power);
    record("cmd-db stock A730v3",status,inputs.db_version,PongAdrenoChipId);
    if(status || power.gpu_index!=2 || power.bus_index!=2 || power.performance[10]!=285000)
        return failed("FAIL preflight power tables",status,power.performance[10]);
    record("285 MHz GX MX and CX",0,power.performance[8],power.performance[9]);
    return true;
}

#include "DbgGpu.h"
#include "PongGpuFreq.inc"

// The firmware anew into the memory that the GMU's bank shows it, and its HFI up to the first vote: 285 MHz.
static bool start_gmu()
{
    constexpr unsigned power_level=PongAdrenoBootPowerLevel;
    PongGpuGmuConfig gc = {
        PongAdrenoChipId, PongAdrenoGmuFirmware, PongAdrenoGmuFirmwareBytes,
        {reinterpret_cast<volatile uint32_t *>(cache.cpu), cache.bytes, 0x4000},
        {reinterpret_cast<volatile uint32_t *>(dummy.cpu), dummy.bytes, 0x60000000},
        {reinterpret_cast<volatile uint32_t *>(hfi.cpu), hfi.bytes, 0x60002000},
        {reinterpret_cast<volatile uint32_t *>(logmem.cpu), logmem.bytes, 0x60006000}
    };
    PongGpuGmuResult gr = {};
    record("start GMU",0);
    const auto gs = PongAdrenoGmuStart(&gmu, &gc, &gr);
    record("GMU fw/HFI", gs, (uint64_t(gr.last_register) << 32) | gr.last_value, gr.phase);
    if (gs) return failed(gr.step,gr.phase,gs);
    PongGpuPowerResult pr = {};
    record("GMU versions",0,gr.core_version,gr.hfi_version);
    const auto ps = PongAdrenoGmuStartPower(&gmu, &inputs, power_level, &pr);
    record("GMU power", ps, (uint64_t(pr.command) << 32) | pr.firmware_error, pr.acknowledged);
    if (ps) return failed("FAIL GMU power phase/transport",pr.phase,pr.transport);
    record("GMU freq/bw ok", 0, PongAdrenoPowerLevels[power_level].hz, PongAdrenoPowerLevels[power_level].bus);
    const unsigned messages=gmu.ifpc?5:4;
    record("IFPC 0 off 2 told 3 refused",0,gmu.ifpc);
    versionOK=gr.core_version==0x40000007 && gr.hfi_version==0x20010000 &&
        pr.acknowledged==messages && pr.published==messages;
    return true;
}

static IOLock *parkLock;     // PongGpuPark.inc
static bool bringup()
{
    if (!map(gcc,0x100000,0x1f4200) || !map(rsc,0x17a20000,0x10000) ||
        !map(windows[PongGpuClock],0x03d90000,0xa000)) return failed("FAIL clock/RSC map");
    for (unsigned i=0;i<PongGpuWindowCount;i++) {
        if(i!=PongGpuClock && !map(windows[i],PongAdrenoWindows[i].physical,PongAdrenoWindows[i].bytes))
            return failed("FAIL GPU window map",i,PongAdrenoWindows[i].physical);
    }
    record("checking DRV2",0);
    if (cancelled() || !(rd(gcc,0)&0x80000000u) || !vote_parents()) {
        record("refuse GPLL0 or parent votes",1);return false;
    }
    parents_ready=1;
    const auto cfg_at=PongCxBranches[PongCxCfg].offset;
    const uint32_t cfg=rd(gcc,cfg_at);
    if (failure()) return failed("FAIL GCC CFG read",cfg_at);
    if (!(cfg&1)) wr(gcc,cfg_at,cfg|1);
    IODelay(10);
    PongClockResult sample{};
    const auto status=PongAdrenoWaitCxBranch(&clock_ops,PongCxCfg,&sample);
    if (!(cfg&1) && sample.polls && (sample.value&1)) clocks.changed|=1u<<PongCxCfg;
    if (status) return failed("FAIL GCC CFG clock",cfg_at,sample.value);
    const Mapping &cc=windows[PongGpuClock];
    const uint32_t gx=rd(cc,0x905c);
    old_cx_ctl=rd(cc,0x9108);
    record("cold GPUCC GX CX",0,gx,old_cx_ctl);
    if ((gx&0x80000000u) || (old_cx_ctl&2) || cancelled()) return failed("FAIL cold GX CX or cancel",gx,old_cx_ctl);
    old_vote=rd(gcc,0x62000);

    clocks_attempted=true;
    PongClockResult cr = {};
    const auto cs = PongAdrenoEnableCxClocks(&clock_ops, &clocks, &cr);
    record("CX clocks", cs, (uint64_t(cr.offset) << 32) | cr.value, cr.phase);
    if (cs) return false;
    CxTrace trace{};
    const bool live=cx_live(&trace);
    for (unsigned i=0;i<trace.count;i++) {
        const auto &f=trace.field[i];
        if (f.at==0x953c)
            IOLog("pong-gpu-cx: %s+0x%x=0x%08x PWR_ON=%u\n",f.block,f.at,f.value,f.value>>31);
        else
            IOLog("pong-gpu-cx: %s+0x%x=0x%08x CLK_OFF=%u%s\n",f.block,f.at,f.value,f.value>>31,
                  f.delayed ? " pre-request delay=10us" : "");
    }
    const bool stop=cancelled();
    IOLog("pong-gpu-cx: count=%u parents=%u ready=%u failure=0x%llx live=%u cancel=%u\n",
          trace.count,parents_ready,clocks.ready,(unsigned long long)failure(),unsigned(live),unsigned(stop));
    if (!live || stop) return failed(!live ? "FAIL CX live" : "FAIL CX cancelled",trace.count,failure());
    const uint32_t reset = rd(windows[PongGpuGmu], gmOffset(GEN7_GMU_CM3_SYSRESET));
    if (failure()) return failed("FAIL CM3 reset read");
    if (reset != 1) {
        record("SKIP CM3 not in reset", 1, reset);
        return false;
    }
    record("CM3 reset verified",0);
    if (!start_smmu()) {
        record("FAIL GMU SMMU", 1);
        return false;
    }
    ifpcLock=IOLockAlloc();
    if (!ifpcLock) return failed("FAIL IFPC lock");
    parkLock=IOLockAlloc();
    if (!parkLock) return failed("FAIL park lock");
    ifpc.io=ifpcOps;
    PongCpOps cp = {{nullptr, cp_write, cp_read, barrier, nullptr, nullptr,
        [](void *) {return pong_gx_enter(0);},[](void *,unsigned right) {pong_gx_leave(right);},
        [](void *) {return int(pong_gx_may_sleep());}}, smmu_io, record};
    const auto prepared = PongAdrenoCpPrepare(&cp);
    if (prepared) {
        record("FAIL GPU ctx prep", unsigned(prepared));
        return false;
    }
    gmu.io = {nullptr, healthy, gpu_read, gpu_write, barrier, publish, now, wait};
    // Only makes kern.pong_gpu_ifpc possible: GX sleeps when that is set. pong-gpu-ifpc=0 leaves the message to the firmware out.
    unsigned tell=1;
    PE_parse_boot_argn("pong-gpu-ifpc",&tell,sizeof tell);
    gmu.ifpc=tell==1;
    if (!start_gmu()) return false;
    const auto cp_status = PongAdrenoCpStart(&gmu);
    record("CP test",unsigned(cp_status));
    return !cp_status && !gmu.hfi.poisoned && !gmu.hfi.pending_header;
}

static int hfi_wait(void *) { IODelay(100);return 0; }
// The CP is quiet (PongAdrenoCpQuiesce): nothing of the GPU's is under way on the bus after this.
static bool halt()
{
    const Mapping &gm=windows[PongGpuGmu],&core=windows[PongGpuCore];
    if (!poll(gm,gmOffset(0x23b0c),1u<<23,0,100000)) return failed("FAIL shutdown GMU idle");
    for(unsigned mask=1;mask<=2;mask<<=1) {
        wr(core,0x3c45u*4,mask);
        if (!poll(core,0x3c46u*4,mask,mask,10000)) return failed("FAIL shutdown GBIF halt ACK",mask);
    }
    wr(core,0x3c45u*4,0);
    return !failure() || failed("FAIL shutdown GBIF release");
}
// gen7_gmu_wait_for_lowest_idle: a firmware that was told of IFPC turns GX off by itself once nobody asks for it.
static bool lowest_idle()
{
    const Mapping &gm=windows[PongGpuGmu];
    for(const uint64_t begin=microseconds();microseconds()-begin<100000;IODelay(20)) {
        if (rd(gm,gmOffset(IfpcPowerState))==3 && (rd(gm,gmOffset(IfpcGxStatus))&3)) return true;
        if (failure()) return false;
    }
    return false;
}
// gen7_complete_rpmh_votes: none of the RSC's four command sets is under way.
static bool votes_done(unsigned us)
{
    static const size_t status[]={0x346,0x3ee,0x496,0x53e}; // GEN7_RSCC_TCS0_DRV0_STATUS and on
    bool ok=true;
    for(const size_t reg : status) ok&=poll(windows[PongGpuRscc],reg*4,1,1,us);
    return ok;
}
// gen7_gmu_power_off() up to its clocks: GX off, the GMU's votes at the RPMh given back, its processor in reset. After the first line only
// a new start of the GMU brings GX back.
static bool slumber()
{
    const Mapping &gm=windows[PongGpuGmu];
    gmu.gpu_held=0; // no more core accesses
    wr(gm,gmOffset(GEN7_GMU_HOST2GMU_INTR_SET),1u<<31);
    if (gmu.ifpc==2 && !lowest_idle()) return failed("FAIL shutdown lowest idle",rd(gm,gmOffset(IfpcPowerState)),rd(gm,gmOffset(IfpcGxStatus)));
    if (!votes_done(2000)) return failed("FAIL shutdown RPMh votes");
    wr(gm,gmOffset(0x1f840),0);
    if (failure()) return failed("FAIL shutdown OOB release");
    uint32_t msg[2]={0,0},response[16]={},error=0;
    size_t count=0;
    const auto ack=PongAdrenoHfiExchange(&gmu.hfi,33,msg,2,10000,hfi_wait,response,16,&count,&error);
    record("HFI PREPARE_SLUMBER",ack,error,count);
    if (ack || error) return failed("FAIL shutdown HFI slumber",ack,error);
    wr(gm,gmOffset(IfpcFence),0);
    if (!poll(gm,gmOffset(0x23b0c),1u<<23,0,10000)) return failed("FAIL shutdown slumber idle");
    const uint32_t mask=rd(gm,gmOffset(GEN7_GMU_GMU2HOST_INTR_MASK));
    wr(gm,gmOffset(GEN7_GMU_GMU2HOST_INTR_MASK),~0u);
    if (const auto status=PongAdrenoGmuSleepRsc(&gmu)) return failed("FAIL shutdown RSC sleep",status);
    wr(gm,gmOffset(GEN7_GMU_GMU2HOST_INTR_MASK),mask);  // nothing runs that could raise one, and the next start finds what the first found
    if (!poll(windows[PongGpuClock],0x905c,1u<<31,0,10000)) return failed("FAIL shutdown GX off");
    record("CM3 reset, RSC sleep and GX off",0);
    return true;
}
static bool shutdown()
{
    if (!gx_live()) return failed("FAIL shutdown GX live");
    if (!PongAdrenoCpQuiesce()) return failed("FAIL shutdown CP quiesce");
    record("CP drained, IRQ closed",0);
    if (!halt() || !slumber()) return false;
    PongAdrenoSmmuResult r={};
    if (!cx_live()) return failed("FAIL shutdown CX live");
    if (!PongAdrenoCpStopContext()) return failed("FAIL shutdown GPU context");
    const auto stopped=PongAdrenoSmmuStop(&smmu_io,0x03da0000,4096,&context,&r);
    if (stopped) return failed("FAIL shutdown GMU context",stopped,r.phase);
    record("GPU and GMU translations stopped",0);
    return true;
}

#include "PongGpuPark.inc"

static bool restore()
{
    auto bits=[](const Mapping &m,size_t at,uint32_t mask,uint32_t old) {
        const uint32_t current=rd(m,at);
        if (!failure() && (current&mask)==(old&mask)) return true;
        wr(m,at,(current&~mask)|(old&mask));
        const uint32_t value=rd(m,at);
        if (failure() || (value&mask)!=(old&mask))
            return failed("FAIL restore register",m.pa+at,(uint64_t(old&mask)<<32)|value);
        return true;
    };
    auto undo_branch=[&bits](unsigned i) {
        if (!(clocks.changed&(1u<<i))) return true;
        const auto &b=PongCxBranches[i];
        return bits(b.window==PongClockGcc ? gcc : windows[PongGpuClock],b.offset,1,0);
    };
    if(clocks_attempted) {
        const Mapping &cc=windows[PongGpuClock];
        if (!cx_live()) return failed("FAIL restore CX live");
        if ((rd(cc,0x905c)&0x80000000u) || failure()) return failed("FAIL restore GX off");
        clocks.ready=0;
        // Keep CFG until the CX collapse and status check are complete.
        for (unsigned i=PongCxBranchCount;i>PongCxCfg+1;--i)
            if (!undo_branch(i-1)) return false;
        if (!bits(gcc,0x62000,3u<<15,old_vote) || !bits(cc,0x9108,0xf807,old_cx_ctl)) return false;
        if ((old_cx_ctl&1) && !poll(cc,0x953c,1u<<31,0,10000)) return failed("FAIL restore CX collapse");
        const uint32_t status=rd(cc,0x953c);
        if (failure()) return failed("FAIL restore CX status");
        record("CX GDSC and branches restored",0,old_cx_ctl,status);
    }
    if (!undo_branch(PongCxCfg)) return false;
    if (voted && !active_vote(false,old_mx,old_cx)) return failed("FAIL restore ARC MX CX",old_mx,old_cx);
    parents_ready=0;
    return true;
}

static void worker(void *arg,wait_result_t)
{
    const unsigned mode=unsigned(uintptr_t(arg));
    record("worker",0,mode);
    bool ok=preflight();
    unsigned next=0;
    if (mode==2 || mode==3) {
        if (ok && !cancelled()) {
            ok=bringup();
            if(ok && mode==3) {
                if(cancelled()) ok=failed("FAIL held cancelled");
                else ok=!PongAdrenoCpPublishOffscreen();
                record("offscreen hold until reset",ok?0:1);
                next=ok?5:4;
            } else {
                if(ok) ok=shutdown();
                if(!failure() && (ok || !clocks_attempted)) ok=restore() && ok;
                else record("uncertain ownership, retain DMA and clocks until reset",1);
            }
        } else if(ok) ok=failed("FAIL worker cancelled");
        if(!next) next=ok?3:4;
    } else if (!ok) next=4;
    if (failure()) {
        record("access denied, stopped",1,failure()>>56,failure()&0x00ffffffffffffffULL);
        next=4; ok=false;
    }
    if(mode==1 && ok && !cancelled()) __atomic_store_n(&preflight_done,1u,__ATOMIC_RELEASE);
    record("worker finished",ok?0:1,next,cancelled());
    __atomic_store_n(&state,next,__ATOMIC_RELEASE);
    if(next==5)scale();
    thread_terminate(current_thread());
}
}
extern "C" unsigned pong_gpu_state(void) { return __atomic_load_n(&state,__ATOMIC_ACQUIRE); }
extern "C" int pong_gpu_request(unsigned mode)
{
    if(mode>3) return EINVAL;
    if(mode==3 && !__atomic_load_n(&preflight_done,__ATOMIC_ACQUIRE)) {
        IOLog("pong-gpu: FAIL mode 3 needs preflight\n");
        return EINVAL;
    }
    if(!mode) {
        __atomic_store_n(&cancel,1u,__ATOMIC_RELEASE);
        return 0;
    }
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&state,&expected,mode==3?2u:mode,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
        return EBUSY;
    __atomic_store_n(&cancel,0u,__ATOMIC_RELEASE);
    thread_t thread=nullptr;
    if(kernel_thread_start(worker,reinterpret_cast<void *>(uintptr_t(mode)),&thread)!=KERN_SUCCESS) {
        __atomic_store_n(&state,0u,__ATOMIC_RELEASE);
        IOLog("pong-gpu: FAIL worker start mode=%u\n",mode);
        return EAGAIN;
    }
    thread_deallocate(thread);
    return 0;
}

extern "C" bool pong_reset_enter()
{
    for(unsigned i=0;i<200;i++) {
        unsigned idle=0;
        if(__atomic_compare_exchange_n(&resetOwner,&idle,2u,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return true;
        IOSleep(1);
    }
    return false;
}
extern "C" void pong_reset_leave() {__atomic_store_n(&resetOwner,0u,__ATOMIC_RELEASE);}

// Reuse the live branch rules and the stock 0x03d68000 GMU mapping.
extern "C" bool pong_gpu_held_power()
{
    if(failure())return failed("FAIL held access denied",failure()>>56,failure()&0x00ffffffffffffffULL);
    // The worker checked an empty, unpoisoned HFI before publication.
    // A live blocking DCVS vote can overlap this health check. Only the
    // worker touches mutable queue state. Keep the fatal MMIO checks.
    if(!gmu.gpu_held || !gmu.power_started || !gmu.fw_ready || !gmu.hfi_ready ||
       gmu.poisoned)
        return failed("FAIL held GMU/HFI",gmu.gpu_held,gmu.power_started);
    // The GMU no longer answers as it should (PongGpuIfpc.h): the name of what failed, and nothing of GX is touched again.
    if(const char *why=PongIfpc::get(ifpc.error))return failed(why);
    if(!live())return failed("FAIL held GX live",failure(),__atomic_load_n(&cx_missing,__ATOMIC_RELAXED));
    if(healthy(nullptr))return failed("FAIL held GMU translations",failure());
    const auto &gm=windows[PongGpuGmu];
    const uint32_t hfi=rd(gm,gmOffset(GEN7_GMU_GMU2HOST_INTR_INFO));
    const bool was=sleeps();
    const uint32_t ao=rd(gm,gmOffset(0x23b05));
    if(failure())return failed("FAIL held GMU status read",failure());
    // CM3 fault, watchdog bite, AHB fence error or host AHB error. Never acknowledge from here. The fence error is a dropped doorbell
    // while GX may sleep, and ring() already gave it again: aoFault() clears that one.
    if((hfi&(1u<<23)) || ifpc.aoFault(ao,was))return failed("FAIL held GMU interrupt",hfi,ao);
    return true;
}

extern "C" void pong_gpu_held_failed()
{
    unsigned expected=5;
    __atomic_compare_exchange_n(&state,&expected,4u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}

// kern.pong_gpu_park and the system sleep (PongSleep.cpp). 1: the GPU goes off once it is done with its work; `ms` is how long to wait for
// that. 0: it is off. Positive: there is no GPU to turn off. Negative: it was busy or did not go off, and runs as before.
// 0: it comes back; with `ms` 0 the caller does not wait for it. Both may be called from any thread that may sleep, but not from one that
// holds something the GPU's users need.
extern "C" int pong_gpu_park(int on,uint32_t ms) {return park_request(on!=0,ms,0);}
// Off, and back by itself after `limit` ms.
extern "C" int pong_gpu_park_for(uint32_t ms,uint32_t limit) {return park_request(1,ms,limit);}
extern "C" int pong_gpu_park_text(char *text,size_t size)
{
    static const char *const names[]={"runs","going off","off","coming back","lost"};
    return snprintf(text,size,"%s | off %u times, failures %u, forced %u, more tries up %u, last failure: %s | "
        "waited %u us, down %u us, up %u us | GPUCC while off: power %x cx %x gx %x | refused %u accesses, last at %llx",
        names[park.state],park.runs,park.failures,park.forced,park.retries,park.step ? park.step : "-",park.drain,park.down,park.up,
        park.status,park.cx,park.gx,gpuGate.refused,(unsigned long long)gpuGate.refusedAt);
}

extern "C" unsigned pong_gpu_hfi_index(void)
{
    return __atomic_load_n(&lastIndex,__ATOMIC_ACQUIRE);
}
extern "C" const PongPowerTables *pong_gpu_power_table(void)
{
    return gpuState()==5?&power:nullptr;
}
extern "C" void pong_gpu_freq_snapshot(PongFreqStatus *s)
{
    auto lock=__atomic_load_n(&freqLock,__ATOMIC_ACQUIRE);
    if(lock) {
        IOLockLock(lock);
        *s=published;
        s->pin=requested;
        IOLockUnlock(lock);
    } else {
        *s=PongFreqStatus{};
        s->pin=-1;
        s->level=gpuState()==5?2:0;
    }
    if(gpuState()!=5)s->active=s->level=0;
}
extern "C" int pong_gpu_pin(int value)
{
    if(value!=-1 && (value<1 || value>13))return EINVAL;
    auto lock=__atomic_load_n(&freqLock,__ATOMIC_ACQUIRE);
    if(!lock)return ENXIO;
    IOLockLock(lock);
    int result=0;
    if(!published.active || gpuState()!=5 || cancelled())result=ENXIO;
    else {requested=value;pong_quiet_ring(PongQuietGpu);}
    IOLockUnlock(lock);
    return result;
}
