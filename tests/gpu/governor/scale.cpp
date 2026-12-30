// The whole clock governor (PongGpuFreq.inc, PongGovernor.h) with the real GMU, HFI and power table code and the sysctls of GpuControl.c, against a
// model of the GMU's mailbox and counters. export.inc and sysctl.inc are cut from PongAdrenoPlatform.cpp and GpuControl.c by run.sh.
#undef NDEBUG
#include <cassert>
#include <cstring>
#include <cstdio>
#include <cerrno>
#include <cstdarg>
#include <vector>
#include <array>
#include <algorithm>
#include "PongGovernor.h"
#include "PongAdrenoGmu.h"
#include "PongAdrenoRegisters.h"
#include "AdrenoFirmware.h"

static PongGpuGmuDevice gmu;
static PongPowerInputs inputs;
static PongPowerTables power;
static unsigned state=5, ticks, errors;
static uint64_t elapsed;
static bool cancel, denied;
static bool cancelled() { return cancel; }
static uint64_t microseconds() {return elapsed;}
extern "C" unsigned pong_gpu_fault_count() {return errors;}
struct Mapping {uintptr_t cpu;size_t bytes;};
static uint32_t gm[0x37000/4],core[0x40000/4],gic[1024];
static Mapping windows[]={{uintptr_t(core),sizeof core},{uintptr_t(gm),sizeof gm}};
static bool map(Mapping &m,uint64_t addr,size_t n) {
    assert(addr==0x17100000 && n==sizeof gic);
    m={uintptr_t(gic),sizeof gic};return true;
}
static int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    if(denied)return 1;
    *v=*(uint32_t*)a;return 0;
}
static int pong_gpu_st32(uintptr_t a,uint32_t v) {
    assert(a>=uintptr_t(gm) && a<uintptr_t(gm)+sizeof gm);
    *(uint32_t*)a=v;return 0;
}
static constexpr size_t gmOffset(uint32_t reg) {return reg*4-0x68000;}
static bool live(){return true;}
static int healthy(void*){return 0;}
// GX never sleeps here: tests/gpu/sleep is about that.
enum {IfpcHold=1};
static struct {bool held() {return true;} void leave(unsigned) {} void look() {} uint32_t aoFault(uint32_t ao,bool) {return ao&0x29;}} ifpc;
static bool sleeps() {return false;}
static bool away(const Mapping &,size_t) {return false;}    // tests/gpu/park is about a GPU without power
static void record(const char*,unsigned,unsigned=0,unsigned=0) {}
static void IOLog(const char*,...) {}
static void IOSleep(unsigned);
struct IOLock {bool locked;};
static IOLock lock;
static IOLock *IOLockAlloc(){return &lock;}
static void IOLockLock(IOLock *p){assert(!p->locked);p->locked=true;}
static void IOLockUnlock(IOLock *p){assert(p->locked);p->locked=false;}
// The worker's nap while there is nothing to decide, the finger and the heat.
enum {PongQuietGpu};
static unsigned rung,naps,cap;
static void pong_quiet_ring(unsigned) {++rung;}
static unsigned pong_quiet_seen(unsigned) {return rung;}
static void pong_quiet_nap(unsigned,unsigned,unsigned);
extern "C" unsigned pong_heat_gpu_cap() {return cap;}
static uint64_t mach_absolute_time() {return elapsed*1000;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) {*ns=t;}
static struct {
    void (*ring)();unsigned in[8],n,out[32],used;uint64_t until;
    bool claim() {return false;} void finish(int) {}
} dbgGpu;
static uint64_t dbgMillis() {return elapsed/1000;}
static int exchangeDbg(const unsigned *,unsigned,unsigned *,unsigned &,unsigned &) {return EIO;}
#include "PongGpuFreq.inc"
#include "export.inc"

