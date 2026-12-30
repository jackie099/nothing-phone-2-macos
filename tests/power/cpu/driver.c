/* PongTemps.c, PongCpuFreq.c and PongHeat.c themselves, on made-up registers: what they load, what they store, and how they stop. */
#include <assert.h>
#include "PongTemps.c"
#include "PongCpuFreq.c"
#undef KNOB
#include "PongHeat.c"
// PongThermalMac.cpp has its own test, thermal.cpp
static unsigned mac_level;
void pong_thermal_seen(struct pong_thermal_seen *s) {*s=(struct pong_thermal_seen){.service="made-up",.level=mac_level};}
void pong_thermal_hear(unsigned pressure) {mac_level=pressure;}
#include "PongAdrenoPowerProfile.h"

int root=1,wakeups; char out[8192]; uint64_t clock_now=1000000,pong_gpu_touch_at; uint32_t pong_edge_frames; unsigned slept;
static bool dark,changing; bool no_thread;
bool pong_panel_dark(void) {return dark;}
static double load[CpuCount];               // share of a core
static uint64_t idles[CpuCount];
uint64_t pong_cpu_idle_mach(int c) {return idles[c];}
void pong_memvote_touch(void) {}
void blocked(void) {}
uint32_t pong_clock_idle_sent(void) {return 0;}
static unsigned rings; void pong_quiet_ring(unsigned who) {assert(who==PongQuietGpu);rings++;}
static uint32_t block[PongCpuDomains][PongEpssSize/4],tsens[2][64],srot[2][2]={{0x20080001,0x7ffff},{0x20080001,0x3ffff}};
static unsigned loads,stores,maps,writable,refuse_load,refuse_store; // the n-th from now is refused
enum { Ro=1,Rw=2 };
vm_offset_t ml_io_map(vm_offset_t p,vm_size_t n) {assert(p>=0x17d91000 && p+n<=0x17d94000 && n==0x1000);maps++;writable++;return p|(uintptr_t)Rw<<32;}
vm_offset_t ml_io_map_with_prot(vm_offset_t p,vm_size_t n,vm_prot_t prot) {assert(prot==VM_PROT_READ && n);maps++;return p|(uintptr_t)Ro<<32;}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    const uint32_t p=(uint32_t)a;
    assert(a>>32==Ro && !(p&3) && p>>12!=0x17d90);
    loads++;
    if(refuse_load && !--refuse_load)return 1;
    if(p>>12>=0x17d91 && p>>12<=0x17d93)*v=block[(p>>12)-0x17d91][(p&0xfff)/4];
    else if(p>>12==0xc263 || p>>12==0xc265) {assert((p&0xfff)>=0xa0 && (p&0xfff)<0xe0);*v=tsens[p>>12==0xc265][(p&0xff)/4];if(changing && !(*v&PongTsensValid))*v+=loads;}
    else {assert((p&~0x1004u)==0x0c222000);*v=srot[p>>12&1][(p&4)/4];}
    return 0;
}
int pong_gpu_st32(uintptr_t a,uint32_t v) {
    const uint32_t p=(uint32_t)a;
    assert(a>>32==Rw && p>>12>=0x17d91 && p>>12<=0x17d93 && (p&0xfff)>=PongEpssPerf && (p&0xfff)<PongEpssPerf+16 && !(p&3));
    stores++;
    if(refuse_store && !--refuse_store)return 1;
    uint32_t *b=block[(p>>12)-0x17d91];
    b[(p&0xfff)/4]=v;
    if((p&0xfff)==PongEpssPerf)b[PongEpssState/4]=b[PongEpssFreq/4+v]>>30?b[PongEpssFreq/4+v]&0xff:16;
    return 0;
}
static int call(int (*f) SYSCTL_HANDLER_ARGS,int arg,const int *set) {
    struct sysctl_oid o; struct sysctl_req r={out,set};
    return f(&o,NULL,arg,&r);
}
static int set(int mode) {return call(sysctl_pong_cpufreq,0,&mode);}
static const char *stats(void) {assert(!call(sysctl_pong_cpufreq_stats,0,NULL));return out;}
/* The limiter's thread: runs when it is due, and its loads are not the ones that a test refuses. */
static unsigned heat_due; static uint64_t heat_last; static bool heat_stuck; static int warm=350;
static void heat_pass(void) {
    if(!heat.started || heat_stuck || !heat_on || clock_now-heat_last<heat_due*19200ull)return;
    const unsigned l=loads,r=refuse_load;
    refuse_load=0;
    for(unsigned c=0;c<2;c++)for(unsigned i=0;i<16;i++)tsens[c][0xa0/4+i]=PongTsensValid|((unsigned)(warm+rand()%4)&0xfff);
    lck_mtx_lock(&heat_lock);heat_due=heat_step();mac_level=pong_heat_pressure(&heat.now);lck_mtx_unlock(&heat_lock);
    heat_last=clock_now;loads=l;refuse_load=r;
}
static void pass(unsigned ms) {
    const uint64_t t=ms*19200ull;
    clock_now+=t;
    for(int c=0;c<CpuCount;c++)idles[c]+=(uint64_t)(t*(1-load[c]));
    heat_pass();
    lck_mtx_lock(&cpufreq_lock);slept=cf.mode?cpufreq_step():0;lck_mtx_unlock(&cpufreq_lock);
}
static void passes(unsigned ms) {for(unsigned at=0;at<ms && cf.mode;at+=slept?slept:8)pass(slept?slept:8);}
static uint32_t row(unsigned d) {return block[d][PongEpssPerf/4];}
static unsigned clock_of(unsigned d) {const struct pong_cpu_table *t=&cf.table[d];return t->khz[row(d)]*1000ull/t->khz[t->top];}
static void firmware(unsigned per_core) {
    static const uint8_t l[3][21]={{0,23,29,36,42,49,55,59,64,69,75,81,87,94},{33,40,46,52,58,63,69,75,81,86,92,98,104,110,116,122,130},
        {41,48,54,61,67,73,80,86,92,98,104,111,117,123,129,135,141,147,152,156}};
    static const unsigned n[3]={14,17,20},at[3]={9,16,18};
    memset(block,0,sizeof block);
    for(unsigned d=0;d<3;d++) {
        for(unsigned i=0;i<PongCpuRows;i++) {const unsigned k=i<n[d]?i:n[d]-1;block[d][64+i]=(l[d][k]?1u<<30:0)|(pong_cpu_domain[d].cores+1)<<16|l[d][k];block[d][128+i]=600+k;}
        block[d][0]=1;block[d][PongEpssDcvs/4]=per_core;block[d][8]=l[d][at[d]];
        for(unsigned c=0;c<(per_core?pong_cpu_domain[d].cores:1);c++)block[d][PongEpssPerf/4+c]=at[d]-c;
    }
    memset(&cf,0,sizeof cf);cf.error="none";domains=7;rule=pong_cpu_default;
    loads=stores=maps=writable=0;memset(load,0,sizeof load);dark=false;pong_gpu_touch_at=0;slept=0;
}

