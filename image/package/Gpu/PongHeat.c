/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * The temperature limit for CPU, GPU and memory clock (kern.pong_heat). On from boot, because nothing else in this system slows
 * a hot phone before the hardware does it the hard way: Android has thermal-engine for that.
 *
 * It only reads: the sensor words that PongTemps.c reads, every 0.1 to 2 s. It never sets a clock. PongCpuFreq.c, PongMemVote.c
 * and PongGpuFreq.inc ask here for the highest row they may use, and so it can only ever lower one. The thread starts with the
 * first of these questions. Clocks that nobody controls (kern.pong_cpufreq=0) are not limited.
 *
 * It fails closed: a group without a reading counts as 95 C after four readings, about half the clock. If the readings themselves
 * stop, because the thread is stuck or never started, everybody gets that row after 10 s, whatever was allowed before. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <sys/malloc.h>
#include <kern/clock.h>
#include <kern/kalloc.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include "PongAdrenoPower.h"
#include "PongHeat.h"
#include "PongHeatPolicy.h"

extern void pong_temps_read(struct pong_tsens_now now[PongTsensControllers]);

enum { StaleMs=10000,AskedMs=3000,GpuTop=PongAdrenoPowerLevelCount };
static LCK_GRP_DECLARE(heat_group,"pong heat");
static LCK_MTX_DECLARE(heat_lock,&heat_group);      // Everything in heat but the words that pong_heat_cap() uses
static struct {
    const uint32_t *clock[PongHeatGroups];          // Set once, by the group's own customer
    unsigned top[PongHeatGroups],cap[PongHeatGroups];
    uint64_t at,asked[PongHeatGroups];              // mach time of the last reading, and of each customer's last question
    uint32_t started,kick;
    thread_t thread;
    struct pong_heat_state state[PongHeatGroups];
    struct pong_heat_seen seen;
    struct pong_heat_now now;
    int64_t skin;                                   // Millionths of a degree
    uint64_t skin_at;                               // mach continuous time: the case also cools while the phone sleeps
    uint64_t asked_for;                             // AskedMs in mach time
    unsigned deepest[PongHeatGroups],wait;
    uint64_t limited[PongHeatGroups],failed[PongHeatGroups],reads,stopped;
    const char *error;
} heat={.error="none"};
static unsigned heat_on=1,skin_start=65,test_add;

