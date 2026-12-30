// The display clock with display sleep: real PongVsync.inc, PongVsync.h and PongDpu.h on the register model of test.cpp.
#define CLOCK
#define main regression
#include "test.cpp"
#undef main
#include <deque>
#include <random>
#include <functional>
#include <cstdlib>
using IOReturn=int;
static std::mt19937 rng(1);
static unsigned pick(unsigned n){return unsigned(rng()%n);}
#define need(x) do{if(!(x)){printf("FAIL line %d: %s  (us=%llu)\n",__LINE__,#x,(unsigned long long)us);show_state();abort();}}while(0)
static void show_state();
extern "C" {
unsigned kdebug_enable;void kernel_debug(uint32_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t){}
unsigned pong_display_blit_us;unsigned pong_display_now_ms(){return unsigned(us/1000);}
void pong_smp_line(const char *){}
int pong_rest;void pong_edge_prime_self(){}
void pong_vsync_note_vbl(void *,unsigned);
void pong_vsync_mark_state(void *,const OriginalLegacySwapRequest *,unsigned){}
}
static constexpr unsigned kRequestMasks=0x10,kRequestDropReasons=0x20,kIOPMPowerOn=2;
struct OriginalLegacyStateRequest {unsigned a,b,c,d,e;unsigned rest[8];};
struct IOTimerEventSource {uint64_t at=0;bool armed=false;IOReturn wakeAtTime(uint64_t t){at=t;armed=true;return 0;}};
struct Root {unsigned getPowerState(){return 4;}unsigned currentCapability(){return kIOPMPowerOn;}};
static Root rootDomain;static Root *getPMRootDomain(){return &rootDomain;}
static bool ml_at_interrupt_context(){return false;}
static bool ml_get_interrupts_enabled(){return true;}
static unsigned native_legacy_refresh_hz(){return PongVsync::rate(60);}
static unsigned published;
static void native_legacy_set_refresh_properties(void *){published=native_legacy_refresh_hz();}
static void native_legacy_vsync_observed(unsigned,unsigned){}
static void native_legacy_swap_stage(unsigned){}
static bool gPanelBlanked;
namespace PongSnap{constexpr unsigned Armed=2;static unsigned load(){return 0;}}
static uint64_t Never=~0ull;
// The world
static bool panelWanted=true;                     // macOS wants the display on
static uint64_t workerAt,submitAt=Never,wokeAt,lastShown,lastVbl;
static unsigned vblanks,frames,direct,copies,exact,skipped,longGaps;
static bool busy,drag,steady;                     // always a next frame, one per vblank, check spacing
static uint64_t period(){return 1000000/fps;}
static uint64_t lastEdge(uint64_t t){return (t*fps/1000000*1000000+fps-1)/fps;}
static uint64_t edgeAt(uint64_t i){return (i*1000000+fps-1)/fps;}
static uint64_t offEdge(uint64_t t){                // distance to the nearest refresh
    const uint64_t i=t*fps/1000000,a=edgeAt(i),b=edgeAt(i+1);
    return std::min(t>a?t-a:a-t,b>t?b-t:t-b);
}
static void notify();
static void native_legacy_vsync_notify(void *,uint64_t,uint64_t,uint64_t){notify();}
struct Base {virtual void on_swap_queued(){} unsigned char pad[0x2400]={};};
struct NativeLegacyDisplay:OSObject {
    NativeLegacyDisplay():pongClockOn(true),pongSuppliedRequest(false),pongStopping(false),pongEarly(false),pongStamp(0),pongRaw(0){}
    Base family;
    bool kicking=false,transferred=false,shadowValid=false,vsyncArmed=false,primary=true,logicalPM=true;
    IOTimerEventSource timer,*vsyncTimer=&timer,*fenceTimer=&timer;
    IOWorkLoop loop;IOMemoryMap *bootMapping=&boot;
    uint64_t vsyncNext=0,vsyncInterval=0;unsigned vsyncHz=0;
    std::deque<OriginalLegacySwapRequest *> queue;
    struct:PongSnap::Presented {int pitch;void invalidate(){}} pongPresented;
    IOWorkLoop *getWorkLoop(){return &loop;}
    unsigned getPowerState(){return 1;}unsigned currentCapability(){return 2;}unsigned getDesiredPowerState(){return 1;}
    int makeUsable(){return 0;}
    int applyStateRequest(void *,bool){return 0;}
    bool vsyncWanted()const{return true;}
    const OriginalLegacySwapRequest *pendingSwapRequest()const{return queue.empty()?nullptr:queue.front();}
    bool isValidated(const void *)const{return true;}
    uint64_t sinceValidated(const void *)const{return 100;}
    static uint64_t nowUs(){return us;}
    void noteScanTaken(const void *,void *){}
    void countFormat(unsigned){}
    static void native_legacy_transfer_observed(int,const void *,uint64_t){}
    bool viaDpu=false;
    void finishTransfer(const OriginalLegacySwapRequest *q,bool,uint64_t shown) {
        need(!queue.empty() && queue.front()==q);
        need(shown<=us && shown>=lastShown);
        need(shown>=wokeAt || !viaDpu);           // never a refresh from before the sleep
        if(viaDpu) {
            direct++;
            if(shown!=us || device_edge()) {      // the latest refresh of the panel
                const uint64_t e=lastEdge(us);
                need(us-shown<=period()+60 && ((shown+60>=e && shown<=e+60) || (us-e<60 && shown+period()+60>=e)));
                exact++;
            }
        }
        lastShown=shown;frames++;
        delete queue.front();queue.pop_front();
        PongVsync::counts.completed.add();
        transferred=false;
        if(busy && submitAt==Never)submitAt=us;
        armVsync();
    }
    static bool device_edge();
    void kickOnce() {
        const auto *q=pendingSwapRequest();
        if(!q)return;
        if(granted) {PongDpu::device.copied(false);skipped++;transferred=true;viaDpu=false;finishTransfer(q,false,us);return;}
        if(PongDpu::device.live() && show(turn++%3)) {
            viaDpu=true;pongCompleteDpu(q,&mem[0],100);viaDpu=false;return;
        }
        if(PongDpu::device.shown)PongDpu::device.stop(bootMapping);
        if(PongDpu::device.quarantine())return;
        setTime(us+2000);copies++;PongDpu::device.copied(true);
        transferred=true;finishTransfer(q,false,mach_absolute_time());
    }
    unsigned turn=0;
#define override
#include "PongVsync.inc"
#undef override
public:
    void go(){vsyncHz=native_legacy_refresh_hz();nanoseconds_to_absolutetime(1000000000ull/vsyncHz,&vsyncInterval);loop.closeGate();armVsync();loop.openGate();}
    void submit(){queue.push_back(new OriginalLegacySwapRequest{});on_swap_queued();armVsync();}
};
static NativeLegacyDisplay *d;
bool NativeLegacyDisplay::device_edge(){return PongDpu::device.nextEdge!=0;}
static void show_state(){
    char b[4096];pong_dpu_climb(b,sizeof b);puts(b);pong_dpu_format(b,sizeof b);printf("%.220s\n",b);
    if(d)printf("raw=%u next=%llu interval=%llu nextEdge=%llu early=%u\n",d->pongRaw,(unsigned long long)d->vsyncNext,(unsigned long long)d->vsyncInterval,(unsigned long long)device.nextEdge,early());
}
void pong_vsync_note_vbl(void *,unsigned) {
    if(steady && lastVbl) {
        const uint64_t gap=us-lastVbl,step=period()*(d->vsyncHz>=100?1:2);
        if(gap>step+1300 || gap+1300<step)longGaps++;
    }
    lastVbl=us;vblanks++;
}
static void notify() {if(drag && submitAt==Never && d->queue.size()<2)submitAt=us+1500+pick(5000);}
// The panel worker (16 ms) and WindowServer, also while a flight has the gate open.
static uint64_t extraAt=~0ull;static void (*extra)();
static void world() {
    if(extraAt<=us)extra();
    if(us>=workerAt) {
        workerAt=us+16000;
        if(!panelWanted && !granted) {
            if(pong_dpu_hold(true)) {
                granted=true;timestampRate=0;     // sleep-in: no TE, the latch keeps its last value
                need(!PongDpu::device.live() && !PongDpu::device.nextEdge);
            }
        } else if(panelWanted && stats.hold.get()) {
            granted=false;timestampRate=fps;wokeAt=us;pong_dpu_hold(false);
        }
    }
    if(submitAt<=us) {submitAt=Never;d->submit();}
}
static void napUntil(uint64_t until) {
    setTime((until>us?until:us)+15+pick(40));
    world();
}
static void run(uint64_t ms,std::function<bool()> done=nullptr) {
    for(const uint64_t end=us+ms*1000;us<end;) {
        if(done && done())return;
        d->loop.closeGate();
        world();
        if(d->timer.armed && d->timer.at<=us) {
            d->timer.armed=false;
            const bool wasLive=PongDpu::device.live();
            NativeLegacyDisplay::vsyncFired(reinterpret_cast<OSObject *>(d),&d->timer);
            need(d->timer.armed || d->pongEarly);
            if(!PongDpu::device.live() && !d->pongEarly)need(!PongDpu::device.nextEdge);
            if(!PongDpu::device.live() && !wasLive)need(!d->pongRaw); // no lock without the zero-copy path
            if(d->pongRaw && PongDpu::device.live() && PongDpu::device.nextEdge && early()) { // the next tick is phaseUs after a refresh
                need(offEdge(d->vsyncNext-PongVsync::phaseUs)<80);
                need(offEdge(PongDpu::device.nextEdge)<80 && PongDpu::device.nextEdge+2*period()>us);
            }
        }
        d->loop.openGate();
        uint64_t t=std::min({end,submitAt,workerAt,extraAt,d->timer.armed?d->timer.at:Never});
        if(t>us)setTime(t+pick(30));
    }
    if(done){puts("timed out");need(false);}
}
using PongVsync::pace;
static void begin(unsigned rate) {
    handoff();bootAuto=2;ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;
    fps=rate;timestampRate=rate;r[M+Intf+0x210]=1;setTime(0);
    pace={};PongVsync::counts={};PongVsync::rateHz=120;PongVsync::phaseUs=300;
    granted=false;panelWanted=true;workerAt=0;submitAt=Never;wokeAt=lastShown=lastVbl=0;
    vblanks=frames=direct=copies=exact=skipped=longGaps=0;busy=steady=false;drag=true;
    d=new NativeLegacyDisplay;       // one leak per scenario is fine
    device.gate=nullptr;d->go();
}
static bool running() {return device.live() && stats.phase.get()==unsigned(Phase::Running) && d->pongRaw;}
static void climbed(const char *what,unsigned ms=20000) {
    const unsigned f=direct;run(ms,[&]{return running() && direct>f+20;});(void)what;
}
static void sleep(unsigned ms) {
    const unsigned l=pace.locked.get();
    panelWanted=false;panelDark=true;run(3000,[]{return granted.load();});
    run(ms>40?40:ms);
    need(!d->pongRaw && !device.nextEdge && pace.unlocked.get()==pace.locked.get() && pace.locked.get()==l);
    if(ms>40)run(ms-40);
    need(!d->pongRaw && pace.locked.get()==l);
    panelWanted=true;panelDark=false;
}
static void rates(const char *what,unsigned hz) {
    run(500);longGaps=0;steady=true;lastVbl=0;
    const unsigned v=vblanks,f=direct,e=exact;const uint64_t t=us;run(5000);steady=false;
    const double s=(us-t)/1e6;
    printf("     %s: %.1f vblanks/s, %.1f flips/s, %u uneven, %u of %u shown on a refresh, periodUs=%u\n",
           what,(vblanks-v)/s,(direct-f)/s,longGaps,exact-e,direct-f,pace.periodUs.get());
    need((vblanks-v)/s>hz-1.5 && (vblanks-v)/s<hz+1.5 && !longGaps && exact-e==direct-f && direct-f>s*hz*.6);
}
#ifdef LTPO
[[maybe_unused]] static void clockmain(int argc,char **) {
#else
int main(int argc,char **) {
#endif
    // Boot: climb by itself, early flips on by default, lock without any sysctl.
    begin(115);need(early());
    climbed("boot");need(pace.locked.get()==1 && !pace.unlocked.get() && published==0 && d->vsyncHz==120);
    puts("PASS boot: early flips on, automatic climb, one lock, 120 Hz offered");
    rates("one frame per vblank",115);
    busy=true;drag=false;submitAt=us;rates("always a next frame",115);
    busy=false;drag=true;
    need(!pong_dpu_request(60));run(300);need(d->vsyncHz==60 && published==60);rates("rate 60",57);
    need(!pong_dpu_request(120));run(300);need(d->vsyncHz==120);
    need(!pong_dpu_request(250));rates("phase 5 ms",115);need(!pong_dpu_request(203));
    puts("PASS vblanks follow the panel at 120 and 60 Hz, every flip is reported at the panel's last refresh");

    // Early flips off and on: the clock runs free, then locks again.
    unsigned l=pace.locked.get();need(!pong_dpu_request(8));run(200);
    need(!d->pongRaw && !device.nextEdge && device.live() && pace.locked.get()==l && pace.unlocked.get()==l);
    const unsigned x=vblanks;run(2000);need(vblanks>x+80);
    need(!pong_dpu_request(9));run(200);need(d->pongRaw && pace.locked.get()==l+1);
    puts("PASS kern.pong_dpu=8 unlocks, 9 locks again");

    // Display sleep. 223696 ms is where the 32-bit counter comes round.
    for(unsigned ms:{1000u,60000u,223650u,223696u,223740u,447392u}) {
        l=pace.locked.get();sleep(ms);climbed("wake");need(pace.locked.get()==l+1);rates("after the wake",115);
    }
    puts("PASS sleeps up to 7 min, unlocked while dark, one new lock per wake, no time from before a sleep");
    for(unsigned i=0;i<300;i++) {
        busy=pick(2);drag=!busy;if(busy && submitAt==Never && d->queue.empty())submitAt=us;
        run(pick(3)?pick(400):pick(4000));
        setTime(us+pick(9000));
        sleep(1+pick(pick(8)?600:20000));
        if(pick(2))climbed("cut");
    }
    busy=false;drag=true;climbed("after 300 sleeps");rates("after 300 sleeps",115);
    printf("PASS 300 sleeps cut in anywhere: locks %u, unlocks %u, drops %u, resumes %u, falls %u\n",
           pace.locked.get(),pace.unlocked.get(),stats.drops.get(),stats.resumes.get(),stats.falls.get());
    need(pace.locked.get()==pace.unlocked.get()+1 && !stats.falls.get());

    // A refused flip, the graphics chip not ready, WindowServer's own blank.
    l=pace.locked.get();inject=P+0x14;run(2000,[]{return stats.blocked.get();});run(30);
    need(!d->pongRaw && !device.nextEdge && pace.unlocked.get()==l);climbed("after a refusal",30000);need(pace.locked.get()==l+1);
    gpuState=4;run(200);need(!d->pongRaw && !device.nextEdge && pace.unlocked.get()==l+1);gpuState=5;climbed("GPU back",100000);
    puts("PASS refusal and GPU loss unlock, the next climb locks again");

    // The panel stops refreshing while zero-copy stays up: free-running ticks, then locked again.
    timestampRate=0;const unsigned y=vblanks;drag=false;run(3000);need(vblanks>y+330 && !device.nextEdge);
    timestampRate=fps;drag=true;run(300);need(d->pongRaw);rates("refresh is back",115);
    puts("PASS a stopped refresh leaves a free-running clock");
    // Not covered: a panel at another rate than 115.2 Hz. Until about 16 refreshes after a lock the clock assumes 8683 us, so at
    // 120 Hz the first flips can be reported one refresh early (seen here with begin(120)).
    puts("ALL PASS");
}
