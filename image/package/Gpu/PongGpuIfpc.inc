/* SPDX-License-Identifier: BSD-2-Clause-Patent */
// Included inside the platform namespace. PongGpuIfpc.h on this board: its callbacks, kern.pong_gpu_ifpc and its numbers.
#include "PongGpuIfpc.h"

static PongIfpc ifpc;                       // Starts as IfpcHeld: OOB_GPU held for good, as before there was IFPC
static IOLock *ifpcLock;
static const char *ifpcRefusal="-";         // why the last switch was refused
static uint32_t ifpcBase;                   // the GMU's collapse counter when it was first selected
static bool ifpcCounting;
static int64_t ifpcClock[2];                // the CP's clock minus the GMU's, at the last switch on and off

static bool sleeps() {return ifpc.free();}
// The GMU's part is powered in state 5, but for the time that the gate is shut. So no look at its clocks each time: the doorbell comes
// through here.
static constexpr PongIfpcOps ifpcOps={nullptr,
    [](void *,uint32_t reg,uint32_t *v) {*v=rd(windows[PongGpuGmu],gmOffset(reg));return bad()?1:0;},
    [](void *,uint32_t reg,uint32_t v) {wr(windows[PongGpuGmu],gmOffset(reg),v);return bad()?1:0;},
    [](void *,uint32_t v) {wr(windows[PongGpuCore],0x807*4,v);return bad()?1:0;},
    [](void *) {(void)barrier(nullptr);},
    [](void *) {return microseconds();},
    [](void *,unsigned us) {IODelay(us);},
    [](void *,unsigned ms) {IOSleep(ms);},
    [](void *) {IOLockLock(ifpcLock);},
    [](void *) {IOLockUnlock(ifpcLock);}};

// Only a thread that may sleep can wait for the GMU. In an interrupt only the GPU's own handler touches GX, and it asked in enterIrq().
static IfpcWho ifpcCaller()
{
    if(ml_at_interrupt_context())return IfpcHandler;
    return get_preemption_level() || !ml_get_interrupts_enabled()?IfpcSpinning:IfpcThread;
}
// A right to touch the GPU's registers, until leaveGpu(): to all of them, or with `core` false only to those outside GX. IfpcNone: refused.
constexpr unsigned PoweredRight=IfpcIrq+1;
static unsigned enterGpu(bool core,uint32_t reg)
{
    if(!gpuGate.enter(me(),0x03d00000ull+uint64_t(reg)*4))return IfpcNone;
    if(!core)return PoweredRight;
    const unsigned right=ifpc.enter(ifpcCaller(),reg);
    if(!right)gpuGate.leave(me());
    return right;
}
static void leaveGpu(unsigned right)
{
    if(!right)return;
    if(right!=PoweredRight)ifpc.leave(right);
    gpuGate.leave(me());
}
// For one register, or a few in a row. Who needs more holds GX around all of them (pong_gx_enter), or every one of them asks the GMU.
struct GxRight {
    const unsigned right;
    GxRight(bool core,uint32_t reg):right(enterGpu(core,reg)) {}
    ~GxRight() {leaveGpu(right);}
    GxRight(const GxRight &)=delete;
    GxRight &operator=(const GxRight &)=delete;
};
// Health of what is supposed to be on: GX too, or only the GMU's part while GX may sleep. Never wakes GX.
static bool live()
{
    if(!ifpc.held())return cx_live();
    const bool up=gx_live();
    ifpc.leave(IfpcHold);
    return up;
}

extern "C" {
unsigned pong_gx_enter(uint32_t reg) {return enterGpu(true,reg);}
unsigned pong_cx_enter(uint32_t reg) {return enterGpu(false,reg);}
void pong_gx_leave(unsigned right) {leaveGpu(right);}
bool pong_gx_may_sleep(void) {return ifpc.free();}
// GX held over many calls, from any thread that may wait. Not a right of pong_gx_enter(): nobody waits for it to end when GX may sleep again.
bool pong_gx_keep(void) {return ifpc.hold();}
void pong_gx_drop(void) {ifpc.drop();}
uint32_t pong_gx_waits(void) {return __atomic_load_n(&gx_waits,__ATOMIC_RELAXED);}     // looks in gx_live() that found the clock between two speeds
bool pong_gx_irq_enter(void) {return ifpc.enterIrq();}
void pong_gx_irq_leave(void) {ifpc.leaveIrq();}
unsigned pong_gx_irq_blocked(void) {return PongIfpc::get(ifpc.blockedRow);}
// For a restart of the GPU: GX stays up, and nobody lets it sleep before pong_gx_allow()
const char *pong_gx_stay(void) {return ifpc.stay(true);}
void pong_gx_allow(void) {ifpc.allow();}
}

