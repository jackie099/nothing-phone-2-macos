// The GPU without power and back (PongGpuPark.inc): the whole platform file as it is, with the real GMU, HFI, clock and SMMU code, on the
// model in phone.h. Every scenario runs in a process of its own, forked from a GPU that has just been started.
#include "phone.h"
#include "../Adsp/PongQuiet.h"
#include <functional>
#include <initializer_list>
#include <set>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "platform.cpp"      // PongAdrenoPlatform.cpp

Phone phone;
#define CHECK(x) do {if(!(x)) {char line[300];snprintf(line,sizeof line,"%s:%d: %s |",__FILE__,__LINE__,#x);phone.die(line);}} while(0)

// ---- the kernel ----
static bool loud;
void IOLog(const char *format,...)
{
    char line[512];
    va_list list;
    va_start(list,format);
    vsnprintf(line,sizeof line,format,list);
    va_end(list);
    std::lock_guard<std::recursive_mutex> hold(phone.lock);
    phone.log+=line;
    if(loud)fputs(line,stderr);
}
// Each thread has a time of its own, or one that waits would use up the time-outs of the others.
static __thread uint64_t clockUs;
uint64_t park_now() {return ++clockUs;}
void park_wait(uint64_t us) {clockUs+=us;}
static bool threads;            // the scenario with real ones
void IOSleep(unsigned ms) {park_wait(ms*1000);if(threads)usleep(200);}
static __thread uintptr_t lent;
uintptr_t current_thread() {return lent ? lent : uintptr_t(pthread_self());}
extern "C" int get_preemption_level(void) {return 0;}
void *kernel_task=&phone;
ParkBuffer *ParkBuffer::inTaskWithOptions(void *,unsigned,size_t bytes,size_t alignment)
{
    static uint64_t next=0x900000000;
    auto *b=new ParkBuffer{nullptr,next,bytes};
    next+=(bytes+0xffff)&~uint64_t(0xffff);
    if(posix_memalign(&b->cpu,alignment,bytes))abort();
    return b;
}
IOLock *IOLockAlloc() {auto *l=new IOLock{};pthread_mutex_init(&l->mutex,nullptr);pthread_cond_init(&l->changed,nullptr);return l;}
void IOLockLock(IOLock *l) {CHECK(l && !pthread_mutex_lock(&l->mutex));}
void IOLockUnlock(IOLock *l) {CHECK(!pthread_mutex_unlock(&l->mutex));}
static unsigned &wakes(IOLock *l,const void *event)
{
    for(auto &s:l->seen)if(!s.event || s.event==event) {s.event=event;return s.wakes;}
    abort();
}
void IOLockWakeup(IOLock *l,void *event,bool) {++wakes(l,event);pthread_cond_broadcast(&l->changed);}
int IOLockSleepDeadline(IOLock *l,void *event,uint64_t deadline,uint32_t)
{
    for(const unsigned before=wakes(l,event);wakes(l,event)==before;) {
        const uint64_t t=mach_absolute_time();
        if(deadline && t>=deadline)return THREAD_TIMED_OUT;
        timespec end;
        clock_gettime(CLOCK_REALTIME,&end);
        end.tv_nsec+=2000000;       // looks again every 2 ms
        if(end.tv_nsec>=1000000000) {end.tv_nsec-=1000000000;++end.tv_sec;}
        pthread_cond_timedwait(&l->changed,&l->mutex,&end);
    }
    return THREAD_AWAKENED;
}
static unsigned tell=1;     // the boot argument pong-gpu-ifpc
extern "C" boolean_t PE_parse_boot_argn(const char *name,void *value,int)
{
    if(strcmp(name,"pong-gpu-ifpc"))return 0;
    memcpy(value,&tell,sizeof tell);
    return 1;
}

// ---- the registers ----
extern "C" int pong_gpu_ld32(uintptr_t at,uint32_t *v) {return phone.access(at,v,false);}
extern "C" int pong_gpu_st32(uintptr_t at,uint32_t v) {return phone.access(at,&v,true);}
extern "C" int pong_gpu_ld64(uintptr_t at,uint64_t *v)
{
    uint32_t lo=0,hi=0;
    if(phone.access(at,&lo,false) || phone.access(at+4,&hi,false))return 1;
    *v=uint64_t(hi)<<32|lo;
    return 0;
}
extern "C" int pong_gpu_st64(uintptr_t at,uint64_t v)
{
    uint32_t lo=uint32_t(v),hi=uint32_t(v>>32);
    return phone.access(at,&lo,true) || phone.access(at+4,&hi,true);
}