static uint64_t heat_ms(uint64_t mach) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach,&ns);
    return ns/NSEC_PER_MSEC;
}
// One reading, one step for every group. Returns the time to the next one in ms, 0 while it is off.
static unsigned heat_step(void) {
    struct pong_tsens_now now[PongTsensControllers];
    const uint64_t at=mach_absolute_time(),wall=mach_continuous_time();
    const uint64_t ms=heat_ms(at-__atomic_load_n(&heat.at,__ATOMIC_RELAXED));
    bool limited=false;
    if(!heat_on)return 0;
    pong_temps_read(now);
    heat.reads++;
    heat.now.ms=heat_ms(at);
    pong_heat_sort(&heat.seen,now,(int)test_add*10,&heat.now);
    if((now[0].valid&1) && (now[1].valid&1)) {
        const int soc=(now[0].tenths[0]+now[1].tenths[0])/2;
        if(!heat.skin_at)heat.skin=(int64_t)(soc<500?soc:500)*100000;  // Just started: not warm through yet
        else pong_heat_skin(&heat.skin,soc,heat_ms(wall-heat.skin_at));
        heat.skin_at=wall;
    }
    heat.now.skin=(int)(heat.skin/100000)+(int)test_add*10;
    heat.now.start=(int)skin_start*10;
    for(unsigned g=0;g<PongHeatGroups;g++) {
        const uint32_t *clock=__atomic_load_n(&heat.clock[g],__ATOMIC_ACQUIRE);
        if(!heat.now.known[g])heat.failed[g]++;
        if(!clock)continue;
        const unsigned top=heat.top[g],row=pong_heat_next(&heat.state[g],g,clock,top,&heat.now);
        __atomic_store_n(&heat.cap[g],row,__ATOMIC_RELAXED);
        if(row==top)continue;
        limited=true;
        if(at>__atomic_load_n(&heat.asked[g],__ATOMIC_RELAXED)+heat.asked_for)continue;    // Nobody's clock at the moment
        heat.limited[g]+=ms;
        if(row<heat.deepest[g])heat.deepest[g]=row;
    }
    __atomic_store_n(&heat.at,at,__ATOMIC_RELEASE);
    return heat.wait=pong_heat_wait(&heat.now,limited);
}
static void heat_worker(void *arg,wait_result_t result) {
#pragma unused(arg,result)
    for(;;) {
        lck_mtx_lock(&heat_lock);
        const unsigned ms=heat_step(),pressure=pong_heat_pressure(&heat.now);
        lck_mtx_unlock(&heat_lock);
        if(ms)pong_thermal_hear(pressure);          // Off: 10 s without a word are "normal" for macOS
        if(ms)assert_wait_timeout((event_t)&heat.kick,THREAD_UNINT,ms,NSEC_PER_MSEC);
        else assert_wait((event_t)&heat.kick,THREAD_UNINT);     // Off: sleeps until root turns it on
        if(__atomic_exchange_n(&heat.kick,0u,__ATOMIC_SEQ_CST))clear_wait(current_thread(),THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
    }
}
// Every group at its top again, and the time of the last reading is now.
static void heat_reset(void) {
    for(unsigned g=0;g<PongHeatGroups;g++) {
        heat.state[g]=(struct pong_heat_state){.row=UINT32_MAX};    // The first step brings it to the top row
        __atomic_store_n(&heat.cap[g],UINT32_MAX,__ATOMIC_RELAXED);
        heat.deepest[g]=UINT32_MAX;
        heat.limited[g]=heat.failed[g]=0;
    }
    heat.seen=(struct pong_heat_seen){0};
    __atomic_store_n(&heat.at,mach_absolute_time(),__ATOMIC_RELEASE);
}

unsigned pong_heat_cap(unsigned g,const uint32_t *clock,unsigned top) {
    if(!__atomic_load_n(&heat.clock[g],__ATOMIC_RELAXED)) {
        heat.top[g]=top;
        __atomic_store_n(&heat.clock[g],clock,__ATOMIC_RELEASE);
    }
    if(!__atomic_load_n(&heat.started,__ATOMIC_ACQUIRE)) {
        lck_mtx_lock(&heat_lock);
        if(!heat.started) {
            nanoseconds_to_absolutetime((uint64_t)AskedMs*NSEC_PER_MSEC,&heat.asked_for);
            heat_reset();
            if(kernel_thread_start(heat_worker,NULL,&heat.thread)!=KERN_SUCCESS)heat.error="no thread";  // Then 10 s, and safe
            __atomic_store_n(&heat.started,1u,__ATOMIC_RELEASE);
        }
        lck_mtx_unlock(&heat_lock);
    }
    const uint64_t at=__atomic_load_n(&heat.at,__ATOMIC_ACQUIRE),now=mach_absolute_time();
    __atomic_store_n(&heat.asked[g],now,__ATOMIC_RELAXED);
    if(!__atomic_load_n(&heat_on,__ATOMIC_ACQUIRE))return top;
    unsigned cap=__atomic_load_n(&heat.cap[g],__ATOMIC_RELAXED);
    if(now>at && heat_ms(now-at)>StaleMs) {
        const unsigned safe=pong_heat_row(clock,pong_heat_group[g].first,top,pong_heat_share(PongHeatSafe,pong_heat_group[g].least));
        __atomic_fetch_add(&heat.stopped,1ull,__ATOMIC_RELAXED);
        if(safe<cap)cap=safe;
    }
    return cap<top?cap:top;
}
unsigned pong_heat_gpu_cap(void) {
    static uint32_t mhz[GpuTop+1];                  // Level 0 is off. Only the governor's thread comes here
    if(!mhz[GpuTop])
        for(unsigned l=1;l<=GpuTop;l++)mhz[l]=PongAdrenoPowerLevels[GpuTop-l].hz/1000000;
    return pong_heat_cap(PongHeatGpu,mhz,GpuTop);
}

static const struct { unsigned *value,least,most; } heat_knob[]={{&heat_on,0,1},{&skin_start,0,85},{&test_add,0,60}};
static int sysctl_pong_heat_knob SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=(int)*heat_knob[arg2].value;
    const int rc=sysctl_handle_int(oidp,&value,0,req);
    if(rc || !req->newptr)return rc;
    if(value<(int)heat_knob[arg2].least || value>(int)heat_knob[arg2].most)return EINVAL;
    lck_mtx_lock(&heat_lock);
    if(!arg2 && value && !heat_on)heat_reset();
    __atomic_store_n(heat_knob[arg2].value,(unsigned)value,__ATOMIC_RELEASE);
    lck_mtx_unlock(&heat_lock);
    __atomic_store_n(&heat.kick,1u,__ATOMIC_SEQ_CST);
    thread_wakeup((event_t)&heat.kick);
    return 0;
}
#define KNOB(name,i,help) \
    SYSCTL_PROC(_kern, OID_AUTO, name, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, i, sysctl_pong_heat_knob, "I", help)