static void temperatures(void) {
    for(unsigned c=0;c<2;c++)for(unsigned s=0;s<16;s++)tsens[c][0xa0/4+s]=PongTsensValid|(350+16*c+s);
    tsens[1][0xa0/4+2]=0x155;               // never valid, but steady
    root=0;assert(call(sysctl_pong_temps,0,NULL)==EPERM);root=1;
    assert(!call(sysctl_pong_temps,0,NULL));
    puts(out);
    assert(strstr(out,"tsens0 version=2.8.1 control=0x7ffff\n") && strstr(out,"\ncpu-1-6 cpu7 361 valid\n") && strstr(out,"\ncpu-0-1 cpu1 341 stable\n") &&
           strstr(out,"\ncamera-0 camera 380 valid\n") && strstr(out,"\ncamera-1 camera 0 off\n") && !stores && loads==4+16+14+3);
    struct pong_tsens_now now[2];
    changing=true;pong_temps_read(now);changing=false;
    assert(now[0].valid==0xffff && now[0].tenths[13]==363 && now[1].valid==0x7ffb && !now[1].tenths[2]);    // never the same word twice: no reading
    refuse_load=2;assert(!call(sysctl_pong_temps,0,NULL) && strstr(out,"tsens0 unreadable\ntsens1 version"));
}
static int heat_set(int i,int v) {return call(sysctl_pong_heat_knob,i,&v);}
static const char *heat_stats(void) {assert(!call(sysctl_pong_heat_stats,0,NULL));return out;}
/* PongHeat.c with a customer: the CPU clocks in mode 2 with every core busy, on a phone as warm as the test wants. */
static void limits(void) {
    root=0;assert(heat_set(0,0)==EPERM && call(sysctl_pong_heat_stats,0,NULL)==EPERM);root=1;
    assert(heat_set(0,2)==EINVAL && heat_set(0,-1)==EINVAL && heat_set(1,86)==EINVAL && heat_set(2,61)==EINVAL && heat_set(2,-1)==EINVAL);
    assert(!heat_set(1,0));                 // the slow limit off, for now
    firmware(0);warm=400;assert(!set(2));
    for(int c=0;c<CpuCount;c++)load[c]=1;
    passes(3000);assert(row(0)==13 && row(1)==16 && row(2)==19 && heat_due==2000);
    // Warm: one row per reading, to the row of the line, and it stays there
    warm=898;
    unsigned was=19,moves=0;
    for(int i=0;i<2000;i++) {pass(8);assert(row(2)==was || row(2)==was-1);moves+=row(2)!=was;was=row(2);}
    assert(row(2)==12 && moves==7 && row(1)==11 && row(0)==10 && heat_due==250);  // 90 C: 75 percent
    puts(heat_stats());
    assert(mac_level==2 && strstr(out,"macOS service=\"made-up\" level=2 policy=2 "));
    assert(strstr(out,"X2 temp=9") && strstr(out," cap=12/19 clock=2246400/2995200 deepest=2246400 ") && strstr(out,"GPU temp=9") && strstr(out,"not controlled\n"));
    assert(pong_heat_gpu_cap()==13);        // a new customer starts at its top and comes down like the others
    for(int i=0;i<250;i++) {pass(8);pong_heat_gpu_cap();}
    const unsigned g=pong_heat_gpu_cap();assert(g==9 && PongAdrenoPowerLevels[13-g].hz==710000000);  // 79 percent, the next lower row is 71
    warm=1100;passes(4000);assert(mac_level==3 && !row(0) && !row(1) && !row(2) && pong_heat_gpu_cap()==1 && heat_due==100);
    // Off: everything back at once. On again: starts at the top
    assert(!heat_set(0,0));pass(8);assert(row(0)==13 && row(1)==16 && row(2)==19 && pong_heat_gpu_cap()==13);
    lck_mtx_lock(&heat_lock);assert(!heat_step());lck_mtx_unlock(&heat_lock);
    passes(30000);assert(row(2)==19);       // and no reading is too old
    warm=400;assert(!heat_set(0,1));passes(12000);assert(!mac_level && row(2)==19 && strstr(heat_stats(),"mode=1 error=\"none\"") && strstr(out,"limited_ms=0 "));
    // The test knob warms the readings of the limiter only
    assert(!heat_set(2,50));passes(6000);assert(row(2)==12);
    assert(!heat_set(2,0));passes(8000);assert(row(2)==19);
    // No reading at all, and back
    srot[0][0]=srot[1][0]=0x10000000;passes(1500);assert(row(2)==19);
    passes(20000);assert(row(0)==5 && row(1)==6 && row(2)==6 && strstr(heat_stats(),"X2 none=0.0 failed=") && pong_heat_gpu_cap()==6);
    srot[0][0]=srot[1][0]=0x20080001;passes(12000);assert(row(2)==19);
    // The thread is stuck: safe after 10 s, whatever was allowed, and at the top again with the next reading
    heat_stuck=true;passes(7000);assert(row(2)==19 && row(0)==13);passes(6000);
    assert(row(0)==5 && row(1)==6 && row(2)==6 && pong_heat_gpu_cap()==6 && heat.stopped && strstr(heat_stats(),"stopped="));
    heat_stuck=false;pass(8);pass(8);assert(row(2)==19);
    // The same on a phone that was allowed less than that
    warm=1100;passes(6000);assert(!row(2));heat_stuck=true;passes(12000);assert(!row(2) && heat.stopped);
    heat_stuck=false;warm=400;passes(20000);assert(row(2)==19);
    // The case: slow, for the big cores and the GPU, not for the small ones
    assert(!heat_set(1,50));warm=800;passes(60000);assert(row(2)==19);
    for(int i=0;i<20;i++) {passes(60000);pong_heat_gpu_cap();}
    assert(row(0)==13 && clock_of(1)>=600 && clock_of(1)<700 && clock_of(2)>=600 && clock_of(2)<700 && pong_heat_gpu_cap()==7);
    puts(heat_stats());
    warm=400;passes(3000);assert(row(2)<19);for(int i=0;i<10;i++)passes(60000);assert(row(2)==19);
    // Mode 1: the lower of the two
    assert(!set(1) && !heat_set(1,65));pass(8);assert(row(2)==18);warm=898;passes(5000);assert(row(2)==12);warm=400;passes(20000);assert(row(2)==18);
    assert(!set(0));
    // No thread: safe after 10 s, and the stats say so
    memset(&heat,0,sizeof heat);heat.error="none";no_thread=true;heat_stuck=true;
    assert(!set(2));pass(8);assert(row(2)==19 && strstr(heat_stats(),"error=\"no thread\""));
    passes(11000);assert(row(0)==5 && row(1)==6 && row(2)==6);
    assert(!set(0) && row(2)==18);
}
/* Low Power Mode: the small cores as before, the big ones with everything busy, with a finger and with frames below the limit; off, all at once. */
static void low_power(void) {
    const int on=1,off=0,high=2,wrong=3;
    firmware(0);assert(!set(2));
    for(int c=0;c<CpuCount;c++)load[c]=1;
    passes(200);assert(row(0)==13 && row(1)==16 && row(2)==19);
    root=0;assert(call(sysctl_pong_cpufreq_knob,6,&on)==EPERM);root=1;
    assert(call(sysctl_pong_cpufreq_knob,6,&wrong)==EINVAL && !call(sysctl_pong_cpufreq_knob,6,&on));
    pass(8);assert(row(0)==13 && cf.table[1].khz[row(1)]==1555200 && cf.table[2].khz[row(2)]==1766400);
    for(int i=0;i<40;i++) {pong_gpu_touch_at=clock_now;pong_edge_frames++;pass(8);assert(cf.table[1].khz[row(1)]==1555200 && cf.table[2].khz[row(2)]==1766400);}
    assert(!set(1));pass(8);assert(cf.table[2].khz[row(2)]==1766400);assert(!set(2));
    memset(load,0,sizeof load);passes(2000);assert(row(0)==3 && !row(1) && !row(2));   // at rest 35 percent of the limit
    for(int c=0;c<CpuCount;c++)load[c]=1;
    assert(!call(sysctl_pong_cpufreq_knob,6,&high));pass(8);assert(row(1)==16 && row(2)==19);
    assert(!call(sysctl_pong_cpufreq_knob,6,&off) && !set(0));
}
int main(void) {
    temperatures();
    low_power();
    for(unsigned per_core=0;per_core<2;per_core++) {
        const unsigned words=per_core?8:3;
        firmware(per_core);
        root=0;assert(set(1)==EPERM && call(sysctl_pong_cpufreq_stats,0,NULL)==EPERM);root=1;
        assert(set(3)==EINVAL && set(-1)==EINVAL && !set(0) && !stores && !maps);
        assert(strstr(stats(),"A710 level=16 mhz=2496 running_mhz=2496") && !stores && !writable && maps==3);     // the read-only step
        if(!per_core)puts(out);
        /* On: idle falls, a touch brings the firmware's level back at once, off restores every word. */
        assert(!set(1) && writable==3 && cf.on);
        passes(100);assert(row(0)==9 && row(1)==16 && row(2)==18);
        passes(500);assert(row(0)==2 && row(1)==2 && row(2)==2 && slept==QuietMs);
        if(per_core)for(unsigned c=1;c<4;c++)assert(block[0][PongEpssPerf/4+c]==row(0));
        else assert(!block[0][PongEpssPerf/4+1]);
        wakeups=0;rings=0;pong_gpu_touch_at=clock_now;pong_cpufreq_touch();assert(wakeups==1 && rings==1 && cf.kick);
        pass(0);assert(row(0)==9 && row(1)==16 && row(2)==18 && slept==TouchMs);
        pong_cpufreq_touch();assert(wakeups==1);        // no more wakeups while the finger is known
        const unsigned before=stores;
        for(int i=0;i<40;i++) {pong_gpu_touch_at=clock_now;pass(50);}
        assert(stores==before && row(2)==18);
        passes(900);assert(row(2)==18);passes(1000);assert(row(2)==2);
        /* One busy A710 core raises its own domain only. */
        load[5]=1;pass(8);assert(row(0)==2 && row(1)==16 && row(2)==2);
        load[5]=0;passes(600);assert(row(1)==2);
        /* A core that works a quarter of the time and waits for the flash the rest is full; one long read at its end, too; without reads it falls again. */
        load[5]=.25;passes(600);const uint32_t quarter=row(1);assert(quarter<8);
        for(int i=0;i<4;i++) {pong_disk_wait[5]+=8*19200*3/4;pass(8);}
        assert(row(1)==16 && cf.busy[1]==1000 && row(0)==2 && row(2)==2);
        passes(600);assert(row(1)==quarter);
        pong_disk_wait[5]+=1ull<<40;pass(8);assert(row(1)==16);
        passes(600);assert(row(1)==quarter && cf.busy[1]>240 && cf.busy[1]<260);
        load[5]=0;passes(600);assert(row(1)==2);
        /* Frames without a finger. */
        for(int i=0;i<30;i++) {pong_edge_frames++;pass(8);}
        assert(row(0)==6 && row(1)==11 && row(2)==12);  // 75 percent of 1324.8, 2496 and 2918.4 MHz
        dark=true;pass(8);passes(1500);assert(!row(0) && !row(1) && !row(2) && slept==DarkMs);
        dark=false;
        /* 2: up to the top of the table. */
        assert(!set(2));load[0]=load[4]=load[7]=1;pass(8);assert(row(0)==13 && row(1)==16 && row(2)==19);
        assert(!set(1));pass(8);assert(row(0)==9 && row(2)==18);
        /* A domain on its own. */
        const int two=2,seven=7,eight=8;
        assert(!call(sysctl_pong_cpufreq_knob,0,&two) && call(sysctl_pong_cpufreq_knob,0,&eight)==EINVAL);
        memset(load,0,sizeof load);passes(900);
        assert(row(0)==9 && row(1)==2 && row(2)==18);
        if(per_core)assert(block[0][PongEpssPerf/4+3]==6);
        assert(!call(sysctl_pong_cpufreq_knob,0,&seven));passes(600);assert(row(2)==2);
        assert(strstr(stats(),"mode=1 error=\"none\" look=\"ok\""));
        if(!per_core)puts(out);
        assert(!set(0) && !cf.mode && !cf.on && row(0)==9 && row(1)==16 && row(2)==18);
        if(per_core)assert(block[0][PongEpssPerf/4+3]==6 && block[1][PongEpssPerf/4+2]==14);
        pong_gpu_touch_at=clock_now;wakeups=0;pong_cpufreq_touch();assert(!wakeups);pong_gpu_touch_at=0;
        const unsigned done=stores;pass(100);assert(stores==done && !slept);
        /* Somebody else writes the request. */
        assert(!set(1));passes(600);block[1][PongEpssPerf/4]=9;pass(8);
        assert(!cf.mode && !slept && row(0)==9 && row(1)==16 && row(2)==18 && strstr(stats(),"error=\"somebody else"));
        assert(!set(0));
        /* A refused load, a refused store, and a store that is refused while the firmware's level goes back. */
        assert(!set(1));passes(600);refuse_load=2;pass(8);assert(!cf.mode && row(0)==9 && row(2)==18 && strstr(stats(),"error=\"load\""));
        assert(!set(1));passes(600);load[0]=1;refuse_store=1;pass(8);assert(!cf.mode && row(0)==9 && row(1)==16 && strstr(stats(),"error=\"store\""));load[0]=0;
        assert(!set(1));passes(600);refuse_store=words;assert(set(0)==EIO && !cf.mode && cf.lost && set(1)==EIO);
        assert(!set(0) && !cf.lost && row(0)==9 && row(1)==16 && row(2)==18);
    }
    /* The A710 as this phone boots: row 15 asked, row 16 running. The running row is the cap and what is given back. */
    firmware(0);block[1][PongEpssPerf/4]=15;
    assert(!set(1));pass(8);
    pong_gpu_touch_at=clock_now;pong_cpufreq_touch();passes(100);assert(row(1)==16);
    assert(!set(0) && row(1)==16 && row(0)==9 && row(2)==18);
    /* What must not start: a domain that is off, a clock the request does not explain, a level outside the table, zeros. */
    for(int i=0;i<4;i++) {
        firmware(0);
        if(i==0)block[2][0]=0;
        if(i==1)continue;       // a clock above the request: checked below
        if(i==2)block[0][PongEpssPerf/4]=14;
        if(i==3)memset(block[0]+64,0,160);
        assert(set(1)==EIO && !cf.mode && !stores && !cf.on);
        assert(strstr(stats(),i==0?"error=\"domain off\"":i==1?"error=\"firmware clock\"":i==2?"error=\"firmware level\"":"error=\"table\""));
    }
    limits();
    puts("power driver tests: ok");
}
