/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_GPU_IFPC_H
#define PONG_GPU_IFPC_H
#include <stdint.h>

/* Who may touch the registers of the GPU's core (GX), and when GX may sleep.
 * With IFPC the GMU's firmware turns GX off by itself some 300 us after the last work and on again for the next. A register of GX must
 * not be touched while it is off: at best the bus answers with junk, at worst it never answers. The GMU keeps GX up for the CPU in
 * three ways, and each has its place here:
 *   OOB_GPU      a request that the GMU answers. For threads: they can wait. Held for good while mode is IfpcHeld, as before IFPC.
 *   KEEPALIVE    a bit that stops the GMU from turning GX off. For the interrupt handler: GX was up when it raised the interrupt.
 *   the fence    a write to CP_RB_WPTR that comes too late is dropped, wakes GX and is flagged. For the doorbell: written again until taken.
 * Order and values as in Qualcomm's KGSL (gen7) and Linux (a6xx_gmu.c). No code of theirs. No hardware or kernel calls here: the
 * board passes them in (PongGpuIfpc.inc), and tests/gpu/sleep runs the same file against a model that turns GX off at any moment. */

enum {
    /* Dword offsets, all in the GMU's CX part: readable and writable while GX is off (gen7_reg.h). */
    IfpcOobSet=0x1f994,         /* HOST2GMU_INTR_SET. OOB_GPU: 30 asks, 31 gives back */
    IfpcOobClear=0x1f991,       /* GMU2HOST_INTR_CLR */
    IfpcOobInfo=0x1f992,        /* GMU2HOST_INTR_INFO, 31: the answer */
    IfpcKeepalive=0x1f8c3,      /* GMU_PWR_COL_KEEPALIVE */
    IfpcGxStatus=0x1f8d0,       /* GFX_PWR_CLK_STATUS, 0: power off, 1: clock off */
    IfpcPowerState=0x1f8ec,     /* GMU_RPMH_POWER_STATE, 0 active, 3 IFPC, 15 slumber */
    IfpcCounterSelect1=0x1f842, /* POWER_COUNTER_SELECT_1, low byte: XOCLK_4 */
    IfpcCounterLow=0x1f84c,     /* XOCLK_4_L, _H */
    IfpcAoClear=0x23b04,        /* AO_HOST_INTERRUPT_CLR */
    IfpcAoStatus=0x23b05,
    IfpcFence=0x23b10,          /* AO_AHB_FENCE_CTRL, 0: open */
    IfpcFenceStatus=0x23b13,    /* AHB_FENCE_STATUS, 0: a write to CP_RB_WPTR was dropped */
    IfpcFenceClear=0x23b14,     /* AHB_FENCE_STATUS_CLR */
    IfpcCountable=4,            /* what XOCLK_4 counts then: collapses */
    IfpcFenceError=1u<<3,       /* AO interrupt: a write was dropped. KGSL and Linux only note it */
};
enum IfpcMode : uint32_t { IfpcHeld, IfpcFree };
enum IfpcRight : unsigned { IfpcNone, IfpcHold, IfpcOob, IfpcIrq };
enum IfpcWho : unsigned { IfpcThread, IfpcSpinning, IfpcHandler };  /* may wait; may not; the GPU's interrupt handler */

struct PongIfpcOps {
    void *cookie;
    int (*read)(void *,uint32_t reg,uint32_t *value);   /* CX registers only. Nonzero: refused, nothing was read */
    int (*write)(void *,uint32_t reg,uint32_t value);
    int (*doorbell)(void *,uint32_t value);             /* one plain store to CP_RB_WPTR, whatever GX does */
    void (*barrier)(void *);
    uint64_t (*now_us)(void *);
    void (*delay_us)(void *,unsigned);
    void (*sleep_ms)(void *,unsigned);
    void (*lock)(void *);                               /* a sleeping lock of our own, always the last one taken */
    void (*unlock)(void *);
};

