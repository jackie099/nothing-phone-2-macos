// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the platform namespace. The held worker owns HFI until
// reset. The sysctl lock protects only the published copy and pin request.
extern "C" {
unsigned pong_heat_gpu_cap(void); // PongHeat.c: the highest level the temperature allows
// Written by the touch thread on every report with a finger down.
__attribute__((used)) uint64_t pong_gpu_touch_at = 0;
__attribute__((used)) unsigned pong_gpu_rule = 45; // kern.pong_gpu_rule: how full the GPU may be in percent (8 ms rule), 0 = 32 ms rule
}
static bool fingerDown()
{
    // 300 ms after the last report: the end of a drag and a flick's first frames.
    uint64_t at=__atomic_load_n(&pong_gpu_touch_at,__ATOMIC_RELAXED),ns=0,now=mach_absolute_time();
    if(!at || now<at)return at!=0;
    absolutetime_to_nanoseconds(now-at,&ns);
    return ns<300000000ull;
}
static IOLock *freqLock;
static PongFreqStatus published;
static int requested=-1;
static unsigned lastIndex=2;
static bool versionOK;
static Mapping dist;
static bool cycleDenied;
static unsigned resetOwner;
static unsigned gmuStarts;      // PongGpuPark.inc counts them, with resetOwner taken
struct PongVoteGuard {
    bool held;
    PongVoteGuard() {
        unsigned idle=0;
        held=__atomic_compare_exchange_n(&resetOwner,&idle,1u,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);
    }
    ~PongVoteGuard() {if(held)__atomic_store_n(&resetOwner,0u,__ATOMIC_RELEASE);}
};
static unsigned gpuState() {return __atomic_load_n(&state,__ATOMIC_ACQUIRE);}

static void publishFreq(PongFreqStatus &r)
{
    r.skipped=gmu.hfi.skipped;
    IOLockLock(freqLock);
    if(!r.active)requested=-1;
    published=r;
    __atomic_store_n(&lastIndex,r.level,__ATOMIC_RELEASE);
    IOLockUnlock(freqLock);
}

static void completed(PongFreqStatus &r,unsigned index)
{
    if(index!=r.level) {
        ++r.transitions;
        if(index>r.level)++r.up;
        else ++r.down;
        r.level=index;
        if(index>r.peak)r.peak=index;
        r.measured=0;
    }
}

static void stopScaling(PongFreqStatus &r,unsigned error,PongGpuStatus result=PongGpuSuccess)
{
    r.active=0;
    r.error=error;
    r.transport=result;
    // The admission probe can only re-request the boot level. For any
    // uncertain live transition order a final boot vote even if the last
    // confirmed index was 2. Never reset CM3 under live WindowServer work.
    if(gpuState()!=5)r.level=0;
    else if(r.level!=2 || error==PongFreqVote) {
        if(live() && !PongAdrenoGmuVotePerfLevel(&gmu,2,1)) {
            completed(r,2);
            r.rollback=1;
        } else {
            r.rollback=2;
            r.level=0; // Cannot claim 285 MHz without a fresh ACK.
        }
    }
    publishFreq(r);
    IOLog("pong-gpuclk: stopped error=%u status=%u rollback=%u level=%u skipped=%u\n",
          r.error,r.transport,r.rollback,r.level,r.skipped);
}

// Optional telemetry uses the board's fault-contained scalar accessors.
// Return the access status. Never report a stale word after a denied read.
static int readCounter(const Mapping &m,size_t offset,uint32_t &value)
{
    if(!m.cpu || (offset&3) || offset+4>m.bytes)return EINVAL;
    if(away(m,offset))return EBUSY;
    return pong_gpu_ld32(m.cpu+offset,&value);
}

static constexpr unsigned selectors=0x19171320; // XOCLK0 busy, XOCLK1..3 BCL
static bool startCounters()
{
    const auto &gm=windows[PongGpuGmu];
    // Nothing gen7_start and gen7_gmu_register_config. Only count events.
    // No change to AOSS ACD or the TZ-dependent BCL feature state.
    return !pong_gpu_st32(gm.cpu+gmOffset(0x23b0e),0xff000000) &&
           !pong_gpu_st32(gm.cpu+gmOffset(0x1f841),selectors) &&
           !pong_gpu_st32(gm.cpu+gmOffset(0x1f840),1);
}
static bool setupCounters()
{
    // Stock Cape GICD. Observe pending bits only. No IRQ enable or clear.
    return map(dist,0x17100000,0x1000) && gpuState()==5 && live() && !healthy(nullptr) && startCounters();
}