// ---- the rest of the driver ----
extern "C" {
volatile uint64_t native_adreno_fence_wake[8];
unsigned pong_heat_gpu_cap(void) {return 13;}
unsigned pong_quiet_seen(unsigned) {return 0;}
void pong_quiet_nap(unsigned,unsigned,unsigned) {}
void pong_quiet_ring(unsigned) {}
const char *pong_cp_may_sleep(void) {return nullptr;}
static bool slots;
bool pong_adsp_take_tcs(void) {if(phone.fails(SlotsTaken))return false;CHECK(!slots);slots=true;return true;}
void pong_adsp_drop_tcs(void) {CHECK(slots);slots=false;}
uint64_t bank_now() {return park_now();}
bool bank_first(const ArmSmmu4KIo *);
uint64_t bank_table();
extern const uint8_t PongAdrenoZapMdt[]={0};
extern const size_t PongAdrenoZapMdtBytes=1;
PongZapStatus PongAdrenoPlanZap(const uint8_t *,size_t,PongZapPlan *p)
{
    *p={1,2,2236,2236,0,PongZapReservedBytes,0,3896,0};
    return PongZapStatus(0);
}
}
// The service lock: who holds it, and what they were told at the end
static IOLock *service=IOLockAlloc();
static uintptr_t holder;
static unsigned resumed;
extern "C" bool native_adreno_hold(uint32_t)
{
    if(phone.fails(LockBusy))return false;
    IOLockLock(service);
    CHECK(!holder);
    holder=current_thread();
    return true;
}
extern "C" void native_adreno_release(bool again)
{
    CHECK(holder==current_thread());
    if(again && pong_gpu_state()==5) {
        // NativeAdrenoSubmit::resumed(): the kernel's table in TTBR0. The clients' next jobs bring their own.
        if(smmu_write64(nullptr,Phone::bank(0)+0x20,bank_table()|2ull<<48))pong_gpu_held_failed();
        else ++resumed;
    }
    holder=0;
    IOLockUnlock(service);
}

// The CP: a few registers of GX that only a start writes, and a first job through the GPU's own bank
static constexpr uint32_t IntMask=0x38;      // RBBM_INT_0_MASK
static PongCpOps cpOps;
static bool cpOpen;             // its interrupt handler may run
static constexpr uint32_t cpWords[][2]={{0x800,0x1000},{0x801,1},{0x82a,2},{0xc02,0x30000}};
static bool startCp(PongGpuGmuDevice *g)
{
    PongGpuPowerResult r={};
    if(PongAdrenoGmuHoldGpu(g,&r) || phone.fails(CpFails))return failed("FAIL CP start");
    CHECK(phone.route(0)==0 && phone.route(0x401)==0);
    for(auto &w:cpWords)if(cpOps.registers.write32(nullptr,w[0],w[1]))return false;
    if(cpOps.registers.write32(nullptr,0x807,4))return false;
    cpOpen=true;
    return !cpOps.registers.write32(nullptr,IntMask,0xff);
}
IOReturn PongAdrenoCpPrepare(const PongCpOps *ops) {cpOps=*ops;return bank_first(&ops->smmu) ? 0 : 1;}
IOReturn PongAdrenoCpStart(PongGpuGmuDevice *g) {phone.irq=true;return startCp(g) ? 0 : 1;}
IOReturn PongAdrenoCpPublishOffscreen() {return 0;}
bool PongAdrenoCpQuiesce() {return false;}
bool PongAdrenoCpStopContext() {return false;}
bool PongAdrenoCpPark()
{
    if(phone.fails(CpBusy))return failed("FAIL park CP at work");
    if(cpOps.registers.write32(nullptr,IntMask,0))return false;
    cpOpen=false;
    return true;
}
bool PongAdrenoCpUnpark() {cpOpen=true;return !cpOps.registers.write32(nullptr,IntMask,0xff);}
void PongAdrenoCpPassIrq(bool on) {phone.irq=on;}
bool PongAdrenoCpResume(PongGpuGmuDevice *g) {return startCp(g);}