struct PongIfpc {
    static constexpr unsigned WaitUs=100000,            /* for an answer: KGSL gives it 100 ms too */
        IrqUs=100,Rings=200,RingUs=10,                  /* KGSL's bounds in the handler and at the doorbell */
        RestUs=50,                                      /* from giving back to asking again: the GMU must not see both at once */
        DrainMs=1000;
    PongIfpcOps io{};
    uint32_t mode=IfpcHeld;
    uint32_t users=0;                                   /* accesses under way that rely on the permanent hold */
    uint32_t refs=0;                                    /* under the lock: owners of the present OOB */
    uint32_t irq=IfpcNone;                              /* what the interrupt handler relies on. It runs on one core */
    uint32_t dead=0,switching=0,barred=0;
    uint32_t slept=0,spent=0;                           /* GX was let sleep since the start; and then the GPU was restarted */
    uint64_t released=0;                                /* under the lock */
    const char *error=nullptr;                          /* why dead */
    /* For kern.pong_gpu_ifpc_stats */
    uint32_t oobs=0,longest=0,refused=0,refusedReg=0,lastReg=0;
    uint32_t bells=0,dropped=0,retries=0,forced=0,blocked=0,blockedRow=0,fenceErrors=0,fenceStatus=0;
    uint64_t waited=0,seen=0,off=0,lookedAt=0;

    template<class T> static T get(const T &v) {return __atomic_load_n(&v,__ATOMIC_SEQ_CST);}
    template<class T> static void put(T &v,T n) {__atomic_store_n(&v,n,__ATOMIC_SEQ_CST);}
    template<class T> static void add(T &v,T n=1) {__atomic_fetch_add(&v,n,__ATOMIC_RELAXED);}
    bool free() const {return get(mode)==IfpcFree;}