struct Request {char *oldptr;int *newptr;size_t size;};
static bool root;
#define SYSCTL_HANDLER_ARGS (int oidp,int arg1,int arg2,Request *req)
#define SYSCTL_PROC(...)
#define SYSCTL_OUT(req,p,n) output(req,p,n)
static int output(Request*r,const void *p,size_t n) {
    if(r->oldptr){assert(n<=r->size);memcpy(r->oldptr,p,n);}
    r->size=n;return 0;
}
static int kauth_cred_get(){return 0;}
static bool kauth_cred_issuser(int){return root;}
static int sysctl_handle_int(int,int *v,int,Request*r){
    if(r->newptr)*v=*r->newptr;
    return 0;
}
extern "C" {int pong_gpu_ifpc() {return 0;} int pong_gpu_ifpc_set(int) {return ENXIO;} int pong_gpu_ifpc_text(char *,size_t) {return -1;}}
#include "sysctl.inc"
static int setPin(int v) {
    Request r={nullptr,&v,0};return sysctl_pong_gpu_pin(0,0,0,&r);
}
static void controls() {
    root=false;
    assert(setPin(-1)==EPERM && setPin(13)==EPERM);
    root=true;
    for(int p=-20;p<=25;p++) {
        bool ok=p==-1 || (p>=1 && p<=13);
        assert(setPin(p)==(ok?0:EINVAL));
    }
    assert(!setPin(-1));
    for(auto handler:{sysctl_pong_gpu_table,sysctl_pong_gpu_freq}) {
        int n=1;
        Request r={nullptr,&n,0};assert(handler(0,0,0,&r)==EPERM);
        r.newptr=nullptr;assert(!handler(0,0,0,&r));
        char buf[1600];assert(r.size<=sizeof buf);
        r.oldptr=buf;assert(!handler(0,0,0,&r) && r.size==strlen(buf)+1);
        if(handler==sysctl_pong_gpu_table)assert(strstr(buf,"2:285:380202:2:2") && strstr(buf,"13:900:"));
        else assert(strstr(buf,"current=285 min=220 max=900 level=2") && strstr(buf,"kBps=1761718"));
    }
}