uint32_t *mailbox() {return reinterpret_cast<uint32_t *>(hfi.cpu);}
uint64_t firstTable() {return tables.pa;}

// ---- what has to hold ----
// The power table, as tests/gpu/sleep/start.c has it
static void le(uint8_t *p,unsigned n,unsigned v) {for(unsigned i=0;i<n;i++)p[i]=uint8_t(v>>(8*i));}
static void commandDb()
{
    static const char *const names[]={"gfx.lvl","mx.lvl","cx.lvl","SH0","MC0","ACV","CN0"};
    phone.db.resize(0x20000/4);
    auto *b=reinterpret_cast<uint8_t *>(phone.db.data());
    le(b,4,1);le(b+4,4,0x0c0330db);
    for(unsigned i=0;i<2;i++) {
        uint8_t *r=b+8+16*i;
        le(r,2,i ? 5 : 3);le(r+2,2,i ? 72 : 0);le(r+4,2,256);le(r+6,2,i ? 4 : 3);
    }
    for(unsigned i=0;i<7;i++) {
        uint8_t *row=b+144+24*i,*aux=b+400+i*32;
        memcpy(row,names[i],strlen(names[i]));
        le(row+16,4,(i<3 ? Phone::Arc : 0x50000)+4*i);
        le(row+20,2,i<3 ? 28 : 8);le(row+22,2,32*i);
        if(i<3)for(unsigned n=0;n<14;n++)le(aux+2*n,2,Phone::corner(n));
        else {le(aux,4,1000000);le(aux+4,2,4);}
    }
}
// How IFPC stands: the GMU not told; told and GX may sleep; told and GX held; told and refused
enum Ifpc {Untold,Sleeps,Held,Refused};
static uint32_t scr0;
static constexpr uint32_t acr=0x5000004;     // what the firmware left in the SMMU's sACR
static bool start(Ifpc ifpcWanted)
{
    tell=ifpcWanted!=Untold;
    commandDb();
    phone.firmware=reinterpret_cast<const uint32_t *>(PongAdrenoGmuFirmware);
    phone.gpu[(0x90000+0x905c)/4]=0x22f001;
    phone.cc(0x9108)=1;
    phone.reg(GEN7_GMU_CM3_SYSRESET)=1;
    phone.mmu(0)=0x2f0001;phone.mmu(0x10)=acr;
    phone.gcc[0x62018/4]=1;
    phone.noIfpc=ifpcWanted==Refused;
    if(!preflight())return false;
    phone.needed=Phone::corner(power.performance[54]&255);
    CHECK(phone.needed>phone.floor);
    if(!bringup())return false;
    __atomic_store_n(&state,5u,__ATOMIC_RELEASE);
    scr0=phone.mmu(0);
    return startCounters() && (ifpcWanted!=Sleeps || !pong_gpu_ifpc_set(1));
}

static constexpr uintptr_t Parker=1,Client=2;
struct As {const uintptr_t before=lent;explicit As(uintptr_t who) {lent=who;} ~As() {lent=before;}};

