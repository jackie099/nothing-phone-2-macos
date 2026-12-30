/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// Included inside the platform namespace. The GPU without any power while the phone sleeps: GX, the GMU and CX off, their votes given back.
// Everything that a client owns is in memory (its address space, buffers, command queues, the ring) and stays there. What was only in
// registers is written again by the way back, with the functions of the first start. Order as in Qualcomm's KGSL (gen7_gmu_power_off,
// gen7_gmu_boot) and Linux (a6xx_gmu_stop, a6xx_gmu_resume).
//
// Who wants the GPU meanwhile waits at the driver's lock (native_adreno_hold), as behind any other long owner of it. So the way back is
// not left to the first frame: nobody could tell that somebody waits, the wake would have to pay for it in its first picture, and a GPU that
// does not come back should be known at once. It starts with the first word of a wake and runs beside the rest of it.
//
// One thread does both ways, because the lock belongs to a thread. The gate (PongGpuPark.h) lets only this thread at the registers.
extern "C" {
bool pong_adsp_take_tcs(void);      // Adsp.cpp: the one lease for the voting slots
void pong_adsp_drop_tcs(void);
bool native_adreno_hold(uint32_t ms);
void native_adreno_release(bool again);
bool pong_reset_enter();
void pong_reset_leave();
bool pong_gpu_held_power();
void pong_gpu_held_failed();
int pong_gpu_ifpc_set(int on);
}
enum ParkState : unsigned { ParkRuns, ParkGoing, ParkOff, ParkComing, ParkLost };
static struct {
    unsigned state;                         // written by the thread only
    unsigned wanted,asked,answered;         // under parkLock, with the next two
    uint32_t budget,limit;                  // ms to wait for a busy GPU; ms after which it comes back by itself, 0 never
    bool sleepy;                            // GX was allowed to sleep (kern.pong_gpu_ifpc)
    uint32_t scr0,acr;                      // of the GPU's SMMU, with its routes
    uint32_t smr[PongAdrenoStreamSlots],s2cr[PongAdrenoStreamSlots];
    // For kern.pong_gpu_park
    unsigned runs,failures,forced,retries;
    uint32_t drain,down,up;                 // us
    uint32_t status,cx,gx;                  // GPUCC 0x953c, 0x9108 and 0x905c with the power off
    const char *step;                       // the last failure
} park;

// gen7_gmu_pwrctrl_suspend: the GMU did not do as asked, or not to the end. Its processor stops wherever it is, the buses with it, and GX is
// turned off from here. Nothing is left of the session, but nothing waits for it either: no job was under way.
static void force_off()
{
    const Mapping &gm=windows[PongGpuGmu],&core=windows[PongGpuCore],&cc=windows[PongGpuClock];
    gmu.gpu_held=0;
    if (!cx_live()) return;         // The start did not get that far
    (void)votes_done(1000);
    wr(gm,gmOffset(IfpcFenceClear),7);
    wr(gm,gmOffset(IfpcFence),0);
    wr(gm,gmOffset(GEN7_GMU_CM3_SYSRESET),1);
    (void)barrier(nullptr);
    const bool up=!(rd(gm,gmOffset(IfpcGxStatus))&3);
    if (up) {
        wr(core,0x16*4,1);          // RBBM_GBIF_HALT
        (void)poll(core,0x17*4,1,1,100000);
    }
    wr(core,0x3c45*4,2);            // GBIF_HALT: what is on its way out of CX
    (void)poll(core,0x3c46*4,2,2,100000);
    if (up) wr(core,0x43*4,1);      // RBBM_SW_RESET_CMD
    (void)barrier(nullptr);
    IODelay(100);
    wr(cc,0x905c,rd(cc,0x905c)|1);  // SW_COLLAPSE, as after a cold start
    if (!poll(cc,0x905c,1u<<31,0,10000)) (void)failed("FAIL park GX stays on",rd(cc,0x905c));
    (void)PongAdrenoGmuSleepRsc(&gmu);
}

static bool cx_off()
{
    const Mapping &cc=windows[PongGpuClock];
    PongClockResult r={};
    const auto status=PongAdrenoDisableCxClocks(&clock_ops,&clocks,&r);
    // The clock controller answers without CX: its own bus clock stays on.
    park.status=rd(cc,0x953c);
    park.cx=rd(cc,0x9108);
    park.gx=rd(cc,0x905c);
    record("CX GDSC and branches off",status,(uint64_t(r.offset)<<32)|r.value,park.status);
    return !status;
}