KNOB(pong_heat,0,"Clock limit by temperature: 1 on, 0 off");
KNOB(pong_heat_skin,1,"Where the slow limit for the warm case begins, C (estimated from the always-on sensors); 0 without it");
KNOB(pong_heat_test,2,"Add so many degrees to every reading of the limiter, to see it work on a cool phone");

static unsigned tenth(int t) {return (unsigned)(t<0?-t:t)%10;}
static int sysctl_pong_heat_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=1536 };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    lck_mtx_lock(&heat_lock);
    const uint64_t now=mach_absolute_time(),at=__atomic_load_n(&heat.at,__ATOMIC_RELAXED);
    size_t used=scnprintf(text,size,"mode=%u error=\"%s\" reads=%llu age_ms=%llu every_ms=%u stopped=%llu same=%u,%u test=%u\n",heat_on,heat.started?heat.error:"nobody asked yet",
        heat.reads,heat.started && now>at?heat_ms(now-at):0,heat.wait,heat.stopped,heat.seen.same[0],heat.seen.same[1],test_add);
    used+=scnprintf(text+used,size-used,"case=%d.%d start=%u leaves=%u permille\n",heat.now.skin/10,tenth(heat.now.skin),skin_start,
        pong_heat_skin_share(heat.now.skin,(int)skin_start*10));
    struct pong_thermal_seen mac;
    pong_thermal_seen(&mac);
    used+=scnprintf(text+used,size-used,"macOS service=\"%s\" level=%u policy=%u opens=%u refused=%u reads=%u writes=%u odd=%u\n",mac.service,mac.level,
        pong_heat_pressure(&heat.now),mac.opens,mac.refused,mac.reads,mac.writes,mac.odd);
    for(unsigned g=0;g<PongHeatGroups;g++) {
        const uint32_t *clock=heat.clock[g];
        const unsigned top=heat.top[g],cap=heat.cap[g]<top?heat.cap[g]:top,deepest=heat.deepest[g]<top?heat.deepest[g]:top;
        used+=scnprintf(text+used,size-used,"%s %s=%d.%d failed=%llu ",pong_heat_group[g].name,heat.now.known[g]?"temp":"none",
            heat.now.tenths[g]/10,tenth(heat.now.tenths[g]),heat.failed[g]);
        if(!clock) {
            used+=scnprintf(text+used,size-used,"not controlled\n");
            continue;
        }
        const uint64_t asked=__atomic_load_n(&heat.asked[g],__ATOMIC_RELAXED);
        used+=scnprintf(text+used,size-used,"cap=%u/%u clock=%u/%u deepest=%u limited_ms=%llu asked_ms=%llu\n",cap,top,clock[cap],clock[top],clock[deepest],
            heat.limited[g],now>asked?heat_ms(now-asked):0);
    }
    lck_mtx_unlock(&heat_lock);
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_heat_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_heat_stats, "A", "Temperature limit: temperature, highest row allowed, time limited, failed readings per group");
