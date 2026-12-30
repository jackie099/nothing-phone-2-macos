// Panel thread, key thread, touch poller and a model of macOS display power
// on one virtual clock. Every IOSleep hands over to whoever wakes next.
#include <atomic>
#include <cassert>
#include <cerrno>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <random>
#include <thread>
#include <utility>
#include <vector>
using namespace std;
using wait_result_t=int;
using thread_t=void*;
static constexpr int KERN_SUCCESS=0;
static uint64_t timeMs=100;
static mutex baton;
static condition_variable turn[64]; // one for each thread: waking all of them costs most of the time
static multimap<uint64_t,int> sleepers;
static int nextId,running=-1;
static thread_local int self=-1;
static void handover(unique_lock<mutex> &l) {
    if (sleepers.empty()) { running=-1; return; }
    auto first=sleepers.begin();
    timeMs=max(timeMs,first->first);
    running=first->second;
    sleepers.erase(first);
    turn[running].notify_one();
}
void IOSleep(unsigned n) {
    unique_lock<mutex> l(baton);
    sleepers.emplace(timeMs+(n?n:1),self);
    handover(l);
    turn[self].wait(l,[]{return running==self;});
}
void IODelay(unsigned) {}
static vector<thread> threads;
static thread spawn(function<void()> f) {
    int id=nextId++;
    assert(id<64);
    { lock_guard<mutex> l(baton); sleepers.emplace(timeMs,id); }
    return thread([=]{
        self=id;
        { unique_lock<mutex> l(baton); turn[self].wait(l,[]{return running==self;}); }
        f();
        unique_lock<mutex> l(baton); handover(l);
    });
}
static vector<string> logs;
void IOLog(const char *f,...) {
    char b[300]; va_list a; va_start(a,f); vsnprintf(b,sizeof b,f,a); va_end(a);
    logs.push_back(b);
    if (getenv("V")) printf("%6llu %s",(unsigned long long)timeMs,b);
}
static bool logged(const char *s) { for (auto &l:logs) if (l.find(s)!=string::npos) return true; return false; }
static bool stop=false,held=false,observerFault=false,volUp=false,volDown=false;
static unsigned native_legacy_stage=10,pong_display_copies=1;
namespace PongTouch { static bool shuttingDown(){return stop;} }
static void entry(void (*f)(void*,int)) { threads.push_back(spawn([=]{f(nullptr,0);})); }
int kernel_thread_start(void (*f)(void*,int),void*,void**) { entry(f); return 0; }
void thread_deallocate(void*) {}
void thread_terminate(void*) {}
void *current_thread(){return nullptr;}
void simSleep(unsigned n){IOSleep(n);}
uint64_t simNow(){return timeMs*1000;}
extern "C" int pong_panel_begin_dcs(void);
extern "C" void pong_panel_end_dcs(bool,bool);
extern "C" bool pong_dpu_busy(void);
static int get_state();
static unsigned dcs;
#include "gate.h"
#include "mock.inc"
namespace Berlin {
constexpr unsigned Width=1080, Height=2412;
struct Point { unsigned id,x,y; };
struct Frame { unsigned count; Point point[10]; };
}
extern "C" bool pong_touch_input_ready(){return true;}
static uint64_t mach_absolute_time(){return timeMs*1000000;}
static void absolutetime_to_nanoseconds(uint64_t a,uint64_t *n){*n=a;}
static void nanoseconds_to_absolutetime(uint64_t n,uint64_t *a){*a=n;}
[[maybe_unused]] static void clock_delay_until(uint64_t t){while(mach_absolute_time()<t)IOSleep(1);}
extern "C" {int pong_rest;uint64_t pong_gpu_touch_at;void pong_cpufreq_touch(){}}
// PongQuiet.c: the panel worker's long wait, ended by a ring.
static atomic<unsigned> bell;
extern "C" unsigned pong_quiet_seen(unsigned){return bell;}
extern "C" void pong_quiet_ring(unsigned){bell++;}
extern "C" void pong_quiet_nap(unsigned,unsigned seen,unsigned ms){for(unsigned i=0;i<ms && bell==seen;i++)IOSleep(1);}
#include "Touch/TouchReports.h"
#include "Touch/Inject.h"
// The real link lock of PongDpu.h, with the owner noted for the mocks.
static int counted_begin(){int rc=pong_panel_begin_dcs();if(!rc){assert(!dcs);dcs=1;}return rc;}
static void counted_end(bool ok,bool sent){assert(dcs);dcs=0;pong_panel_end_dcs(ok,sent);}
#define pong_panel_begin_dcs counted_begin
#define pong_panel_end_dcs counted_end
#include "Panel/Panel.h"
#undef pong_panel_begin_dcs
#undef pong_panel_end_dcs
static int get_state(){return Panel::get(Panel::State);}
// ---- the display side, gate.cpp
#include "gate.h"
int panelState(){return Panel::get(Panel::State);}
bool panelSkips(){return pong_panel_skip();}

