/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * CPU clock that follows the load (kern.pong_cpufreq), on the three EPSS domains of the SM8475. Off until root turns it on.
 *
 * Without it all cores stay at the clock the firmware left. The hardware owns clock and voltage: like Linux on this phone, the
 * driver only names a row of the domain's own fused table (PERF_STATE), never a turbo row, never above Linux's highest.
 * Nothing else is written. The registers can only be reached through epss_load() and epss_request(), which take a domain and
 * check the offset (pong_epss_phys), so no value from outside can turn into the address of the L3 clock block next door.
 * XNU's pages are 16 KB: the page that holds the three blocks holds that one too, as it does for kern.pong_cpuclk. Device
 * memory is only ever touched by a load or store that names it, and there is none.
 * The stores need a second, writable mapping, which exists only after the first start.
 *
 * Every step fails closed: a refused load or store, a table this code does not know or a request that somebody else changed
 * gives the firmware's rows back and stops, and kern.pong_cpufreq_stats says why.
 *
 * A hot phone gets less than either mode allows: PongHeat.c names the highest row for now. Not in mode 0, and not for a
 * domain that kern.pong_cpufreq_domains leaves to the firmware. */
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
#include <mach/vm_prot.h>
#include "PongCpuPolicy.h"
#include "PongHeat.h"
#include "PongMemVote.h"
#include "../Adsp/PongQuiet.h"

extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern vm_offset_t ml_io_map_with_prot(vm_offset_t,vm_size_t,vm_prot_t);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         // Nonzero: the bus refused it, and the kernel goes on
extern int pong_gpu_st32(uintptr_t,uint32_t);
extern bool pong_panel_dark(void);
extern uint64_t pong_gpu_touch_at;                      // TouchReports.h: when a finger last reported
extern uint64_t pong_cpu_idle_mach(int cpu);            // sched_clutch.c
extern uint32_t pong_edge_frames;                       // sched_clutch.c: frames queued to the display
extern void pong_cpufreq_touch(void);
extern uint32_t pong_clock_idle_sent(void);              // PongClockIdle.c
extern uint32_t pong_cpufreq_khz(unsigned domain);

enum { CpuCount=8,WindowMs=8,QuietMs=20,TouchMs=50,DarkMs=100 };
uint64_t pong_disk_wait[CpuCount];                      // Ufs/ReadBatch.h: mach time that urgent reads slept, on the CPU that went on with them
static LCK_GRP_DECLARE(cpufreq_group,"pong cpufreq");
static LCK_MTX_DECLARE(cpufreq_lock,&cpufreq_group);    // Everything in cf but the three words for pong_cpufreq_touch()
static struct {
    vm_offset_t read[PongCpuDomains],write[PongCpuDomains];
    struct pong_cpu_table table[PongCpuDomains];
    struct pong_cpu_state state[PongCpuDomains];
    uint8_t firmware[PongCpuDomains][PongCpuCores];     // What PERF_STATE held at the start, per core where the cores have their own
    unsigned cores[PongCpuDomains];                     // How many PERF_STATE words the domain uses
    unsigned asked[PongCpuDomains],cap[PongCpuDomains],busy[PongCpuDomains];
    uint64_t ns[PongCpuDomains][PongCpuRows],changes[PongCpuDomains];
    uint64_t at,idle[CpuCount],steps;                   // mach time of the last window's end, cpu_idle() of each CPU then
    struct pong_cpu_screen screen;
    struct pong_cpu_now now;
    thread_t thread;
    int mode;
    bool ours[PongCpuDomains];                          // The domain's request is the policy's, not the firmware's
    bool lost;                                          // A store that should have brought the firmware's level back was refused
    const char *error;
    uint32_t on,full,kick;                              // For the touch driver: running, already at full clock, wake up
} cf={.error="none"};
static struct pong_cpu_rule rule=pong_cpu_default;
static unsigned domains=(1u<<PongCpuDomains)-1;
// Low Power Mode of macOS, passed on by pong-desktop-up.sh. Name, values and limits are UniXNU-sheng's (ShengPowerPolicy.h, CpuFreqSnapshot.h):
// the big cores stay below 1.6 and 1.8 GHz (here 1555 and 1766 MHz), where the last MHz do not yet cost voltage. The small ones are not limited.
static unsigned power_mode;     // 0 automatic, 1 low power, 2 high power (here the same as 0)
static const uint32_t low_power_khz[PongCpuDomains]={UINT32_MAX,1600000,1800000};