// Everybody who might come by. While the GPU is parked or lost, not one register of its may be touched.
static void visit()
{
    const As someone(Client);
    const unsigned before=phone.accesses;
    char text[1024];
    uint32_t v;uint64_t v64;
    for(unsigned w=0;w<PongGpuWindowCount;w++)CHECK(gpu_read(nullptr,w,0,&v) && gpu_write(nullptr,w,0,0));
    CHECK(cp_read(nullptr,0x807,&v) && cp_write(nullptr,0x807,8) && cp_write(nullptr,0x800,8) && cp_read(nullptr,0x1f8d0,&v));
    CHECK(smmu_read(nullptr,0,&v) && smmu_write(nullptr,0,0) && smmu_read64(nullptr,Phone::bank(0)+0x20,&v64) && smmu_write64(nullptr,Phone::bank(0)+0x20,0));
    CHECK(clock_read(nullptr,PongClockGpucc,0x9108,&v) && clock_write(nullptr,PongClockGpucc,0x9108,1));
    CHECK(!live() && !cx_live() && !gx_live() && healthy(nullptr) && !pong_gpu_held_power());
    CHECK(pong_gpu_ifpc_text(text,sizeof text)>0 && pong_gpu_ifpc_set(1) && pong_gpu_ifpc_set(0));
    CHECK(!pong_gx_enter(0) && !pong_cx_enter(0) && !pong_dbg_gx_enter(true) && !pong_dbg_gx_enter(false));
    if(!failure())CHECK(readCounter(windows[PongGpuGmu],gmOffset(0x1f840),v) && !rd(windows[PongGpuGmu],0));
    if(!failure())wr(windows[PongGpuGmu],0,1);
    CHECK(!PongVoteGuard().held || pong_gpu_state()==4);     // the governor and its votes
    CHECK(pong_gpu_park_text(text,sizeof text)>0);
    CHECK(phone.accesses==before);
}
static const uint32_t &core(uint32_t w) {return phone.gpu[w];}
static void runs(Ifpc how)
{
    const As someone(Client);
    CHECK(pong_gpu_state()==5 && park.state==ParkRuns && !gpuGate.shut() && !gpuGate.word && !holder && !resetOwner && !ifpc.barred);
    CHECK(phone.running && phone.irq && cpOpen && phone.mx>=phone.needed && phone.cxVote>=phone.needed && !slots);
    CHECK(ifpc.free()==(how==Sleeps) && gmu.ifpc==(how==Untold ? 0 : how==Refused ? 3 : 2));
    CHECK(phone.route(0)==0 && phone.route(1)==0 && phone.route(5)==1 && (phone.mmu(Phone::bank(0)+0x20)&~4095u)==uint32_t(bank_table()));
    CHECK(phone.mmu(0)==scr0 && phone.mmu(0x10)==acr && pong_gpu_held_power());
    const unsigned gx=pong_gx_enter(0x800);
    CHECK(gx && phone.gx);
    for(auto &w:cpWords)CHECK(core(w[0])==w[1]);
    CHECK(core(IntMask)==0xff && !core(0x3c45));
    // The governor's next vote, and its counters
    CHECK(!PongAdrenoGmuVotePerfLevel(&gmu,13,0) && !PongAdrenoGmuVotePerfLevel(&gmu,2,0));
    CHECK(core(0x1f840)==1 && core(0x1f841)==selectors);
    pong_gx_leave(gx);
    CHECK(cp_write(nullptr,0x807,12)==0);
}
static void off()
{
    CHECK(pong_gpu_state()==5 && park.state==ParkOff && !phone.cx && !phone.gx && !phone.running && !phone.irq && gpuGate.shut() && holder==Parker);
    CHECK(!(park.status>>31) && !(park.gx>>31) && resetOwner==2);
    visit();
}
static void lost()
{
    CHECK(pong_gpu_state()==4 && park.state==ParkLost && gpuGate.shut() && !holder && !phone.irq && park.step && !slots);
    visit();
    CHECK(pong_gpu_park(1,10)==1 && pong_gpu_park(0,10)==0);
}
static void down() {const As parker(Parker);park_down(500);}
static void back() {const As parker(Parker);park_up();}