// ---- macOS model
static bool answers=true;
bool displayOff;
static bool activityWakes,keyWakes=true;
static unsigned offDelay=300,onDelay=150;
static uint64_t offAt,onAt;
static vector<pair<uint64_t,unsigned>> hid;
static vector<bool> activities;
static vector<vector<uint8_t>> reports;
static unsigned sleepsAsked;
static int hidFail;
static bool allUp=true,strict=true; // strict: no key may be down when macOS goes dark
extern "C" bool pong_panel_dark() { return displayOff; }
extern "C" bool pong_panel_activity(bool wake) {
    activities.push_back(wake);
    if (activityWakes && wake && displayOff && !onAt) onAt=timeMs+onDelay;
    return true;
}
extern "C" bool pong_light_start(unsigned) {return true;}
extern "C" void pong_light_publish(unsigned) {}
extern "C" bool pong_button_start() {return true;}
extern "C" bool pong_button_submit(unsigned k) {
    // An unmodified Power is a whole-system sleep or a shutdown dialog.
    assert(k<16 && (!(k&8) || (k&3)==3));
    if (hidFail && k) { --hidFail; return false; }
    hid.push_back({timeMs,k});
    allUp=!k;
    if (k && displayOff && keyWakes && !onAt) onAt=timeMs+onDelay;
    if ((k&8) && !displayOff) { ++sleepsAsked; if (answers) offAt=timeMs+offDelay; }
    return true;
}
static vector<unsigned> volume;
extern "C" bool pong_volume_submit(unsigned b) {
    assert((b==2||b==4) && allUp); volume.push_back(b); allUp=false; return true;
}
extern "C" int pong_hid_submit(const uint8_t *d,unsigned n) {
    assert(n==62 && d[0]==3);
    reports.push_back(vector<uint8_t>(d,d+n));
    return 0;
}
static void macos() {
    while (!stop) {
        if (offAt && timeMs>=offAt) { displayOff=true; offAt=0; assert(allUp || !strict); }
        if (onAt && timeMs>=onAt) { displayOff=false; onAt=0; }
        IOSleep(1);
    }
}
// ---- fingers. One sender thread as in BerlinPoll.
static PongTouch::Sender sender;
static PongTouch::Inject::Gesture gesture;
static Berlin::Frame fingers;
static bool touching;
static void poller() {
    sender.quiet=true;
    while (!stop) {
        if (touching) { assert(sender.submit(fingers)); if (!fingers.count) touching=false; }
        else gesture.tick(sender,timeMs);
        assert(sender.flush());
        IOSleep(8);
    }
}
static void down(Berlin::Frame f) { fingers=f; touching=true; }
static void up() { fingers={}; }
using namespace Panel;
using PongTouch::Inject::pong_touch_inject;
static void press(unsigned ms) { held=true; IOSleep(ms); held=false; IOSleep(60); }
static unsigned now(Index i) { return unsigned(get(i)); }
static void lit() { assert(get(State)==2 && !displayOff && !get(KeyBlank) && !pong_panel_skip()); }
static void out() { assert(get(State)==3 && pong_panel_skip()); }

