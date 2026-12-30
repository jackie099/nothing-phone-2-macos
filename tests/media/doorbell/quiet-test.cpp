// SPDX-License-Identifier: BSD-2-Clause-Patent
// scale() out of PongGpuFreq.inc and the whole of Panel.h, against a GPU and a panel that need real time. The question is always the
// same one: is the answer to something new as fast as with the old polling, and how often does the worker look while nothing happens?
//   quiet-test gpu|panel  SECONDS
// And the volume buttons through the same key worker: quiet-test volume
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "kernel.h"
#include "PongQuiet.h"
extern "C" {void host_allow(int);void host_status(char *,size_t);}
static uint64_t us() {return mach_absolute_time()/1000;}
static void sleepMs(double ms) {timespec t{time_t(ms/1000),long(ms*1e6)%1000000000};nanosleep(&t,nullptr);}
static void IOSleep(unsigned ms) {sleepMs(ms);}
static void IOLog(const char *,...) {}
typedef int wait_result_t;
#define kernel_thread_start(f,a,t) (std::thread(f,a,0).detach(),0)
enum {KERN_SUCCESS};
static void thread_deallocate(thread_t) {}
static void thread_terminate(thread_t) {}
static std::mt19937 dice(7);
static double between(double a,double b) {return std::uniform_real_distribution<double>(a,b)(dice);}
static int bad;
#define CHECK(x,...) do {if (!(x)) {printf("FAILED %s: ",#x);printf(__VA_ARGS__);puts("");bad=1;}} while (0)
struct Times {
    std::vector<double> all;
    double at(double part) {std::sort(all.begin(),all.end());return all.empty()?0:all[size_t(part*double(all.size()-1))];}
};