// ---- what may go wrong ----
enum End {
    AsBefore,   // the GPU never went off
    Goes,       // it goes off all the same, and comes back
    Returns,    // it was already half off and is started again at once
    Again,      // comes back, with another try if the trouble is over then
    Gone,       // does not come back
};
struct Case {
    const char *name;Trouble trouble;unsigned id;bool up;
    End end;            // with the trouble for as long as this way takes
    End once;           // up only: with the trouble at the first try
    int told=0;         // 1: only where the GMU knows of IFPC, -1: only where it does not
};
static const Case cases[]={
    {"somebody has the driver's lock",LockBusy,0,false,AsBefore,AsBefore},
    {"the governor does not let go",GovernorBusy,0,false,AsBefore,AsBefore},
    {"somebody is at the registers",GateBusy,0,false,AsBefore,AsBefore},
    {"the CP is at work",CpBusy,0,false,AsBefore,AsBefore},
    {"the GMU is at work",GmuBusy,0,false,AsBefore,AsBefore},
    {"no answer to the first halt of the bus",HaltStuck,1,false,AsBefore,AsBefore},
    {"no answer to the second halt of the bus",HaltStuck,2,false,AsBefore,AsBefore},
    {"GX does not go to sleep",StaysUp,0,false,Goes,Goes,1},
    {"the GMU's votes do not end",VotesBusy,0,false,Goes,Goes},
    {"no answer to PREPARE_SLUMBER",Silent,33,false,Goes,Goes},
    {"PREPARE_SLUMBER refused",Refuses,33,false,Goes,Goes},
    {"the RSC does not go to sleep",RscNoSleep,0,false,Goes,Goes},
    {"GX stays on",GxStaysOn,0,false,Goes,Goes,-1},
    {"CX stays on",CxStaysOn,0,false,Returns,Returns},
    {"the voting slots are taken, down",SlotsTaken,0,false,Goes,Goes},
    {"the RPMh does not answer, down",ArcStuck,0,false,Gone,Gone},
    {"the voting slots are taken, up",SlotsTaken,0,true,Gone,Again},
    {"the RPMh does not answer, up",ArcStuck,0,true,Gone,Gone},
    {"CX does not come on",CxStaysOff,0,true,Gone,Again},
    {"a clock does not start",BranchStuck,0,true,Gone,Again},
    {"a clock's source does not switch",RootStuck,0,true,Gone,Again},
    {"the TLB does not empty",TlbStuck,0,true,Gone,Again},
    {"a route is not taken",RouteStuck,0,true,Gone,Again},
    {"the RSC does not wake",RscNoWake,0,true,Again,Again},
    {"the GMU does not start",NoBoot,0,true,Gone,Again},
    {"the GMU's mailbox does not start",NoHfi,0,true,Gone,Again},
    {"no answer to PERF_TABLE",Silent,4,true,Gone,Again},
    {"no answer to BW_TABLE",Silent,3,true,Gone,Again},
    {"no answer to FEATURE_CTRL",Silent,11,true,Gone,Again,1},
    {"no answer to CORE_FW_START",Silent,14,true,Gone,Again},
    {"no answer to the first vote",Silent,30,true,Gone,Again},
    {"no answer to START",Silent,10,true,Gone,Again},
    {"PERF_TABLE refused",Refuses,4,true,Gone,Again},
    {"the first vote refused",Refuses,30,true,Gone,Again},
    {"START refused",Refuses,10,true,Gone,Again},
    {"no answer to OOB_GPU",NoOob,0,true,Gone,Again},
    {"the CP does not start",CpFails,0,true,Gone,Again},
};
static void arm(const Case &c,bool once)
{
    phone.trouble=c.trouble;phone.id=c.id;
    static unsigned first;
    // With all of it lost the first try fails by itself: the RSC does not wake without its program.
    first=park.retries+(phone.memory==LosesAll);
    phone.over=once ? [] {return park.retries>first;} : nullptr;
    if(c.trouble==GovernorBusy)resetOwner=1;
    if(c.trouble==GateBusy) {const As someone(Client);CHECK(gpuGate.enter(me()));}
}
static void disarm(const Case &c)
{
    CHECK(phone.hits || c.trouble==GovernorBusy || c.trouble==GateBusy);
    phone.trouble=NoTrouble;
    if(c.trouble==GovernorBusy)resetOwner=0;
    if(c.trouble==GateBusy) {const As someone(Client);gpuGate.leave(me());}
}
static void cycle(Ifpc how)
{
    const unsigned went=park.runs,came=resumed;
    down();off();
    CHECK(phone.mx==phone.floor && phone.cxVote==phone.floor && !phone.gmuVotes && park.runs==went+1);
    back();runs(how);
    CHECK(resumed==came+1);
}
static void tryCase(const Case &c,Ifpc how,Remains memory,bool once)
{
    phone.memory=memory;
    const unsigned starts=phone.starts;
    if(!c.up) {
        arm(c,false);
        down();
        disarm(c);
        if(c.end==AsBefore || c.end==Returns) {
            CHECK((phone.starts==starts)==(c.end==AsBefore) && park.failures==1 && !park.runs && park.step);
            runs(how);
            cycle(how);
            return;
        }
        off();
        CHECK(park.step && (c.trouble==RscNoSleep || !phone.gmuVotes));
        back();
        if(c.end==Gone)return lost();
        runs(how);
        cycle(how);
        return;
    }
    down();off();
    arm(c,once);
    back();
    disarm(c);
    if((once ? c.once : c.end)==Gone) {CHECK(!phone.running && park.failures==1);return lost();}
    CHECK(park.retries && park.step);
    runs(how);
    cycle(how);
}