static bool sample(PongSample &s,PongFreqStatus &r)
{
    auto bad=[&](const char *check,unsigned value) {
        r.lastSampleCheck=check;
        r.lastSampleValue=value;
        return false;
    };
    // Everything here but the CP's cycle counter is in the GMU's part. The governor must not wake GX every 8 ms.
    if(!live())return bad("live",0);
    if(int rc=healthy(nullptr))return bad("healthy",rc);
    const auto &gm=windows[PongGpuGmu];
    const auto &core=windows[PongGpuCore];
    uint32_t v,cpu,limit;
    if(int rc=readCounter(gm,gmOffset(0x1f841),v))return bad("selectors.read",rc);
    if(v!=selectors)return bad("selectors",v);
    if(int rc=readCounter(gm,gmOffset(0x1f840),v))return bad("enable.read",rc);
    if(!(v&1))return bad("enable",v);
    if(int rc=readCounter(gm,gmOffset(0x23b0e),v))return bad("busy_mask.read",rc);
    if(v!=0xff000000)return bad("busy_mask",v);
    if(int rc=readCounter(gm,gmOffset(GEN7_GMU_GMU2HOST_INTR_INFO),v))return bad("gmu2host.read",rc);
    if(v&((1u<<23)|(1u<<15)))return bad("gmu2host",v);
    const bool was=sleeps();
    if(int rc=readCounter(gm,gmOffset(0x23b05),v))return bad("ao.read",rc);
    if(ifpc.aoFault(v,was))return bad("ao",v);
    // SPI 19/30/31 (CPU LMh/DCVSH), SPI 286 (GPU frequency limiter).
    if(int rc=readCounter(dist,0x204,cpu))return bad("cpu_irq.read",rc);
    if(int rc=readCounter(dist,0x224,limit))return bad("gpu_irq.read",rc);
    s.signals=((cpu&0xc0080000u)?8u:0u)|((limit&(1u<<30))?16u:0u);
    for(unsigned i=0;i<3;i++)
        if(int rc=readCounter(gm,gmOffset(0x1f846+2*i),s.limit[i]))
            return bad(i==0?"limit0.read":i==1?"limit1.read":"limit2.read",rc);
    // As in fdperf, CP_ALWAYS_COUNT cycles per microsecond. Observe CP0
    // only while it has selector 0. Never reprogram a client's counter.
    // It is in GX and lost with it: only while GX is held anyway. The governor does without.
    if(int rc=readCounter(gm,gmOffset(0x1f844),s.busy))return bad("busy.read",rc);
    if(!cycleDenied && ifpc.held()) {
        if(readCounter(core,0x8d0*4,v))cycleDenied=true;
        else if(!v) {
            s.cyclesValid=!readCounter(core,0x300*4,s.cycles);
            cycleDenied=!s.cyclesValid;
        }
        ifpc.leave(IfpcHold);
    }
    s.us=microseconds();
    return true;
}