// ---- the GPU
struct IOLock : std::mutex {};
static IOLock *IOLockAlloc() {return new IOLock;}
static void IOLockLock(IOLock *l) {l->lock();}
static void IOLockUnlock(IOLock *l) {l->unlock();}
#include "PongAdrenoPower.h"
#include "PongAdrenoPowerProfile.h"
static uint64_t microseconds() {return us();}
static unsigned state=5;
static std::mutex gpuLock;
static struct {double work,busy;uint64_t at;unsigned level=2;} model;         // Mcycles left, us of work done so far
static unsigned looks;
static void run_model()
{
    const uint64_t now=us();
    const double span=double(now-model.at),mhz=PongAdrenoPowerLevels[13-model.level].hz/1e6,done=std::min(span,model.work*1e6/mhz);
    model.busy+=done;model.work-=done*mhz/1e6;model.at=now;
    if (model.work<1e-9) model.work=0;
}
struct Mapping {int cpu;};
static struct {struct {unsigned skipped;bool pending_header,poisoned;} hfi;} gmu;
static PongPowerInputs inputs;
static PongPowerTables power;
extern "C" int PongAdrenoScaleReady(const PongPowerInputs *,const PongPowerTables *) {return true;}
static bool gx_live() {return true;}
static bool live() {return true;}
static struct {void look() {}} ifpc;           // its sleep has tests of its own
static bool cancelled() {return false;}
static void record(const char *,unsigned,unsigned=0,unsigned=0) {}
enum PongGpuStatus {PongGpuSuccess,PongGpuIo};
static PongGpuStatus PongAdrenoGmuVotePerfLevel(void *,unsigned level,unsigned)
{
    std::lock_guard<std::mutex> l(gpuLock);run_model();model.level=level;return PongGpuSuccess;
}
extern "C" unsigned pong_heat_gpu_cap(void) {return 13;}
#include "DbgJob.h"
static DbgJob dbgGpu;
static uint64_t dbgMillis() {return us()/1000;}
static int exchangeDbg(const unsigned *,unsigned,unsigned *out,unsigned &n,unsigned &) {out[0]=1;n=1;return 0;}
#include "PongGovernor.h"
static bool setupCounters() {return true;}
static bool sample(PongSample &s,PongFreqStatus &)
{
    std::lock_guard<std::mutex> l(gpuLock);run_model();looks++;
    s={};s.us=model.at;s.busy=uint32_t(uint64_t(model.busy*19.2));return true;
}
static bool sample(PongSample &s,PongFreqStatus &r);
#include "gpu-scale.inc"
static void submit(double mcycles)
{
    {std::lock_guard<std::mutex> l(gpuLock);run_model();model.work+=mcycles;}
    pong_quiet_ring(PongQuietGpu);
}
static unsigned level() {std::lock_guard<std::mutex> l(gpuLock);return model.level;}
static double idle(double seconds,unsigned &count) {const unsigned before=count;sleepMs(seconds*1000);return (count-before)/seconds;}
static double until(double limitMs,bool (*done)())
{
    const uint64_t from=us();
    while (!done() && us()-from<limitMs*1000) sleepMs(0.1);
    return double(us()-from)/1000;
}
static void gpu(double seconds)
{
    model.at=us();versionOK=true;
    std::thread([]{scale();}).detach();
    double rate[2];Times top[2],frame[2];
    for (int on=0;on<2;on++) {
        host_allow(on);
        sleepMs(700);
        CHECK(level()==1,"level %u",level());
        rate[on]=idle(1,looks);
        // Heavy work out of the blue: how long until the highest clock? And a frame of 3 Mcycles: when is it finished?
        for (const uint64_t end=us()+uint64_t(seconds*1e6);us()<end;) {
            sleepMs(between(260,420));
            // Every second time just between a look and the nap behind it.
            if (top[on].all.size()&1) {static unsigned last;last=looks;until(200,[]{return looks!=last;});sleepMs(between(0,7));}
            submit(60);
            top[on].all.push_back(until(400,[]{return level()==13;}));
            until(400,[]{std::lock_guard<std::mutex> l(gpuLock);run_model();return model.work==0;});
            until(900,[]{return level()==1;});
            sleepMs(between(60,260));submit(3);
            frame[on].all.push_back(until(400,[]{std::lock_guard<std::mutex> l(gpuLock);run_model();return model.work==0;}));
            until(900,[]{return level()==1;});
        }
        unsigned out[1024],n=0,in[2]={};
        Times answer;
        for (int i=0;i<10;i++) {sleepMs(between(30,150));const uint64_t from=us();CHECK(!dbgGpu.request(in,2,150,out,n,dbgMillis),"debug");answer.all.push_back(double(us()-from)/1000);}
        CHECK(answer.at(1)<40,"debug request took %.1f ms",answer.at(1));
    }
    char text[192];host_status(text,sizeof text);
    printf("%s\n",text);
    CHECK(rate[1]<14 && rate[0]>60,"looks per second %.0f and %.0f",rate[0],rate[1]);
    CHECK(top[1].at(.5)<=top[0].at(.5)+3 && top[1].at(.95)<=top[0].at(.95)+4,"top clock after %.1f/%.1f ms, was %.1f/%.1f",top[1].at(.5),top[1].at(.95),top[0].at(.5),top[0].at(.95));
    CHECK(frame[1].at(.95)<=frame[0].at(.95)+3,"frame %.1f ms, was %.1f",frame[1].at(.95),frame[0].at(.95));
    printf("looks/s %.0f -> %.0f; top clock after %.1f, 95%% %.1f ms (was %.1f, %.1f); small frame %.1f (%.1f); %zu times\n",rate[0],rate[1],
        top[1].at(.5),top[1].at(.95),top[0].at(.5),top[0].at(.95),frame[1].at(.95),frame[0].at(.95),top[1].all.size());
}