// One access after the other is refused by the bus. Nobody can tell then how things stand, and nothing may be touched any more.
static void refused(unsigned access)
{
    phone.trouble=BusError;phone.id=phone.accesses+access;
    down();
    if(park.state==ParkOff)back();
    CHECK(phone.hits==1 && park.state!=ParkGoing && park.state!=ParkComing && !slots);
    if(!failure()) {CHECK(park.retries==1);return runs(Sleeps);}       // the counters' own stores: tried again
    if(park.state==ParkLost)return lost();
    CHECK(park.state==ParkRuns && !holder && !resetOwner && !gpuGate.shut());
    const unsigned before=phone.accesses;
    CHECK(!pong_gpu_held_power() && healthy(nullptr) && !live() && phone.accesses==before);
}

// With the real thread, the locks and everybody around: whoever comes with the driver's lock waits, and never meets a GPU that is off.
static bool finished;
static void crowd()
{
    threads=true;
    pthread_t all[4];
    auto run=[](void (*look)()) {
        pthread_t t;
        CHECK(!pthread_create(&t,nullptr,[](void *f) -> void * {
            while(!__atomic_load_n(&finished,__ATOMIC_ACQUIRE)) {reinterpret_cast<void (*)()>(f)();usleep(50);}
            return nullptr;
        },reinterpret_cast<void *>(look)));
        return t;
    };
    static unsigned jobs,votes;
    all[0]=run([] {
        uint32_t v=0;
        IOLockLock(service);
        const unsigned right=pong_gx_enter(0x800);
        CHECK(right && !cp_read(nullptr,0x800,&v) && v==0x1000 && !cp_write(nullptr,0x807,4));
        CHECK(!smmu_read(nullptr,Phone::bank(0)+0x20,&v));
        pong_gx_leave(right);
        ++jobs;
        IOLockUnlock(service);
    });
    all[1]=run([] {
        const PongVoteGuard vote;
        if(vote.held) {CHECK(!PongAdrenoGmuVotePerfLevel(&gmu,votes%2 ? 9 : 2,0));++votes;}
    });
    all[2]=run([] {char text[1024];CHECK(pong_gpu_ifpc_text(text,sizeof text)>0 && pong_gpu_park_text(text,sizeof text)>0);});
    all[3]=run([] {
        uint32_t v=0;
        (void)gpu_read(nullptr,PongGpuGmu,gmOffset(IfpcGxStatus),&v);
        if(const unsigned right=pong_dbg_gx_enter(false)) {(void)rd(windows[PongGpuGmu],gmOffset(IfpcGxStatus));pong_dbg_gx_leave(right);}
        (void)smmu_read(nullptr,0,&v);
    });
    for(unsigned i=0;i<30;i++) {
        phone.memory=Remains(i%3);
        CHECK(!pong_gpu_park(1,500) && park.state==ParkOff && !pong_gpu_park(1,500) && park.state==ParkOff);
        const unsigned done=jobs;
        usleep(1000);
        CHECK(jobs==done);
        CHECK(!pong_gpu_park(0,100) && park.state==ParkRuns && !pong_gpu_park(0,100));
    }
    auto wait=[](unsigned state) {
        for(unsigned i=0;__atomic_load_n(&park.state,__ATOMIC_ACQUIRE)!=state || park.answered!=park.asked;i++) {CHECK(i<5000);usleep(1000);}
    };
    // For a while only
    CHECK(!pong_gpu_park_for(500,20) && park.state==ParkOff);
    wait(ParkRuns);
    // The wake comes while it still goes down, and does not wait
    pthread_t late;
    CHECK(!pthread_create(&late,nullptr,[](void *) -> void * {(void)pong_gpu_park(1,500);return nullptr;},nullptr));
    usleep(100);
    CHECK(!pong_gpu_park(0,0));
    pthread_join(late,nullptr);
    CHECK(!pong_gpu_park(0,0));
    wait(ParkRuns);
    __atomic_store_n(&finished,true,__ATOMIC_RELEASE);
    for(auto t:all)pthread_join(t,nullptr);
    CHECK(jobs>30 && votes && park.runs>=31 && !park.failures);
    runs(Sleeps);
}