static bool epss_load(unsigned d,uint32_t offset,uint32_t *value) {
    return pong_epss_phys(d,offset,false) && cf.read[d] && !pong_gpu_ld32(cf.read[d]+offset,value);
}
static bool epss_request(unsigned d,unsigned core,unsigned row) {
    const uint32_t offset=PongEpssPerf+4*core;
    if(!pong_epss_phys(d,offset,true) || core>=cf.cores[d] || !cf.write[d])return false;
    if(row>cf.table[d].top && row!=cf.firmware[d][core])return false;
    return !pong_gpu_st32(cf.write[d]+offset,row);
}

// Idle, and not because the CPU waits for the flash. Falls when reads that began long ago, or several at once, end: that window was full.
static uint64_t cpu_idle(int c) {return pong_cpu_idle_mach(c)-__atomic_load_n(&pong_disk_wait[c],__ATOMIC_RELAXED);}

// Loads only. The tables, and whether they are what the policy knows.
static const char *cpufreq_look(void) {
    for(unsigned d=0;d<PongCpuDomains;d++) {
        uint32_t freq[PongCpuRows],volt[PongCpuRows],enable,dcvs;
        if(cf.table[d].rows)continue;
        if(!cf.read[d])cf.read[d]=ml_io_map_with_prot(pong_cpu_domain[d].phys,PongEpssSize,VM_PROT_READ);
        if(!epss_load(d,PongEpssEnable,&enable) || !epss_load(d,PongEpssDcvs,&dcvs))return "load";
        if(!(enable&1))return "domain off";
        for(unsigned i=0;i<PongCpuRows;i++)
            if(!epss_load(d,PongEpssFreq+4*i,&freq[i]) || !epss_load(d,PongEpssVolt+4*i,&volt[i]))return "load";
        if(!pong_cpu_parse(&cf.table[d],freq,volt,pong_cpu_domain[d].cap_khz)) {
            cf.table[d].rows=0;
            return "table";
        }
        cf.cores[d]=dcvs&1?pong_cpu_domain[d].cores:1;
    }
    return NULL;
}
static void cpufreq_stop(const char *why) {
    cf.lost=false;
    for(unsigned d=0;d<PongCpuDomains;d++)
        for(unsigned c=0;cf.write[d] && c<cf.cores[d];c++)
            if(!epss_request(d,c,cf.firmware[d][c]))cf.lost=true;
    cf.mode=0;
    cf.error=cf.lost?"firmware level not restored, write 0 again":why;
    __atomic_store_n(&cf.on,0u,__ATOMIC_RELAXED);
    __atomic_store_n(&cf.full,0u,__ATOMIC_RELAXED);
}
static const char *cpufreq_start(void) {
    const char *why=cpufreq_look();
    uint64_t ns;
    if(why)return why;
    cf.at=mach_absolute_time();
    absolutetime_to_nanoseconds(cf.at,&ns);
    for(unsigned d=0;d<PongCpuDomains;d++) {
        unsigned most=0;
        uint32_t running,row;
        for(unsigned c=0;c<cf.cores[d];c++) {
            if(!epss_load(d,PongEpssPerf+4*c,&row))return "load";
            if(row>=cf.table[d].rows)return "firmware level";
            cf.firmware[d][c]=(uint8_t)row;
            if(row>most)most=row;
        }
        // A clock above the request (the A710 at boot: asked 2342, runs at 2496 MHz) is the level to keep and to give back.
        if(!epss_load(d,PongEpssState,&running))return "load";
        cf.asked[d]=cf.firmware[d][0];
        if((running&0xff)*19200>cf.table[d].khz[most]+9600) {
            while(most<cf.table[d].top && cf.table[d].khz[most]+9600<(running&0xff)*19200)most++;
            for(unsigned c=0;c<cf.cores[d];c++)cf.firmware[d][c]=(uint8_t)most;
        }
        cf.cap[d]=most;
        cf.state[d]=(struct pong_cpu_state){.level=most,.peak=ns/1000};
        cf.ours[d]=false;
    }
    for(unsigned d=0;d<PongCpuDomains;d++)
        if(!cf.write[d] && !(cf.write[d]=ml_io_map(pong_cpu_domain[d].phys,PongEpssSize)))return "map";
    for(int c=0;c<CpuCount;c++)cf.idle[c]=cpu_idle(c);
    cf.screen=(struct pong_cpu_screen){.seen=__atomic_load_n(&pong_edge_frames,__ATOMIC_RELAXED)};
    return NULL;
}