// What the CP's always-on counter is ahead of the GMU's, in ticks of 19.2 MHz. GX is up. KGSL and Linux take the two for the same clock.
static int64_t ifpcClockGap()
{
    const Mapping &gm=windows[PongGpuGmu],&core=windows[PongGpuCore];
    auto wide=[](const Mapping &m,size_t low) {
        uint32_t hi=rd(m,low+4),lo=rd(m,low),again=rd(m,low+4);
        if(again!=hi) {hi=again;lo=rd(m,low);}
        return uint64_t(hi)<<32|lo;
    };
    const uint64_t gmu1=wide(gm,gmOffset(0x1f888)),cp=wide(core,0x980*4),gmu2=wide(gm,gmOffset(0x1f888));
    return int64_t(cp)-int64_t(gmu1+(gmu2-gmu1)/2);
}
extern "C" const char *pong_cp_may_sleep(void);     // PongAdrenoCp.cpp
extern "C" volatile uint64_t native_adreno_fence_wake[8];   // [6]: waiters whose interrupt never came, woken by the 500 ms check
extern "C" int pong_gpu_ifpc(void) {return ifpc.free();}
extern "C" int pong_gpu_ifpc_set(int on)
{
    if(on!=0 && on!=1)return EINVAL;
    const char *why=nullptr;
    const GxRight powered(false,IfpcOobSet);
    if(!powered.right)why="the GPU is parked";
    else if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)!=5)why="the GPU does not run";
    else if(!on)why=ifpc.stay();
    else if(PongIfpc::get(ifpc.dead))why=PongIfpc::get(ifpc.error);
    else if(gmu.ifpc!=2)why="the GMU was not told of IFPC at its start";
    else if(!ifpc.free() && !(why=pong_cp_may_sleep())) {
        if(GxRight up(true,0x980);up.right && gx_live()) {
            // XOCLK_4 counts how often the GMU turns GX off. The other bytes choose XOCLK_5 and on
            uint32_t v=0;
            if(!ifpc.read(IfpcCounterSelect1,&v) || !ifpc.write(IfpcCounterSelect1,(v&~255u)|IfpcCountable))why="no counter";
            else if(!ifpcCounting) {ifpcCounting=true;(void)ifpc.read(IfpcCounterLow,&ifpcBase);}
            ifpcClock[0]=ifpcClockGap();
        } else why="GX is not up";
        if(!why)why=ifpc.sleep();
    }
    if(!why && !on)
        if(GxRight up(true,0x980);up.right && gx_live())ifpcClock[1]=ifpcClockGap();
    IOLog("pong-gpu-ifpc: %s %s\n",on?"on":"off",why?why:"done");
    if(why)ifpcRefusal=why;
    return !why?0:PongIfpc::get(ifpc.dead)?EIO:EBUSY;
}
// Reads the GMU's part only: looking does not wake GX.
extern "C" int pong_gpu_ifpc_text(char *text,size_t size)
{
    if(!ifpcLock)return -1;
    auto n=[](const uint32_t &v) {return PongIfpc::get(v);};
    uint32_t gx=~0u,power=~0u,count=0;
    if(const GxRight powered(false,IfpcGxStatus);powered.right && !failure()) {
        (void)ifpc.read(IfpcGxStatus,&gx);
        (void)ifpc.read(IfpcPowerState,&power);
        if(ifpcCounting)(void)ifpc.read(IfpcCounterLow,&count);
    }
    const uint64_t seen=PongIfpc::get(ifpc.seen),off=PongIfpc::get(ifpc.off),waited=PongIfpc::get(ifpc.waited);
    const char *error=PongIfpc::get(ifpc.error);
    return snprintf(text,size,
        "on=%u told=%u collapses=%u off=%llums/%llums(%llu%%) now gx=%x rpmh=%x | oob n=%u avg=%lluus max=%uus last=%x | "
        "bell n=%u dropped=%u tries=%u forced=%u st=%x | irq blocked=%u late=%llu | refused=%u reg=%x fence_err=%u | "
        "clock on=%lld off=%lld | %s, last refusal: %s",
        unsigned(ifpc.free()),gmu.ifpc,ifpcCounting?count-ifpcBase:0u,
        (unsigned long long)(off/1000),(unsigned long long)(seen/1000),(unsigned long long)(seen?off*100/seen:0),gx,power,
        n(ifpc.oobs),(unsigned long long)(n(ifpc.oobs)?waited/n(ifpc.oobs):0),n(ifpc.longest),n(ifpc.lastReg),
        n(ifpc.bells),n(ifpc.dropped),n(ifpc.retries),n(ifpc.forced),n(ifpc.fenceStatus),n(ifpc.blocked),
        (unsigned long long)native_adreno_fence_wake[6],n(ifpc.refused),n(ifpc.refusedReg),n(ifpc.fenceErrors),(long long)ifpcClock[0],(long long)ifpcClock[1],
        error?error:"ok",ifpcRefusal);
}