static bool vote(bool on)
{
    if (!on) {
        parents_ready=0;
        if (!voted) return true;
    }
    // Each time waits 250 ms. Nothing is lost by votes that stay, but without them the GPU does not come back.
    for (unsigned n=0;!pong_adsp_take_tcs();)
        if (!on || ++n==20) return failed("FAIL park RPMh slots in use");
    const bool ok=on ? vote_parents() : unvote_parents();
    pong_adsp_drop_tcs();
    if (on && ok) parents_ready=1;
    return ok || failed("FAIL park parent votes",on);
}

static unsigned routes()
{
    const unsigned n=rd(windows[PongGpuSmmu],0x20)&255;
    return n<=PongAdrenoStreamSlots ? n : 0;            // start_smmu() saw no more. If it does not answer as then, power_up() ends soon
}
static void smmu_keep()
{
    const Mapping &m=windows[PongGpuSmmu];
    park.scr0=rd(m,0);
    park.acr=rd(m,0x10);
    for (unsigned i=0,n=routes();i<n;i++) {
        park.smr[i]=rd(m,0x800+4*i);
        park.s2cr[i]=rd(m,0xc00+4*i);
    }
}
// As arm_smmu_device_reset(). Some of the registers may have kept their words and some not, so every route is written, and leads nowhere
// until its bank is ready.
static bool smmu_again()
{
    const Mapping &m=windows[PongGpuSmmu];
    const bool ex=(rd(m,0x20)>>8)&1;
    for (unsigned i=0,n=routes();i<n;i++) {
        wr(m,0xc00+4*i,0x20000);
        wr(m,0x800+4*i,park.smr[i]);
        if (ex) wr(m,0xc00+4*i,0x20000|(park.s2cr[i]&1024));
    }
    wr(m,0x48,rd(m,0x48));                  // the global faults, cleared by writing them back
    wr(m,0x10,park.acr);                    // sACR, which arm_mmu500_reset() sets up too: here the firmware did
    wr(m,0,park.scr0);
    wr(m,bank_offset+0x58,~0u);
    if (failure()) return failed("FAIL resume SMMU");
    context={};
    return clear_gmu_bank(ex) && start_gmu_bank() && PongAdrenoCpTranslate();
}

static bool power_up(bool reload)
{
    if (!vote(true)) return false;
    PongClockResult r={};
    clocks={};
    const auto status=PongAdrenoEnableCxClocks(&clock_ops,&clocks,&r);
    record("CX clocks",status,(uint64_t(r.offset)<<32)|r.value,r.phase);
    if (status || !cx_live()) return failed("FAIL resume CX",status);
    if (!smmu_again()) return false;
    PongAdrenoGmuForget(&gmu,reload);
    if (!start_gmu()) return false;
    ifpc.restarted();
    ifpcCounting=false;                     // The GMU's counter began anew
    return PongAdrenoCpResume(&gmu) && (startCounters() || failed("FAIL resume counters")) && pong_gpu_held_power();
}

// The lock, the gate and the governor stay as park_down() left them until the GPU runs, or for good if it does not: then every client
// hears that the GPU stopped, as after a restart that failed, and the registers are never touched again.
static void park_up()
{
    const uint64_t began=microseconds();
    firstFailure=nullptr;
    park.state=ParkComing;
    bool up=false,off=true;
    for (unsigned tries=0;!up && tries<3;++tries) {
        if (tries) ++park.retries;
        up=power_up(tries);
        if (up) break;
        force_off();
        off=cx_off();
        IOSleep(10);
    }
    if (firstFailure) park.step=firstFailure;
    park.up=uint32_t(microseconds()-began);
    if (up) {
        ++gmuStarts;
        gpuGate.open();
        PongAdrenoCpPassIrq(true);
    } else {
        ++park.failures;
        if (off) (void)vote(false);         // CX needs its votes for as long as it is on
        pong_gpu_held_failed();
    }
    park.state=up ? ParkRuns : ParkLost;
    pong_reset_leave();
    pong_gx_allow();
    native_adreno_release(true);
    if (up && park.sleepy) (void)pong_gpu_ifpc_set(1);
    record("GPU power back",up ? 0 : 1,park.up,park.retries);
}