// One window: measure, decide, ask. Returns the length of the next one in ms, 0 when it stopped.
static unsigned cpufreq_step(void) {
    const uint64_t now=mach_absolute_time(),window=now-cf.at,touched=__atomic_load_n(&pong_gpu_touch_at,__ATOMIC_RELAXED);
    unsigned busy[CpuCount];
    uint64_t ns,age;
    for(int c=0;c<CpuCount;c++) {
        const uint64_t idle=cpu_idle(c);
        busy[c]=pong_cpu_busy(window,cf.idle[c],idle);
        cf.idle[c]=idle;
    }
    cf.at=now;
    cf.steps++;
    absolutetime_to_nanoseconds(now,&ns);
    cf.now.us=ns/1000;
    absolutetime_to_nanoseconds(touched && now>touched?now-touched:0,&age);
    cf.now.dark=pong_panel_dark();
    cf.now.touch=touched && age<(uint64_t)rule.touch*1000000;
    const uint64_t rested=touched?age/1000000:UINT64_MAX;
    cf.now.frames=pong_cpu_moving(&cf.screen,cf.now.us,__atomic_load_n(&pong_edge_frames,__ATOMIC_RELAXED));
    cf.now.film=pong_cpu_film(&cf.screen,cf.now.us,cf.now.frames,rested) && rule.film;
    __atomic_store_n(&cf.full,cf.now.touch,__ATOMIC_RELAXED);
    absolutetime_to_nanoseconds(window,&ns);

    bool quiet=true;
    for(unsigned d=0;d<PongCpuDomains;d++) {
        const struct pong_cpu_table *t=&cf.table[d];
        unsigned most=cf.mode==2 || cf.cap[d]>t->top?t->top:cf.cap[d];
        if(power_mode==1)while(most && t->khz[most]>low_power_khz[d])most--;
        const unsigned cool=pong_heat_cap(d,t->khz,t->top),cap=cool<most?cool:most;
        uint32_t row;
        if(!epss_load(d,PongEpssPerf,&row)) {cpufreq_stop("load");return 0;}
        if(row!=cf.asked[d]) {cpufreq_stop("somebody else changed the request");return 0;}
        cf.ns[d][row]+=ns;
        cf.now.busy=0;
        for(unsigned c=pong_cpu_domain[d].first;c<pong_cpu_domain[d].first+pong_cpu_domain[d].cores;c++)
            if(busy[c]>cf.now.busy)cf.now.busy=busy[c];
        cf.busy[d]=cf.now.busy;
        const bool ours=domains>>d&1;
        if(ours) {
            const unsigned to=pong_cpu_next(&cf.state[d],t,cap,&rule,&cf.now);
            if(to>pong_cpu_row(t,(uint64_t)t->khz[cap]*rule.idle/100,cap))quiet=false;
            row=to;
        } else {
            cf.state[d]=(struct pong_cpu_state){.level=cf.cap[d],.peak=cf.now.us};
            row=cf.firmware[d][0];
        }
        if(ours==cf.ours[d] && row==cf.asked[d])continue;
        for(unsigned c=0;c<cf.cores[d];c++)
            if(!epss_request(d,c,ours?row:cf.firmware[d][c])) {cpufreq_stop("store");return 0;}
        if(row!=cf.asked[d])cf.changes[d]++;
        cf.asked[d]=row;
        cf.ours[d]=ours;
    }
    return cf.now.touch?TouchMs:cf.now.film?PongFilmMs:!quiet || cf.now.frames?WindowMs:cf.now.dark?DarkMs:QuietMs;
}
static void cpufreq_worker(void *arg,wait_result_t result) {
#pragma unused(arg,result)
    for(;;) {
        lck_mtx_lock(&cpufreq_lock);
        const unsigned ms=cf.mode?cpufreq_step():0;
        lck_mtx_unlock(&cpufreq_lock);
        if(ms)assert_wait_timeout((event_t)&cf.kick,THREAD_UNINT,ms,NSEC_PER_MSEC);
        else assert_wait((event_t)&cf.kick,THREAD_UNINT);       // Off: sleeps until the next start
        if(__atomic_exchange_n(&cf.kick,0u,__ATOMIC_SEQ_CST))clear_wait(current_thread(),THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
    }
}
static void cpufreq_kick(void) {
    __atomic_store_n(&cf.kick,1u,__ATOMIC_SEQ_CST);
    thread_wakeup((event_t)&cf.kick);
}
// Every report with a finger, right after pong_gpu_touch_at. Never waits. The clock rises now, not at the end of the window.
void pong_cpufreq_touch(void) {
    if(__atomic_load_n(&cf.on,__ATOMIC_RELAXED) && !__atomic_load_n(&cf.full,__ATOMIC_RELAXED) && rule.touch)cpufreq_kick();
    pong_memvote_touch();
    pong_quiet_ring(PongQuietGpu);
}
// For PongMemVote.c: the clock that the governor asks for. 0 while it is off.
uint32_t pong_cpufreq_khz(unsigned d) {
    const unsigned row=d<PongCpuDomains?__atomic_load_n(&cf.asked[d],__ATOMIC_RELAXED):0;
    return __atomic_load_n(&cf.on,__ATOMIC_RELAXED) && d<PongCpuDomains && row<cf.table[d].rows?cf.table[d].khz[row]:0;
}

static int sysctl_pong_cpufreq SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int mode=cf.mode,rc=sysctl_handle_int(oidp,&mode,0,req);
    if(rc || !req->newptr)return rc;
    if(mode<0 || mode>2)return EINVAL;
    lck_mtx_lock(&cpufreq_lock);
    if(!mode) {
        if(cf.mode || cf.lost)cpufreq_stop("none");
        if(cf.lost)rc=EIO;
    } else if(!cf.mode) {
        const char *why=cf.lost?cf.error:cpufreq_start();
        if(!why && !cf.thread && kernel_thread_start(cpufreq_worker,NULL,&cf.thread)!=KERN_SUCCESS) {cf.thread=NULL;why="thread";}
        cf.error=why?why:"none";
        if(why)rc=EIO;
        else {
            cf.mode=mode;
            __atomic_store_n(&cf.on,1u,__ATOMIC_RELAXED);
            cpufreq_kick();
        }
    } else cf.mode=mode;
    lck_mtx_unlock(&cpufreq_lock);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_cpufreq, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_cpufreq, "I", "CPU clock: 0 the firmware's level, 1 by load up to that level, 2 by load up to the highest regular level");