// ---- one process each ----
static unsigned wrong,count;
static const char *only;
static bool quick;
static void apart(const char *name,const char *more,const std::function<void()> &body)
{
    if((only && strcmp(only,name)) || (quick && wrong))return;
    fflush(stdout);
    const pid_t child=fork();
    if(!child) {alarm(60);body();_exit(0);}
    int status=0;
    waitpid(child,&status,0);
    ++count;
    if(status) {++wrong;printf("FAILED (%x) %s, %s\n",status,name,more);}
}
int main(int n,char **words)
{
    // "quick" for mutants.py; anything else is the name of the only scenario to run, with the driver's messages
    quick=n>1 && !strcmp(words[1],"quick");
    if(n>1 && !quick) {only=words[1];loud=true;}
    static const char *const hows[]={"IFPC untold","IFPC on","IFPC off","IFPC refused"},*const memories[]={"registers kept","registers lost","all lost"};
    CHECK(pong_gpu_park(1,10)==1 && !pong_gpu_park(0,10) && !pong_gpu_park(0,0));
    pid_t parts[4];
    for(int h=0;h<4;h++) {
        if((parts[h]=fork()))continue;
        const Ifpc how=Ifpc(h);
        CHECK(start(how));
        runs(how);
        for(const Remains memory:{Keeps,Loses,LosesAll}) {
            char where[100];
            snprintf(where,sizeof where,"%s, %s",hows[h],memories[memory]);
            apart("twice",where,[&] {phone.memory=memory;cycle(how);CHECK(!!park.retries==(memory==LosesAll));cycle(how);CHECK(!park.forced && !park.failures);});
            for(const Case &c:cases) {
                if(c.told && (c.told>0)!=(how==Sleeps || how==Held))continue;
                apart(c.name,where,[&] {tryCase(c,how,memory,false);});
                if(c.up)apart((std::string(c.name)+" at first").c_str(),where,[&] {tryCase(c,how,memory,true);});
            }
        }
        if(how==Sleeps && !quick) {
            apart("a crowd",hows[h],[] {crowd();});
            // FEATURE_CTRL refused at the way back: it runs, but GX does not sleep any more
            apart("FEATURE_CTRL refused",hows[h],[] {down();off();phone.trouble=Refuses;phone.id=11;back();runs(Refused);});
            // Every register once, at its first and its last access of a whole round
            auto *shared=static_cast<uint32_t *>(mmap(nullptr,1<<22,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANON,-1,0));
            apart("a round that is written down",hows[h],[&] {
                std::vector<uint64_t> trace;
                phone.trace=&trace;
                down();back();
                phone.trace=nullptr;
                std::set<unsigned> chosen;
                std::set<uint64_t> seen;
                for(unsigned i=0;i<trace.size();i++)if(seen.insert(trace[i]).second)chosen.insert(i+1);
                seen.clear();
                for(size_t i=trace.size();i--;)if(seen.insert(trace[i]).second)chosen.insert(unsigned(i)+1);
                for(const unsigned i:chosen)shared[++shared[0]]=i;
            });
            CHECK(shared[0]>300);
            for(unsigned i=1;i<=shared[0];i++) {
                char which[40];
                snprintf(which,sizeof which,"access %u",shared[i]);
                apart("refused by the bus",which,[&] {refused(shared[i]);});
            }
        }
        printf("%s %s: %u scenarios, %u wrong\n",wrong ? "FAIL" : "PASS",hows[h],count,wrong);
        fflush(stdout);
        _exit(wrong!=0);
    }
    int any=0;
    for(const pid_t p:parts) {int status=0;waitpid(p,&status,0);any|=status;}
    return any ? 1 : 0;
}