enum Scenario {normal,nack,stall,missing,late,corrupt,probe,misread,blip,userfault,badinput,hot,hotSoc,cancelledHigh,wrong,shutdown,deny,wrongfw,startedAgain,Scenarios};
static Scenario which;
static std::vector<unsigned> sent;
alignas(16384) static uint32_t shared[4096];
static uint32_t lost;
static void ack(uint32_t id,unsigned err=0) {
    auto out=shared+212+1024+shared[29];
    out[0]=0x10300;out[1]=id;out[2]=err;
    shared[29]=(shared[29]+4)%1024;
}
static int notify(void*) {
    assert(!lock.locked);
    auto p=shared+212+shared[16];
    unsigned index=p[2];
    assert((p[0]&0xfffff)==0x41e && p[1]==1 && index>0 && index<=13);
    assert(p[3]==PongAdrenoPowerLevels[13-index].bus);
    sent.push_back(index);
    if(which==stall && sent.size()==3)return 0;
    shared[16]=shared[17];
    if(sent.size()==3) {
        if(which==missing || which==late) {lost=p[0];return 0;}
        if(which==wrong)ack(p[0]^1);
        if(which==corrupt){shared[29]=1025;return 0;}
    }
    if(which==late && sent.size()==4)ack(lost);
    ack(p[0],(sent.size()==1 && which==probe) || (sent.size()==3 && which==nack));
    return 0;
}
static int writeReg(void*,unsigned w,size_t off,uint32_t v) {
    assert(w==PongGpuGmu && off==gmOffset(GEN7_GMU_GMU2HOST_INTR_CLR) && v==1);
    return 0;
}
static int clockUs(void*,uint64_t *n){*n=elapsed;return 0;}
static int waitUs(void*,unsigned n){elapsed+=n;return 0;}
static int readReg(void*,unsigned w,size_t off,uint32_t*v) {
    assert(w==PongGpuGmu);
    *v=off==gmOffset(GEN7_GMU_CM3_FW_INIT_RESULT)?0x100:1;
    return 0;
}
static unsigned busy; // percent
static void pass(unsigned n) {
    elapsed+=n*1000;
    core[0x300]+=PongAdrenoPowerLevels[13-published.level].hz/1000*n;
    gm[gmOffset(0x1f844)/4]+=192*n*busy;
}
static void pong_quiet_nap(unsigned who,unsigned seen,unsigned ms) {
    PongFreqStatus r; pong_gpu_freq_snapshot(&r);
    assert(who==PongQuietGpu && ms==100 && !lock.locked);
    if(seen!=rung)return;
    assert(r.level==1 && r.busy<=2 && r.pin<=0 && !fingerDown());
    ++naps;pass(ms);
}
static bool fast;   // kern.pong_gpu_rule at its default: a look every 8 ms. Otherwise 0: every 32 ms, slept in four parts
static void fastTick();
static void IOSleep(unsigned n) {
    assert(!lock.locked && n==8);
    static unsigned part;
    if((part+=n)<(fast?8u:32u))return;
    n=part;part=0;
    assert(++ticks<200);
    if(fast) {fastTick();pass(n);return;}
    PongFreqStatus r; pong_gpu_freq_snapshot(&r);
    assert(r.active && r.level && r.level==pong_gpu_hfi_index());
    if(ticks==1 && which==normal)controls();
    if(which==normal) {
        if(ticks==6)assert(r.level==13);
        if(ticks==36)assert(r.level==1 && r.peak==13 && r.measured==220);
        if(ticks>=36 && ticks<=48)assert(!setPin(int(ticks)-35));
        if(ticks>=37 && ticks<=49)assert(r.level==ticks-36);
        if(ticks==49){assert(!setPin(-1));cancel=true;}
    }
    if(which==hot) {
        if(ticks==1)assert(!setPin(13));
        if(ticks==2)assert(r.level==13);
        if(ticks==3)assert(r.level==1 && r.hold_ms && r.reason==31);
        if(ticks==64)assert(r.level==1);
        if(ticks==67){assert(r.level==13);cancel=true;}
        gic[0x204/4]=ticks==2?1u<<19:0;
        gic[0x224/4]=ticks==2?1u<<30:0;
        if(ticks==2)for(unsigned i=0;i<3;i++)gm[gmOffset(0x1f846+2*i)/4]++;
    }
    if(ticks==3) {
        if(which==userfault)errors=1;
        if(which==misread || which==blip)gm[gmOffset(0x1f841)/4]=0;
        if(which==hotSoc)cap=5;
        if(which==cancelledHigh)cancel=true;
        if(which==shutdown)state=4;
        if(which==deny)denied=true;
    }
    if(which==blip && ticks==9) {assert(r.active && r.sampleErrors==3);gm[gmOffset(0x1f841)/4]=selectors;}
    if(which==startedAgain) {
        // Off and on again under a high clock, as after a sleep of the phone: the boot level and counters from 0, and no word of an error.
        static size_t before;
        if(ticks==6) {
            assert(r.level==13);
            before=sent.size();
            ++gmuStarts;
            for(unsigned i=0;i<4;i++)gm[gmOffset(0x1f844+2*i)/4]=0;
        }
        if(ticks==7)assert(sent.size()==before+1 && sent.back()==2 && r.level==2 && !r.sampleErrors);
        if(ticks==20) {assert(r.level==1 && !r.error && !r.sampleErrors);cancel=true;}
    }
    // A page fault of an app and a few bad looks at the counters end nothing.
    if((which==blip || which==userfault) && ticks==20) {assert(r.active && !r.error);cancel=true;}
    if(which==hotSoc) {assert(ticks<5 || r.level<=5);if(ticks==20)cancel=true;}
    busy=ticks<5 || which==hotSoc?100:0;
    pass(n);
}
// Work comes, stays and goes: up at once, down only after 200 ms, no nap with a finger down.
static void fastTick() {
    PongFreqStatus r; pong_gpu_freq_snapshot(&r);
    assert(r.active && r.level && r.level==pong_gpu_hfi_index());
    static unsigned before,high;
    if(ticks==1) {busy=0;naps=0;}
    if(ticks==40) {assert(r.level==1 && naps);before=naps;busy=100;pong_quiet_ring(PongQuietGpu);}
    if(ticks==42)assert(r.level==13);
    if(ticks==43)busy=30;
    if(ticks==60)assert(r.level==13);                   // still within the 200 ms
    if(ticks==80) {
        for(high=1;PongAdrenoPowerLevels[13-high].hz/1000000*45<900*30;)high++;
        assert(r.level==high && high>1 && high<13 && naps==before);
        busy=0;pong_gpu_touch_at=elapsed*1000;
    }
    if(ticks>80 && ticks<120)pong_gpu_touch_at=elapsed*1000;
    if(ticks==119)assert(r.level==1 && naps==before);
    if(ticks==170) {assert(naps>before);cancel=true;}
}
static void reset(Scenario test) {
    gmu={};which=test;cap=13;pong_gpu_rule=0;
    state=5;cancel=denied=false;errors=ticks=0;sent.clear();
    elapsed=0;versionOK=which!=wrongfw;root=true;
    memset(gm,0,sizeof gm);memset(gic,0,sizeof gic);
    gmu.io.write32=writeReg;gmu.io.barrier=healthy;gmu.io.platform_ready=healthy;gmu.io.now_us=clockUs;
    gmu.io.wait_us=waitUs;gmu.io.read32=readReg;
    gmu.power_started=gmu.gpu_held=1;
    assert(!PongAdrenoHfiInitializeStopped(&gmu.hfi,shared,sizeof shared,0x60002000,nullptr,notify));
}
static void fixture() {
    static uint8_t db[0x20000];
    auto le=[](uint8_t *p,unsigned n,unsigned v){while(n--){*p++=v;v>>=8;}};
    le(db,4,1);le(db+4,4,0xc0330db);
    const char *names[]={"gfx.lvl","mx.lvl","cx.lvl","SH0","MC0","ACV","CN0"};
    for(unsigned n=0;n<2;n++) {
        auto e=db+8+16*n;
        le(e,2,n?5:3);le(e+2,2,n?72:0);le(e+4,2,256);le(e+6,2,n?4:3);
    }
    const uint16_t gx[]={0,48,56,64,80,96,128,144,192,224,256,320,384,416};
    const uint16_t mx[]={0,48,64,128,192,256,320,384};
    const uint16_t cx[]={0,48,64,128,192,256,320,384,416};
    for(unsigned i=0;i<7;i++) {
        auto r=db+144+24*i,a=db+400+i*32;
        strcpy((char*)r,names[i]);le(r+16,4,(i<3?0x30000:0x50000)+4*i);
        le(r+20,2,i<3?32:8);le(r+22,2,i*32);
        if(i==0)memcpy(a,gx,sizeof gx);
        else if(i==1)memcpy(a,mx,sizeof mx);
        else if(i==2)memcpy(a,cx,sizeof cx);
        else {le(a,4,1000000);le(a+4,2,4);a[6]=i==3;}
    }
    assert(!PongAdrenoReadPowerInputs(db,sizeof db,0x07030002,&inputs));
    for(unsigned level=0;level<13;level++) {
        assert(!PongAdrenoBuildPowerTables(&inputs,level,&power));
        assert(power.gpu_index==13-level && power.bus_index==PongAdrenoPowerLevels[level].bus);
        unsigned x=13-level;
        uint32_t arc=power.performance[2+3*x];
        assert((arc&255)==x && (arc>>16)==gx[x]);
        unsigned m=0,c=0;
        while(m<7 && mx[m]<gx[x])m++;
        while(cx[c]<PongAdrenoPowerLevels[level].cx_level)c++;
        assert(((arc>>8)&255)==m && power.performance[3+3*x]==c);
        assert(power.performance[4+3*x]==PongAdrenoPowerLevels[level].hz/1000);
    }
    assert(!PongAdrenoBuildPowerTables(&inputs,11,&power));
    assert(PongAdrenoScaleReady(&inputs,&power));
    auto bw=power.bandwidth;
    assert(bw[0]==12 && bw[1]==1 && bw[2]==3 && bw[3]==1 && bw[4]==5);
    assert(bw[11]==0x40000000 && bw[17]==0x60000001);
    for(unsigned i=0;i<12;i++) {
        unsigned rate=PongAdrenoDdrBandwidth[i];
        assert(bw[31+8*i]==(i?(0x60000000|(rate/4000)):0x40000000));
        assert(bw[32+8*i]==(i?(0x20000000|(rate/1000)):0));
        assert(bw[33+8*i]==(i?0x60000008:0x40000000));
    }
    for(auto &v:power.bandwidth){v^=1;assert(!PongAdrenoScaleReady(&inputs,&power));v^=1;}
    for(auto &v:power.performance){v^=1;assert(!PongAdrenoScaleReady(&inputs,&power));v^=1;}
    auto limited=inputs;limited.gfx.bytes=12;
    PongPowerTables safe;
    assert(!PongAdrenoBuildPowerTables(&limited,11,&safe));
    assert(safe.performance[0]==3 && safe.performance[10]==285000 && safe.gpu_index==2 && safe.bus_index==2);
    for(unsigned i=11;i<50;i++)assert(!safe.performance[i]);
    assert(!PongAdrenoScaleReady(&limited,&safe));
    limited.gfx.bytes=4;assert(PongAdrenoBuildPowerTables(&limited,11,&safe)==PongPowerRailRange);
    puts("PASS governor: synthetic cmd-db, 13 OPP/ARC/CX rows, capped MX, 12 BCM rows, 217 word changes, 285-only fallback, missing boot corner refused");
}
// The rules alone, without the worker.
static void rules() {
    for(unsigned rule:{0u,45u}) {
        PongGovernor g={};PongFreqStatus r={};PongSample s={};
        g.fast=rule;r.level=1;r.pin=-1;s.us=1000;g.prev=s;
        const unsigned us=rule?8000:32000;
        auto step=[&](unsigned percent,unsigned limited=0) {
            s.us+=us;s.busy+=us/10*192*percent/100;s.limit[0]+=limited;
            const unsigned to=g.next(s,r);
            if(to)r.level=to;
            return to;
        };
        auto needs=[&](unsigned percent) {      // lowest clock that this load fills to at most 45 %
            const unsigned mhz=PongAdrenoPowerLevels[13-r.level].hz/1000000;
            unsigned to=1;
            while(to<13 && PongAdrenoPowerLevels[13-to].hz/1000000*rule<mhz*percent)to++;
            return to;
        };
        for(unsigned i=0;i<9;i++)assert(step(0)==1);
        if(!rule) {
            assert(step(80)==5 && step(40)==7 && step(20)==7 && step(20)==7);
            for(unsigned i=1;i<=12;i++)assert(step(0)==7-2*(i/4));
        } else {
            unsigned to=needs(60);assert(to>1 && to<13 && step(60)==to);
            assert(step(90)==13);
            const unsigned some=needs(30);assert(some>1 && some<13);
            for(unsigned i=1;i<25;i++)assert(step(i==5?30:1)==13);
            assert(step(1)==some);                              // to what the fullest window of the last 200 ms needed
            for(unsigned i=1;i<25;i++)assert(step(1)==some);
            assert(step(1)==1);
        }
        r.pin=9;assert(step(0)==9 && step(100)==9);
        assert(step(50,1)==1 && r.hold_ms==2000 && r.reason==1);    // the throttle beats the pin, for 2 s
        for(unsigned i=1;i<2000000/us;i++)assert(step(50)==1);
        while(r.hold_ms)step(50);
        assert(r.level==9);r.pin=-1;
        s.us+=1000001;assert(!g.next(s,r));                         // too long ago: the counters may have wrapped
        s.us+=999;assert(!g.next(s,r));
        s.us+=us;s.busy+=us*22;assert(!g.next(s,r));                // more ticks than time
        assert(step(0));
    }
    puts("PASS governor: both rules, pin, throttle for 2 s, refused samples");
}
int main() {
    fixture();
    rules();
    assert(pong_gpu_pin(2)==ENXIO);
    for(unsigned number=0;number<Scenarios;number++) {
        const auto test=Scenario(number);
        reset(test);
        if(test==badinput)power.bandwidth[74]^=1;
        scale();
        if(test==badinput)power.bandwidth[74]^=1;
        PongFreqStatus r; pong_gpu_freq_snapshot(&r);
        assert(!r.active && setPin(13)==ENXIO && r.pin==-1);
        if(test==wrongfw || test==badinput)assert(sent.empty() && r.error==1 && r.level==2);
        else if(test==probe)assert(sent.size()==1 && r.level==2 && r.error==3);
        else if(test==stall || test==corrupt)assert(sent.size()==3 && r.rollback==2 && r.level==0);
        else if(test==shutdown)assert(sent.size()==3 && r.level==0 && !r.rollback);
        else if(test==misread || test==deny)assert(r.error==PongFreqSample && r.sampleErrors==8 && sent.back()==2 && r.level==2 && r.rollback==1);
        else assert(sent.back()==2 && r.level==2 && r.rollback==1);
        if(test==normal)assert(r.up>=14 && r.down>=6);
        if(test==late)assert(r.skipped==1);
    }
    reset(normal);
    pong_gpu_rule=45;fast=true;
    scale();
    fast=false;
    puts("PASS governor, 8 ms rule: naps when idle, 900 MHz in one step, down after 200 ms to what the load needs, no nap under a finger");
    puts("PASS governor, 32 ms rule: sysctl permission, ranges and readbacks, worker admission, rise/idle, pins, throttle, heat, cancellation, an app's fault, lost samples, a GMU that was off and 19 peer schedules");
    reset(normal);
    for(unsigned i=0;i<9000;i++)assert(!PongAdrenoGmuVotePerfLevel(&gmu,i%13+1,0));
    for(auto i:{0u,14u,65535u,~0u})assert(PongAdrenoGmuVotePerfLevel(&gmu,i,0)==PongGpuArgument);
    assert(sent.size()==9000);
    PongGovernor policy={};PongFreqStatus r={};r.pin=13;r.level=13;
    policy.prev={10,0xffffff00,{0,0,0},0xffff0000,0,true};
    for(unsigned i=1;i<=2;i++){
        auto s=policy.prev;s.us+=32000;s.busy+=614400;s.cycles+=500*32000;
        assert(policy.next(s,r)==(i==1?13:1));
        assert(r.busy==100 && r.measured==500);
    }
    assert(r.reason==32 && policy.next(policy.prev,r)==0);
    puts("PASS governor: 9000 paired blocking HFI votes, queue and sequence wraps, XO/CP rollover, effective shortfall and invalid time");
}