// After four windows at the lowest clock without new work and with next to nothing to do, the next look waits until the GPU gets work or a finger lands.
// 100 ms at most: for the health checks in sample(), and far below the second that the counters last.
constexpr unsigned kStillWindows=4,kStillMs=100;
static void scale()
{
    PongFreqStatus r={};
    r.peak=r.level=2;
    r.pin=-1;
    auto lock=IOLockAlloc();
    if(!lock) {record("DCVS disabled, lock",1);return;}
    published=r;
    __atomic_store_n(&freqLock,lock,__ATOMIC_RELEASE);
    if(!versionOK || gmu.hfi.skipped || !PongAdrenoScaleReady(&inputs,&power))
        return stopScaling(r,PongFreqTable);
    PongGovernor governor={};
    {
        PongVoteGuard guard;
        if(!guard.held || !setupCounters())return stopScaling(r,PongFreqSetup);
    }
    unsigned failures=0,skip=0,still=0,seen=0,starts=gmuStarts;
    dbgGpu.ring=[] {pong_quiet_ring(PongQuietGpu);};
    for(;;) {
        if(r.active || failures) {
            // Waiting out the whole period would start every drag with four slow frames.
            const bool was=fingerDown();
            const unsigned period=!failures && __atomic_load_n(&pong_gpu_rule,__ATOMIC_RELAXED)?8:32;
            for(unsigned slept=0;slept<period;slept+=8) {
                IOSleep(8);
                if(!was && !failures && fingerDown())break;
            }
            if(still>=kStillWindows && !fingerDown())pong_quiet_nap(PongQuietGpu,seen,kStillMs);
        }
        // Whatever comes after this ends the next nap. What came before it may only just have begun: count the windows from here again.
        if(const unsigned now=pong_quiet_seen(PongQuietGpu);now!=seen) {seen=now;still=0;}
        PongVoteGuard guard;
        if(!guard.held) {IOSleep(2);continue;}
        if(gpuState()!=5 || cancelled())return stopScaling(r,PongFreqStopped);
        if(starts!=gmuStarts) {
            // A GMU that was off runs the boot level again, and its counters began anew. As at the first start, from the probe on.
            starts=gmuStarts;
            governor=PongGovernor{};
            completed(r,2);
            r.active=0;
            failures=skip=still=0;
        }
        // A page fault of an app is no reason to stop: it is terminated and the GPU goes on (pong_clear_user_fault). A fatal one leaves state 5.
        if(r.active && dbgGpu.claim()){
            unsigned level=r.level;
            int rc=dbgMillis()>=dbgGpu.until ? ETIMEDOUT :
                exchangeDbg(dbgGpu.in,dbgGpu.n,dbgGpu.out,dbgGpu.used,level);
            if(!rc && level!=r.level){
                completed(r,level);
                governor.slow=0;
                governor.prev.cyclesValid=false;
                publishFreq(r);
            }
            dbgGpu.finish(rc);
            if(rc && (gmu.hfi.pending_header || gmu.hfi.poisoned || rc==EIO))
                return stopScaling(r,PongFreqVote,PongGpuIo);
            continue;
        }
        ifpc.look();
        if(skip) {--skip;continue;}
        PongSample current={};
        unsigned to=0;
        if(sample(current,r)) {
            if(!r.active) {
                if(cancelled() || gpuState()!=5)return stopScaling(r,PongFreqStopped);
                const auto probe=PongAdrenoGmuVotePerfLevel(&gmu,2,0);
                if(probe)return stopScaling(r,PongFreqProbe,probe);
                governor.prev=current;
                failures=0;
                r.active=1;
                publishFreq(r);
                record("DCVS ready, HFI 1..13",0,220,900);
                continue;
            }
            IOLockLock(lock);
            r.pin=requested;
            IOLockUnlock(lock);
            governor.fast=__atomic_load_n(&pong_gpu_rule,__ATOMIC_RELAXED);
            to=governor.next(current,r);
            if(const unsigned cap=pong_heat_gpu_cap();to>cap)to=cap;
        }
        if(!to) {
            if(++r.sampleErrors==1)
                IOLog("pong-gpuclk: sample check=%s value=0x%llx level=%u\n",
                      r.lastSampleCheck,(unsigned long long)r.lastSampleValue,r.level);
            // Look again after 64 ms, then every 96 ms. The eighth comes 672 ms
            // after the last good one, within the 1 s that the counters last.
            if(++failures>=8)return stopScaling(r,PongFreqSample);
            skip=failures==1?1:2;
            still=0;
            publishFreq(r);
            continue;
        }
        failures=0;
        if(to!=r.level) {
            if(gpuState()!=5 || cancelled())return stopScaling(r,PongFreqStopped);
            const auto status=PongAdrenoGmuVotePerfLevel(&gmu,to,0);
            if(status)return stopScaling(r,PongFreqVote,status);
            completed(r,to);
            governor.slow=0;
            // The next rate interval straddles this transition.
            governor.prev.cyclesValid=false;
        }
        still=r.level==1 && r.busy<=2 && r.pin<=0?still+1:0;
        publishFreq(r);
    }
}