// ---- the panel
namespace PongTouch {static bool shuttingDown() {return false;}}
namespace PongUsb {
static uint64_t nowMs() {return us()/1000;}
namespace PongSpmi {
struct Window {bool gpio=false;bool open(unsigned at) {gpio=at==0x40;return true;}};
constexpr unsigned kObsrvr=0;
static bool key,plus,minus;
static bool on(const bool &pin) {return __atomic_load_n(&pin,__ATOMIC_ACQUIRE);}
static bool lookup(Window &,Window &,unsigned ppid,int &apid,unsigned &) {apid=ppid==0x18d?2:1;return true;}
static bool read(Window &w,unsigned at,uint8_t &v) {
    if (w.gpio) v=at==4?0x10:at==5?0x11:at==0x10?!on(plus):0;          // Volume Up pulls its pin low
    else v=at==5?9:at==0x10?(on(key)?0x80:0)|(on(minus)?0x40:0):0;
    return true;
}
}
}
static bool macDark;
static unsigned long lit=1;
struct PanelDsi {
    bool stuck=false;
    bool survey() {return true;}
    bool brightness(int) {sleepMs(.3);return true;}
    bool sleep() {sleepMs(20);__atomic_store_n(&lit,0ul,__ATOMIC_RELEASE);return true;}
    bool wake() {sleepMs(20);__atomic_store_n(&lit,1ul,__ATOMIC_RELEASE);return true;}
};
// cycle() asks three times a round while lit (once for touches in the dark), the key worker only when a key moves.
static unsigned volume[2],darkAsked,native_legacy_stage=10,pong_display_copies=1;
extern "C" {
bool pong_panel_dark(void) {__atomic_fetch_add(&darkAsked,1u,__ATOMIC_RELAXED);return __atomic_load_n(&macDark,__ATOMIC_ACQUIRE);}
int pong_panel_begin_dcs(void) {return 0;}
void pong_panel_end_dcs(bool,bool) {}
bool pong_dpu_hold(bool) {return true;}
int pong_dispcold_restore(void) {return 0;}
bool pong_light_start(unsigned) {return true;}
void pong_light_publish(unsigned) {}
bool pong_button_start(void) {return true;}
bool pong_button_submit(unsigned) {return true;}
bool pong_volume_submit(unsigned bits) {__atomic_fetch_add(&volume[bits==2?0:1],1u,__ATOMIC_ACQ_REL);return bits==2||bits==4;}
bool pong_panel_activity(bool) {return true;}
}
extern "C" {int pong_rest=3;}                              // as in the image: keys are looked at less often while nothing happens
#include "Panel.h"
static void panel(double seconds)
{
    using namespace Panel;
    auto ask=[](int i,int v) {const int rc=pong_panel_request(i,v);CHECK(!rc,"request %d=%d: %d",i,v,rc);};
    ask(Mode,1);sleepMs(500);ask(Mode,2);sleepMs(300);ask(Target,500);sleepMs(300);ask(Mode,3);
    ask(Key,1);sleepMs(300);ask(Key,2);sleepMs(300);
    CHECK(get(State)==2 && get(Applied)==500 && get(KeyState)==1,"state=%d applied=%d key=%d",get(State),get(Applied),get(KeyState));
    double rate[2];Times bright[2],finger[2],button[2],off[2],wake[2];
    for (int on=0;on<2;on++) {
        host_allow(on);sleepMs(300);
        rate[on]=idle(2,darkAsked)/3;
        for (const uint64_t end=us()+uint64_t(seconds*1e6);us()<end;) {
            sleepMs(between(20,240));ask(Target,get(Target)==500?600:500);
            bright[on].all.push_back(until(400,[]{return get(Target)==get(Applied);}));
            sleepMs(between(20,240));static int before;before=get(Activity);pong_panel_contact();
            finger[on].all.push_back(until(400,[]{return get(Activity)!=before;}));
        }
        for (int i=0;i<4;i++) {
            // A short press: dark. A second one: lit. PowerKey.h needs two looks at the key, the first up to 48 ms after it went down
            // (napMs with pong_rest&2) and 12 ms more: 60 ms would be a matter of luck.
            auto press=[]{__atomic_store_n(&PongUsb::PongSpmi::key,true,__ATOMIC_RELEASE);sleepMs(100);__atomic_store_n(&PongUsb::PongSpmi::key,false,__ATOMIC_RELEASE);};
            sleepMs(between(100,250));press();button[on].all.push_back(until(1500,[]{return !__atomic_load_n(&lit,__ATOMIC_ACQUIRE);}));
            CHECK(!lit,"still lit after the key");
            sleepMs(300);press();until(1500,[]{return __atomic_load_n(&lit,__ATOMIC_ACQUIRE)!=0;});
            CHECK(lit,"still dark after the key");
            // macOS turns its display off and on again.
            sleepMs(between(300,450));__atomic_store_n(&macDark,true,__ATOMIC_RELEASE);off[on].all.push_back(until(1500,[]{return get(State)==3;}));
            CHECK(get(State)==3,"macOS is dark, state=%d",get(State));
            sleepMs(300);__atomic_store_n(&macDark,false,__ATOMIC_RELEASE);wake[on].all.push_back(until(1500,[]{return get(State)==2;}));
        }
    }
    char text[192];host_status(text,sizeof text);
    printf("%s\n",text);
    CHECK(rate[1]<14 && rate[0]>40,"rounds per second %.0f and %.0f",rate[0],rate[1]);
    CHECK(bright[1].at(.95)<=bright[0].at(.95)+4,"brightness %.1f ms, was %.1f",bright[1].at(.95),bright[0].at(.95));
    CHECK(finger[1].at(.95)<=finger[0].at(.95)+4,"finger %.1f ms, was %.1f",finger[1].at(.95),finger[0].at(.95));
    CHECK(button[1].at(1)<=button[0].at(1)+25,"key %.1f ms, was %.1f",button[1].at(1),button[0].at(1));
    CHECK(off[1].at(1)<=off[0].at(1)+110 && wake[1].at(1)<=wake[0].at(1)+25,"macOS off %.1f (%.1f), on %.1f (%.1f)",off[1].at(1),off[0].at(1),wake[1].at(1),wake[0].at(1));
    printf("rounds/s %.0f -> %.0f; 95%% brightness %.1f ms (was %.1f), finger %.1f (%.1f); most: key %.0f (%.0f), macOS off %.0f (%.0f), on %.0f (%.0f)\n",
        rate[0],rate[1],bright[1].at(.95),bright[0].at(.95),finger[1].at(.95),finger[0].at(.95),button[1].at(1),button[0].at(1),
        off[1].at(1),off[0].at(1),wake[1].at(1),wake[0].at(1));
}
static void volumeKeys()
{
    using namespace Panel;
    using namespace PongUsb::PongSpmi;
    const auto set=[](bool &pin,bool v) {__atomic_store_n(&pin,v,__ATOMIC_RELEASE);};
    // What came out since the last time: up and down.
    const auto got=[](unsigned up,unsigned upMost,unsigned down,unsigned downMost,const char *what) {
        sleepMs(120);
        const unsigned u=__atomic_exchange_n(volume,0u,__ATOMIC_ACQ_REL),d=__atomic_exchange_n(volume+1,0u,__ATOMIC_ACQ_REL);
        CHECK(u>=up && u<=upMost && d>=down && d<=downMost,"%s: %u up, %u down",what,u,d);
        printf("%s %u/%u; ",what,u,d);
    };
    CHECK(!pong_panel_request(Mode,1) && !pong_panel_request(Key,1) && !pong_panel_request(VolMode,1),"request");sleepMs(500);
    CHECK(get(VolState)==1,"state=%d",get(VolState));
    set(plus,true);sleepMs(150);set(plus,false);got(0,0,0,0,"only watched");
    CHECK(get(VolPlus)==1 && !get(VolMinus) && !pong_panel_request(VolMode,2),"counted %d %d",get(VolPlus),get(VolMinus));sleepMs(400);
    set(plus,true);sleepMs(150);set(plus,false);got(1,1,0,0,"short up");
    set(minus,true);sleepMs(150);set(minus,false);got(0,0,1,1,"short down");
    set(minus,true);sleepMs(1100);set(minus,false);got(0,0,5,8,"held down");
    set(plus,true);sleepMs(150);set(minus,true);sleepMs(900);set(minus,false);sleepMs(700);set(plus,false);got(1,1,0,0,"both");
    set(plus,true);sleepMs(150);set(key,true);sleepMs(900);set(key,false);sleepMs(700);set(plus,false);got(1,1,0,0,"with Power");
    __atomic_store_n(&macDark,true,__ATOMIC_RELEASE);
    set(plus,true);sleepMs(900);__atomic_store_n(&macDark,false,__ATOMIC_RELEASE);sleepMs(700);set(plus,false);got(0,0,0,0,"pressed in the dark");
    puts("up/down steps");
}
int main(int argc,char **argv)
{
    const double seconds=argc>2?atof(argv[2]):10;
    if (argc>1 && !strcmp(argv[1],"gpu")) gpu(seconds);
    else if (argc>1 && !strcmp(argv[1],"panel")) panel(seconds);
    else if (argc>1 && !strcmp(argv[1],"volume")) volumeKeys();
    else return 2;
    fflush(stdout);_exit(bad);
}