// Loads only, also while the governor is off: the levels, the tables and the time in each row since boot.
static int sysctl_pong_cpufreq_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=4096 };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    lck_mtx_lock(&cpufreq_lock);
    const char *why=cpufreq_look();
    size_t used=scnprintf(text,size,"mode=%d error=\"%s\" look=\"%s\" steps=%llu touch=%d moving=%d film=%d dark=%d domains=0x%x messages=%u\n",cf.mode,cf.error,
        why?why:"ok",cf.steps,cf.now.touch,cf.now.frames,cf.now.film,cf.now.dark,domains,pong_clock_idle_sent());
    for(unsigned d=0;d<PongCpuDomains;d++) {
        const struct pong_cpu_table *t=&cf.table[d];
        uint32_t row=0,running=0;
        if(!t->rows || !epss_load(d,PongEpssPerf,&row) || !epss_load(d,PongEpssState,&running)) {
            used+=scnprintf(text+used,size-used,"%s unreadable\n",pong_cpu_domain[d].name);
            continue;
        }
        used+=scnprintf(text+used,size-used,"%s level=%u mhz=%u running_mhz=%u busy=%u.%u%% changes=%llu firmware=%d top=%u per_core=%d\n mhz:mv:ms",
            pong_cpu_domain[d].name,row,row<t->rows?t->khz[row]/1000:0,(running&0xff)*192/10,cf.busy[d]/10,cf.busy[d]%10,cf.changes[d],
            cf.mode?(int)cf.firmware[d][0]:(int)row,t->top,cf.cores[d]>1);
        for(unsigned i=0;i<t->rows;i++)
            used+=scnprintf(text+used,size-used," %u:%u:%llu",t->khz[i]/1000,t->mv[i],cf.ns[d][i]/NSEC_PER_MSEC);
        used+=scnprintf(text+used,size-used,"\n");
    }
    lck_mtx_unlock(&cpufreq_lock);
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_cpufreq_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_cpufreq_stats, "A", "CPU clock levels, tables, time in each level; reads only");