static bool close_gate()
{
    for (unsigned ms=0;!gpuGate.tryShut(me());++ms) {
        if (ms==200) return failed("FAIL park registers in use");
        IOSleep(1);
    }
    return true;
}
// Everything that can still be taken back. False: it was, and the GPU runs as before.
static bool settle(uint32_t ms)
{
    if (!native_adreno_hold(ms)) return failed("FAIL park GPU busy");
    park.sleepy=ifpc.free();
    const uint32_t spent=PongIfpc::get(ifpc.spent);
    unsigned stage=0;
    bool ok=false;
    if (const char *why=pong_gx_stay()) (void)failed(why);
    else if (stage=1;!pong_reset_enter()) (void)failed("FAIL park governor");
    else if (stage=2;!pong_gpu_held_power() || gmu.hfi.poisoned || gmu.hfi.pending_header) (void)failed("FAIL park GMU health");
    else if (stage=3;PongAdrenoCpPark() && close_gate()) {
        stage=4;
        // No interrupt handler is inside any more, so none is cut off halfway.
        PongAdrenoCpPassIrq(false);
        ok=pong_gpu_held_power() && halt();
    }
    if (ok) return true;
    if (stage==4) {
        wr(windows[PongGpuCore],0x3c45*4,0);
        gpuGate.open();
        PongAdrenoCpPassIrq(true);
    }
    if (stage>=3 && !PongAdrenoCpUnpark()) pong_gpu_held_failed();
    if (stage>=2) pong_reset_leave();
    if (stage>=1) {
        PongIfpc::put(ifpc.spent,spent);    // Nothing was restarted, so GX may sleep as before
        pong_gx_allow();
    }
    native_adreno_release(false);
    if (park.sleepy) (void)pong_gpu_ifpc_set(1);
    return false;
}
static void park_down(uint32_t ms)
{
    const uint64_t began=microseconds();
    firstFailure=nullptr;
    park.state=ParkGoing;
    if (!settle(ms)) {
        ++park.failures;
        park.step=firstFailure;
        park.state=ParkRuns;
        return;
    }
    const uint64_t quiet=microseconds();
    smmu_keep();
    if (!slumber()) {
        ++park.forced;
        force_off();
    }
    const bool off=cx_off();
    if (off) (void)vote(false);             // Otherwise only the votes stay
    if (firstFailure) park.step=firstFailure;
    park.drain=uint32_t(quiet-began);
    park.down=uint32_t(microseconds()-quiet);
    if (off) {
        ++park.runs;
        park.state=ParkOff;
        record("GPU power off",0,park.drain,park.down);
    } else {
        ++park.failures;
        park_up();
    }
}

static void park_thread(void *,wait_result_t)
{
    IOLockLock(parkLock);
    for (;;) {
        if (park.answered==park.asked) {
            const bool timed=park.state==ParkOff && park.limit;
            AbsoluteTime end=0;
            if (timed) clock_interval_to_deadline(park.limit,1000000,&end);
            const int why=timed ? IOLockSleepDeadline(parkLock,&park.asked,end,THREAD_UNINT) : IOLockSleep(parkLock,&park.asked,THREAD_UNINT);
            if (!timed || why!=THREAD_TIMED_OUT || park.answered!=park.asked) continue;
            park.wanted=0;
        }
        const unsigned request=park.asked,wanted=park.wanted;
        const uint32_t budget=park.budget;
        IOLockUnlock(parkLock);
        if (wanted && park.state==ParkRuns) park_down(budget);
        else if (!wanted && park.state==ParkOff) park_up();
        IOLockLock(parkLock);
        park.answered=request;
        IOLockWakeup(parkLock,&park.answered,false);
    }
}
static int park_request(int on,uint32_t ms,uint32_t limit)
{
    if (!__atomic_load_n(&parkLock,__ATOMIC_ACQUIRE)) return on ? 1 : 0;
    IOLockLock(parkLock);
    static bool running;
    if (on && gpuState()==5 && !running) {
        thread_t thread=nullptr;
        running=kernel_thread_start(park_thread,nullptr,&thread)==KERN_SUCCESS;
        if (running) thread_deallocate(thread);
    }
    int result=!on ? 0 : gpuState()!=5 ? 1 : -1;
    if (running && result<=0) {
        park.wanted=on;
        park.budget=ms;
        park.limit=limit;
        const unsigned request=++park.asked;
        IOLockWakeup(parkLock,&park.asked,false);
        // The way down takes at most 2 s after the waiting, and three tries up as long again.
        AbsoluteTime end=0;
        clock_interval_to_deadline(ms+5000,1000000,&end);
        while ((on || ms) && int(park.answered-request)<0)
            if (IOLockSleepDeadline(parkLock,&park.answered,end,THREAD_UNINT)==THREAD_TIMED_OUT) break;
        if (on || ms) result=park.state==(on ? ParkOff : ParkRuns) ? 0 : -1;
    }
    IOLockUnlock(parkLock);
    return result;
}