static void scenario() {
    assert(!pong_panel_request(Mode,1)); IOSleep(300);
    assert(!pong_panel_request(Mode,2) && !pong_panel_request(Target,1024)); IOSleep(300);
    assert(pong_panel_request(Press,100)==EAGAIN);
    assert(!pong_panel_request(Mode,3) && !pong_panel_request(Key,1)); IOSleep(300);
    lit();
    press(100); press(900);
    assert(now(Presses)==2 && hid.empty() && activities.empty()); lit();
    puts("PASS observe mode counts presses only");
    assert(!pong_panel_request(Key,2)); IOSleep(300);
    hid.clear();

    // Short press: dark at once, before macOS answers, then macOS owns it.
    uint64_t t0=timeMs;
    held=true; IOSleep(100); assert(hid.empty()); held=false;
    while (get(State)!=3) IOSleep(1);
    printf("     panel dark %llu ms after release, macOS off=%d\n",(unsigned long long)(timeMs-t0-100),displayOff);
    IOSleep(1000); out();
    assert(displayOff && !get(KeyBlank) && sleepsAsked==1 && now(Idles)==1);
    assert(hid.size()==3 && hid[0].second==3 && hid[1].second==11 && !hid[2].second &&
           hid[2].first-hid[1].first<=12 && activities.empty());
    IOSleep(60000); out(); assert(hid.size()==3 && activities.empty());
    puts("PASS short press: Control+Shift, +Power, all up in 24 ms, instant dark, stays dark 60 s");

    // Second press wakes on the way down and its release does nothing.
    held=true; IOSleep(500); lit(); held=false; IOSleep(5000); lit();
    assert(hid.size()==5 && hid[3].second==4 && !hid[4].second && sleepsAsked==1 && now(WakeTaps)==1);
    assert(activities==vector<bool>{true});
    puts("PASS second press wakes with a Right Shift tap, no new sleep");

    // In a pocket: whatever the glass feels, only the key lights the panel. It stays dark and macOS hears nothing.
    for (int byKey=0;byKey<2;++byKey) {
        if (byKey) press(100); else displayOff=true;
        const size_t told=reports.size(), acts=activities.size();
        const unsigned count=now(Ignored), taps=now(WakeTaps);
        // From the first moment on, also before the panel itself is dark.
        for (int i=0;i<12;++i) { down({1,{{unsigned(i%3),100u+i,900}}}); IOSleep(40+30*i); up(); IOSleep(25); }
        down({2,{{1,300,900},{4,500,900}}}); IOSleep(30000); up(); IOSleep(200); out();
        assert(displayOff && !get(KeyBlank) && now(Ignored)>=count+12);
        assert(reports.size()==told && activities.size()==acts && now(WakeTaps)==taps);
        // A finger on the glass while the key wakes it stays unheard until it lifts.
        down({1,{{2,40,40}}}); IOSleep(200); press(100); IOSleep(600); lit();
        assert(reports.size()==told && sender.ignoring); up(); IOSleep(50);
        assert(!pong_touch_inject("tap 540 1200")); IOSleep(100); assert(reports.size()==told+2);
    }
    puts("PASS touches in the dark never wake, only the key does");
    // Without the key the finger has to.
    assert(!pong_panel_request(Key,0)); IOSleep(300); displayOff=true; IOSleep(1000); out();
    activityWakes=true; assert(!pong_touch_inject("tap 540 1200")); IOSleep(1000); lit(); activityWakes=false;
    assert(!pong_panel_request(Key,1)); IOSleep(200); assert(!pong_panel_request(Key,2)); IOSleep(300);
    puts("PASS key off: a tap wakes");
    assert(pong_panel_request(TouchWake,2)==EINVAL && !pong_panel_request(TouchWake,1));
    puts("     kern.pong_touch_wake=1 from here on");

    // Timer sleep, tap wakes, tap never reaches the UI.
    displayOff=true; IOSleep(1000); out();
    size_t before=reports.size();
    const unsigned count=now(Ignored), taps=now(WakeTaps);
    assert(!pong_touch_inject("tap 540 1200")); IOSleep(1000); lit();
    assert(reports.size()==before && now(Ignored)==count+1 && now(WakeTaps)==taps+1);
    assert(!pong_touch_inject("tap 540 1200")); IOSleep(100);
    assert(reports.size()==before+2 && !sender.ignoring && !sender.previous.count);
    puts("PASS timer sleep, tap wakes once and is swallowed, next tap is delivered");

    // Held and moved over the wake: still swallowed until every finger is up.
    displayOff=true; IOSleep(1000); before=reports.size();
    down({1,{{2,100,100}}}); IOSleep(700); lit();
    down({2,{{2,300,900},{3,500,900}}}); IOSleep(300);
    down({1,{{3,300,900}}}); IOSleep(300);
    assert(reports.size()==before && sender.ignoring);
    up(); IOSleep(50); assert(reports.size()==before && !sender.active());
    down({1,{{0,5,6}}}); IOSleep(50); up(); IOSleep(50);
    assert(reports.size()>before && reports.back()[1]==2);
    puts("PASS drag across the wake stays swallowed until all fingers lift");

    // Two test fingers: both in every report, first where they start, last where they end, and lifted together.
    before=reports.size();
    assert(!pong_touch_inject("pair 500 900 100 300 580 1500 980 2411 300")); IOSleep(50);
    {
        const auto at=[&](const vector<uint8_t> &r, unsigned i) { return make_pair(r[3+6*i]|r[4+6*i]<<8,r[5+6*i]|r[6+6*i]<<8); };
        const auto &first=reports[before], &end=reports[reports.size()-2], &last=reports.back();
        assert(reports.size()>before+8 && first[61]==2 && end[61]==2 && last[61]==2 && first[1]==3 && first[7]==3 && last[1]==2 && last[7]==2);
        assert(first[2]!=first[8] && at(first,0)==make_pair(500,900) && at(first,1)==make_pair(580,1500));
        assert(at(end,0)==make_pair(100,300) && at(end,1)==make_pair(980,2411));
    }
    for (const char *bad : {"pair 1 2 3 4 5 6 7 8","pair 1 2 3 4 5 6 7 8 9 10","pair 1 2 3 4 5 6 1080 8 100","pair 1 2 3 4 5 6 7 2412 100","pair 1 2 3 4 5 6 7 8 3001"})
        assert(pong_touch_inject(bad)==EINVAL);
    // The desktop asks when the last finger left (kern.pong_touch_lifted): two fingers count until both are gone.
    {
        const uint64_t earlier=pong_touch_lifted_at;
        assert(earlier>1 && earlier<=mach_absolute_time());
        assert(!pong_touch_inject("down 200 200")); IOSleep(300); assert(pong_touch_lifted_at==1);
        assert(!pong_touch_inject("up")); IOSleep(50); assert(pong_touch_lifted_at>earlier && pong_touch_lifted_at<=mach_absolute_time());
    }
    puts("PASS two test fingers");

    // Finger already down when the key is pressed: lifted for macOS, no wake.
    down({1,{{1,700,900}}}); IOSleep(100);
    press(100); IOSleep(1000); out();
    assert(reports.back()[61]==1 && reports.back()[1]==2 && !sender.previous.count);
    before=reports.size(); IOSleep(3000); out();
    down({2,{{1,700,900},{4,20,20}}}); IOSleep(1000); lit();
    assert(reports.size()==before); up(); IOSleep(100);
    down({1,{{6,50,50}}}); IOSleep(100); displayOff=true; IOSleep(3000); out(); up(); IOSleep(500); out();
    press(100); IOSleep(600); lit();
    puts("PASS resting finger is released to macOS and does not wake, a new finger does");

    // Long presses, from lit and from dark.
    unsigned n=now(Longs); size_t h=hid.size();
    press(700); press(3000); IOSleep(500); lit();
    assert(now(Longs)==n+2 && hid.size()==h);
    displayOff=true; IOSleep(500); press(3000); IOSleep(500); lit();
    assert(now(Longs)==n+2);
    puts("PASS long press sends nothing when lit, wakes when dark");

    // macOS falls asleep by timer while the key is held.
    held=true; IOSleep(100); displayOff=true; IOSleep(60); h=hid.size();
    held=false; IOSleep(1000); out(); assert(hid.size()==h);
    press(100); IOSleep(500); lit();
    puts("PASS timer sleep during a press is not undone");

    // macOS never answers: panel-only dark, key and touch both recover.
    answers=false;
    for (int byTouch=0;byTouch<2;++byTouch) {
        n=now(Fallbacks);
        press(100); IOSleep(500); out(); assert(!displayOff && get(KeyBlank));
        IOSleep(4000); out(); assert(now(Fallbacks)==n+1); before=reports.size();
        if (byTouch) { down({1,{{0,9,9}}}); IOSleep(60); up(); } else press(80);
        IOSleep(600); lit(); assert(reports.size()==before);
    }
    assert(logged("panel-only sleep, session not locked"));
    // Leaving key mode must also relight a panel-only sleep.
    press(100); IOSleep(4000); out(); assert(!pong_panel_request(Key,0)); IOSleep(600); lit();
    assert(!pong_panel_request(Key,1)); IOSleep(200); assert(!pong_panel_request(Key,2)); IOSleep(200);
    answers=true;
    puts("PASS unanswered chord: panel-only sleep, logged, key, touch and powerkey=0 recover");

    // A lost modifier report must never leave a key down or send bare Power.
    hidFail=1; press(100); IOSleep(4000); out(); assert(allUp && !displayOff);
    press(100); IOSleep(600); lit();
    puts("PASS refused HID report ends with all keys up");

    // Test control follows the same path, bounds checked.
    assert(pong_panel_request(Press,39)==EINVAL && pong_panel_request(Press,3001)==EINVAL);
    unsigned p=now(Presses);
    for (int ms:{40,100,599-40}) {
        assert(!pong_panel_request(Press,ms)); IOSleep(1500+ms); out(); assert(displayOff);
        assert(!pong_panel_request(Press,ms)); IOSleep(1500+ms); lit();
    }
    n=now(Longs); assert(!pong_panel_request(Press,800)); IOSleep(1500); lit();
    assert(now(Presses)==p+7 && now(Longs)==n+1);
    puts("PASS pong_powerkey_press runs the real path");

    // Hammering ends in a stable state that one press or tap leaves again.
    strict=false;
    for (unsigned gap:{40u,90u,170u,333u,700u}) {
        for (int i=0;i<21;++i) { held=true; IOSleep(70); held=false; IOSleep(gap); }
        IOSleep(5000);
        int s=get(State); h=hid.size(); size_t tx=dsi.host.frames.size();
        IOSleep(60000);
        assert(get(State)==s && hid.size()==h && dsi.host.frames.size()==tx && (s==2||s==3) && allUp);
        if (s==2) lit(); else out();
        press(100); IOSleep(1500); assert(get(State)==5-s);
        if (s==2) { press(100); IOSleep(1500); }
        lit();
    }
    strict=true;
    puts("PASS 105 quick presses, no loop, 60 s stable after each burst");

    // Native wake (caffeinate, notification) with no input from us.
    press(100); IOSleep(1000); out(); h=hid.size(); displayOff=false; IOSleep(600); lit(); assert(hid.size()==h);
    puts("PASS native wake relights by itself");

    // Volume keys share the thread and the HID device.
    assert(!pong_panel_request(VolMode,1)); IOSleep(300); assert(!pong_panel_request(VolMode,2)); IOSleep(200);
    volUp=true; IOSleep(100); volUp=false; IOSleep(100); volDown=true; IOSleep(100); volDown=false; IOSleep(100);
    assert(volume==vector<unsigned>({2,4}) && allUp && now(VolPlus)==1 && now(VolMinus)==1); lit();
    held=true; IOSleep(60); volUp=true; IOSleep(60); volUp=false; IOSleep(30); held=false; IOSleep(1500);
    assert(volume.size()==2 && displayOff); out(); press(100); IOSleep(600); lit();
    puts("PASS volume pulses and the display chord never overlap");
    // Observer fault while dark: key worker stops, panel relights or follows macOS.
    assert(!pong_panel_request(TouchWake,0)); // the finger takes over by itself
    answers=false; press(100); IOSleep(4000); out(); observerFault=true; IOSleep(1000);
    assert(get(KeyState)==-1 && get(State)==2 && allUp); lit();
    assert(pong_panel_request(Key,1)==EIO);
    displayOff=true; IOSleep(600); out(); activityWakes=true; down({1,{{0,9,9}}}); IOSleep(60); up(); IOSleep(900); lit();
    puts("PASS key observer fault relights the panel, touch path still wakes");

    // Panel fault: touches must reach macOS again.
    dsi.host.failure=2; displayOff=true; IOSleep(2000);
    assert(get(State)==-1 && !pong_panel_skip());
    before=reports.size(); down({1,{{0,9,9}}}); IOSleep(60); up(); IOSleep(60); assert(reports.size()>before);
    puts("PASS panel fault never swallows touch");
    stop=true;
}
#include "joined.inc"
int main(int argc,char **argv) {
    const string which=argc>1?argv[1]:"keys";
    gate.automatic=which!="keys";
    gate.reset();
    if(getenv("EARLY"))assert(!pong_dpu_request(9));
    vector<thread> own;
    own.push_back(spawn(which=="joined"?joined:which=="faults"?faultsFor(argv[2]):which=="fuzz"?fuzz(atoi(argv[2])):scenario)); own.push_back(spawn(gateThread)); own.push_back(spawn(clientThread)); own.push_back(spawn(macos)); own.push_back(spawn(poller));
    { unique_lock<mutex> l(baton); handover(l); }
    for (auto &t:own) t.join();
    for (auto &t:threads) t.join();
    puts("ALL PASS");
}