static const struct { unsigned *value,least,most; } cpufreq_knob[]={
    {&domains,0,(1u<<PongCpuDomains)-1},{&rule.fill,30,90},{&rule.hold,0,5000},{&rule.touch,0,10000},{&rule.frames,0,100},{&rule.idle,0,100},
    {&power_mode,0,2},{&rule.film,0,90},
};
static int sysctl_pong_cpufreq_knob SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=(int)*cpufreq_knob[arg2].value;
    const int rc=sysctl_handle_int(oidp,&value,0,req);
    if(rc || !req->newptr)return rc;
    if(value<(int)cpufreq_knob[arg2].least || value>(int)cpufreq_knob[arg2].most)return EINVAL;
    lck_mtx_lock(&cpufreq_lock);
    *cpufreq_knob[arg2].value=(unsigned)value;
    lck_mtx_unlock(&cpufreq_lock);
    return 0;
}
#define KNOB(name,i,help) \
    SYSCTL_PROC(_kern, OID_AUTO, name, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, NULL, i, sysctl_pong_cpufreq_knob, "I", help)
KNOB(pong_cpufreq_domains,0,"1 A510, 2 A710, 4 X2: the others keep the firmware's level");
KNOB(pong_cpufreq_fill,1,"How full the busiest core may be, percent");
KNOB(pong_cpufreq_hold_ms,2,"Time without need before the clock comes down");
KNOB(pong_cpufreq_touch_ms,3,"Full clock for this long after the last touch report");
KNOB(pong_cpufreq_frames,4,"Lowest clock while the screen moves without a finger, percent");
KNOB(pong_cpufreq_idle,5,"Lowest clock while the screen is on, percent");
KNOB(pong_cpufreq_film,7,"How full the busiest core may be during a film, percent; 0: a film is like any other motion");
KNOB(unixnu_power_mode,6,"0 automatic, 1 low power: lower limit for the clocks of the big cores, 2 high power");