    /* The first failure stays: GX and the GMU no longer agree with us, and nothing of GX is touched again before the next boot. */
    bool lost(const char *why)
    {
        const char *none=nullptr;
        __atomic_compare_exchange_n(&error,&none,why,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
        put(dead,1u);
        return false;
    }
    bool read(uint32_t reg,uint32_t *v) {return !io.read(io.cookie,reg,v) || lost("a register of the GMU was refused");}
    bool write(uint32_t reg,uint32_t v) {return !io.write(io.cookie,reg,v) || lost("a register of the GMU was refused");}
    /* Up and open. The answer to OOB_GPU promises both, and so does the open fence to the handler: look, don't assume. */
    bool awake(bool *up)
    {
        uint32_t gx=0,fence=0;
        if(!read(IfpcFence,&fence) || !read(IfpcGxStatus,&gx))return false;
        *up=!fence && !(gx&3);
        return true;
    }

    /* Ask for GX and wait for the answer. Lock held. */
    bool wake()
    {
        uint32_t v=0;
        const uint64_t began=io.now_us(io.cookie);
        while(released && io.now_us(io.cookie)-released<RestUs)io.delay_us(io.cookie,2);
        if(!write(IfpcOobClear,1u<<31))return false;
        io.barrier(io.cookie);
        if(!read(IfpcOobInfo,&v))return false;
        if(v>>31)return lost("an old answer to OOB_GPU stays");
        if(!write(IfpcOobSet,1u<<30))return false;
        io.barrier(io.cookie);
        for(uint64_t us=0;;us=io.now_us(io.cookie)-began) {
            if(!read(IfpcOobInfo,&v))return false;
            if(v>>31)break;
            if(us>=WaitUs) {
                (void)write(IfpcOobSet,1u<<31);         // Withdraw it
                return lost("no answer to OOB_GPU");
            }
            // Awake GX answers in a few us and sleeping GX in some hundred. Past that, let others run
            if(us<1000)io.delay_us(io.cookie,2);
            else io.sleep_ms(io.cookie,1);
        }
        if(!write(IfpcOobClear,1u<<31))return false;
        io.barrier(io.cookie);
        for(unsigned n=0;;++n) {
            bool up=false;
            if(!awake(&up))return false;
            if(up)break;
            if(n==500) {
                (void)write(IfpcOobSet,1u<<31);
                return lost("GX is off after the answer to OOB_GPU");
            }
            io.delay_us(io.cookie,2);
        }
        const uint32_t us=uint32_t(io.now_us(io.cookie)-began);
        add(oobs);
        add(waited,uint64_t(us));
        if(us>get(longest))put(longest,us);
        return true;
    }
    /* One more owner of the OOB. The first one asks, unless the OOB is ours for good again since the caller looked at the mode: asked
     * for twice, the GMU need not answer. */
    bool hold()
    {
        io.lock(io.cookie);
        const bool ok=!get(dead) && (refs || !free() || wake());
        if(ok)++refs;
        io.unlock(io.cookie);
        return ok;
    }
    /* The last one gives it back, and GX may go off from then on. */
    void drop()
    {
        io.lock(io.cookie);
        if(refs && !--refs && free()) {
            io.barrier(io.cookie);                      // Everything before this reached GX
            (void)write(IfpcOobSet,1u<<31);
            released=io.now_us(io.cookie);
        }
        io.unlock(io.cookie);
    }

    /* Counts the caller among those who rely on the permanent hold, for sleep() to wait for. False: there is none now. */
    bool held()
    {
        __atomic_fetch_add(&users,1u,__ATOMIC_SEQ_CST);
        if(!free())return true;
        __atomic_fetch_sub(&users,1u,__ATOMIC_SEQ_CST);
        return false;
    }
    /* A right to touch GX, until leave(). The handler got its own in enterIrq(). */
    unsigned enter(IfpcWho who,uint32_t reg)
    {
        if(who==IfpcHandler && get(irq)!=IfpcNone)return IfpcIrq;
        if(held())return IfpcHold;
        if(who!=IfpcThread || !hold()) {
            add(refused);
            put(refusedReg,reg);
            return IfpcNone;
        }
        put(lastReg,reg);
        return IfpcOob;
    }
    void leave(unsigned right)
    {
        if(right==IfpcHold)__atomic_fetch_sub(&users,1u,__ATOMIC_SEQ_CST);
        else if(right==IfpcOob)drop();
    }
    /* The interrupt handler. False: the fence stays closed, so GX is going down or off. Nothing of it may be read then, and the
     * handler has to be called again under an OOB, which takes a thread. */
    bool enterIrq()
    {
        if(held()) {
            put(irq,uint32_t(IfpcHold));
            put(blockedRow,0u);
            return true;
        }
        if(write(IfpcKeepalive,1)) {
            io.barrier(io.cookie);
            for(unsigned n=0;n<=IrqUs;++n) {
                bool up=false;
                if(!awake(&up))break;
                if(up) {
                    put(irq,uint32_t(IfpcIrq));
                    put(blockedRow,0u);
                    return true;
                }
                io.delay_us(io.cookie,1);
            }
            (void)write(IfpcKeepalive,0);
        }
        add(blocked);
        add(blockedRow);
        return false;
    }
    void leaveIrq()
    {
        const uint32_t was=get(irq);
        put(irq,uint32_t(IfpcNone));
        if(was==IfpcHold)__atomic_fetch_sub(&users,1u,__ATOMIC_SEQ_CST);
        else if(was==IfpcIrq) {
            io.barrier(io.cookie);
            (void)write(IfpcKeepalive,0);
        }
    }

    /* CP_RB_WPTR while GX may sleep. Costs one barrier and one read when GX is up. A write that comes while GX goes down or is off is
     * dropped, flagged and wakes it: give it again. If that does not help, ask for GX the long way. False: the CP did not get it.
     * KGSL does not clear the flag in between, others found it to stay: clearing it is right either way. */
    bool ring(uint32_t value)
    {
        uint32_t status=0;
        if(get(dead))return false;
        add(bells);
        for(unsigned n=0;n<=Rings;++n) {
            if(n) {
                put(fenceStatus,status);
                io.delay_us(io.cookie,RingUs);
                if(!write(IfpcFenceClear,7))return false;
            }
            if(io.doorbell(io.cookie,value))return lost("the write pointer was refused");
            io.barrier(io.cookie);
            if(!read(IfpcFenceStatus,&status))return false;
            if(!(status&1)) {
                if(n) {add(dropped);add(retries,n);}
                return true;
            }
        }
        add(dropped);
        add(retries,Rings);
        add(forced);
        if(!hold())return false;
        const bool ok=write(IfpcFenceClear,7) && !io.doorbell(io.cookie,value);
        io.barrier(io.cookie);
        const bool taken=ok && read(IfpcFenceStatus,&status) && !(status&1);
        drop();
        return taken || lost("the write pointer is dropped although GX is up");
    }

    bool claim()
    {
        for(unsigned ms=0;__atomic_exchange_n(&switching,1u,__ATOMIC_SEQ_CST);++ms) {
            if(ms==2*DrainMs)return false;
            io.sleep_ms(io.cookie,1);
        }
        return true;
    }
    /* Let GX sleep, on a live GPU. Everyone who still relies on the permanent hold is waited for. NULL: done. */
    const char *sleep()
    {
        if(!claim())return "another switch does not end";
        const char *why=nullptr;
        if(get(dead))why=get(error);
        else if(get(barred))why="the GPU is being restarted";
        // The restart resets the GPU's core and leaves the GMU's firmware running. If GX slept before it, GX goes off once more
        // and never comes back (seen each time; without a nap before the restart it does). KGSL and Linux restart the GMU as well.
        else if(get(spent))why="GX slept before a restart of the GPU: only after the next start";
        else if(!free()) {
            (void)write(IfpcFenceClear,7);              // Nothing is left from before
            noteFence(true);
            io.lock(io.cookie);
            ++refs;                                     // The permanent hold, now an owner like the others
            put(mode,uint32_t(IfpcFree));
            put(slept,1u);
            io.unlock(io.cookie);
            for(unsigned ms=0;get(users);++ms) {
                if(ms==DrainMs) {
                    put(mode,uint32_t(IfpcHeld));
                    why="an access to GX does not end";
                    break;
                }
                io.sleep_ms(io.cookie,1);
            }
            drop();                                     // In IfpcHeld it only counts
            if(!why)why=get(error);
        }
        put(switching,0u);
        return why;
    }
    /* Keep GX up from here on, with `bar` until allow(). NULL: done. */
    const char *stay(bool bar=false)
    {
        if(!claim())return "another switch does not end";
        const char *why=get(error);
        if(!why && free()) {
            if(hold()) {
                noteFence(true);                        // No write is dropped any more, and who sees IfpcHeld takes the flag for a fault
                put(mode,uint32_t(IfpcHeld));
                drop();                                 // Only counts: the OOB stays
            } else why=get(error);
        }
        if(!why && bar) {add(barred);put(spent,get(slept));}
        put(switching,0u);
        return why;
    }
    void allow() {__atomic_fetch_sub(&barred,1u,__ATOMIC_SEQ_CST);}

    /* The GMU was off and started again, and GX is held for good as at the first start. No one else is inside then, but for those who only
     * wait to be let in: they stay counted. */
    void restarted()
    {
        refs=0;
        released=lookedAt=0;
        put(slept,0u);
        put(spent,0u);
        put(mode,uint32_t(IfpcHeld));
    }

    /* AO_HOST_INTERRUPT_STATUS as a fault: watchdog, bus error, and a dropped write unless GX may sleep, for the doorbell's are expected
     * then. `was`: free() from before the word was read. */
    uint32_t aoFault(uint32_t ao,bool was)
    {
        if(!(ao&IfpcFenceError) || (!was && !free()))return ao&0x29u;
        noteFence(false);
        return ao&0x21u;
    }
    void noteFence(bool look)
    {
        uint32_t v=0;
        if(look && (!read(IfpcAoStatus,&v) || !(v&IfpcFenceError)))return;
        (void)write(IfpcAoClear,IfpcFenceError);
        io.barrier(io.cookie);
        add(fenceErrors);
    }
    /* Now and then from the governor: whether GX is off just then. Reads CX only. */
    void look()
    {
        uint32_t v=0;
        if(!free() || get(dead)) {lookedAt=0;return;}
        const uint64_t now=io.now_us(io.cookie),since=now-lookedAt;
        if(!read(IfpcGxStatus,&v))return;
        if(lookedAt && since<1000000) {
            add(seen,since);
            if(v&3)add(off,since);
        }
        lookedAt=now;
    }
};
#endif
