// Who may use the GPU beside WindowServer (kern.pong_gpu_guest), and what one client's hang may do to another. The code under test is cut from
// NativeAdrenoPublish.cpp by cut.py; the GPU, its lock and the clients are small models.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#define CHECK(x) do {if(!(x)) {printf("FAIL %d: %s\n",__LINE__,#x);exit(1);}} while(0)
typedef int IOReturn; static constexpr IOReturn kIOReturnSuccess=0,kIOReturnTimeout=-1,kIOReturnBusy=-2,kIOReturnNoMemory=-3,kIOReturnNotReady=-4;
struct Lock {std::mutex m;std::atomic<std::thread::id> owner;bool mine() {return owner.load()==std::this_thread::get_id();}};
static void IOLockLock(Lock *l) {CHECK(!l->mine());l->m.lock();l->owner=std::this_thread::get_id();}
static void IOLockUnlock(Lock *l) {CHECK(l->mine());l->owner=std::thread::id();l->m.unlock();}
static std::atomic<unsigned> slept; static bool quick;
static void IOSleep(unsigned ms) {slept+=ms;if(!quick)std::this_thread::sleep_for(std::chrono::microseconds(ms*20));}
static IOReturn diag(const char *,IOReturn s,unsigned=0) {return s;}
struct Vm {uint64_t t;uint64_t ttbr0() {return t;}}; struct Space {Vm v;Vm *vm() {return &v;}};
struct Clock {};
struct Submit {
    Vm *table=nullptr;unsigned jobs=0,mode=1;bool hung=false,poison=false;unsigned waits=0;
    IOReturn waitAll(Clock *,unsigned us);
    Vm *pongActiveVm() {return table;}
    unsigned tableMode() {return mode;}
    bool poisoned() {return poison;}
};
static struct {Lock lock_;Lock *lock=&lock_;Submit submit_;Submit *submit=&submit_;Clock clock;uint32_t guests=0,opened=0,closed=0;Vm kernel{1};Vm *vm=&kernel;} g;
IOReturn Submit::waitAll(Clock *,unsigned us) {
    CHECK(g.lock->mine());++waits;
    if(poison)return kIOReturnNotReady;
    if(jobs && (hung || us<1000)) {if(quick)slept+=us/1000;return kIOReturnTimeout;}
    jobs=0;return kIOReturnSuccess;
}
static void waitRetireIdleLocked() {CHECK(g.lock->mine());}
static volatile uint32_t pong_gpu_guest;
struct Client {bool live_=true,guest_=false;Space s;Space *space_=&s;};
#include "cut.inc"
static constexpr bool WindowServer=true,App=false;
int main() {
    // 0: exactly one WindowServer at a time, and nobody else.
    CHECK(!admit(WindowServer,true) && *admittedNow==1 && !g.guests);
    CHECK(admit(WindowServer,true)==kIOReturnBusy && admit(App,true)==kIOReturnBusy && *admittedNow==1 && !g.guests);
    ++g.closed;CHECK(!admit(WindowServer,true) && *admittedNow==2);
    // Turned away after it was let in (no memory, no address space): the place is free again, or WindowServer would be without a GPU until the next boot.
    ++g.closed;
    for(unsigned n=0;n<3;n++)CHECK(admit(WindowServer,false)==kIOReturnNoMemory && *admittedNow==2);
    CHECK(!admit(WindowServer,true) && *admittedNow==3 && admit(WindowServer,true)==kIOReturnBusy);
    Client ws,app;ws.s.v.t=100;app.s.v.t=200;app.guest_=true;
    IOLockLock(g.lock);
    g.submit->table=app.s.vm();g.submit->jobs=3;
    CHECK(!before(&ws,true) && g.submit->waits==0 && slept==0);   // nobody else: no drain, no lock drop, whatever the table
    IOLockUnlock(g.lock);
    for(IOReturn s:{0,kIOReturnTimeout,kIOReturnBusy})CHECK(!refusedOf(&ws,s));
    for(uint64_t t:{1ull,100ull,200ull})CHECK(wrongTable(false,&ws.s,t)==(t!=1));
    // N: up to N apps beside WindowServer. One that does not get as far as a mounted client gives its place back.
    pong_gpu_guest=3;
    CHECK(admit(App,false)==kIOReturnNoMemory && !g.guests);
    for(unsigned n=1;n<=3;n++)CHECK(!admit(App,true) && g.guests==n);
    CHECK(admit(App,true)==kIOReturnBusy && admit(App,false)==kIOReturnBusy && g.guests==3 && *admittedNow==3);
    CHECK(admit(WindowServer,true)==kIOReturnBusy);
    pong_gpu_guest=0;CHECK(admit(App,true)==kIOReturnBusy && g.guests==3);      // switched off while they run
    ++g.closed;CHECK(!admit(WindowServer,true) && *admittedNow==4 && g.guests==3);  // WindowServer comes back beside them
    // Drain only for another client's table, only for submissions, and only when the CPU switches the tables.
    IOLockLock(g.lock);
    g.submit->table=ws.s.vm();g.submit->waits=0;CHECK(!before(&ws,true) && !g.submit->waits);
    CHECK(!before(&app,false) && !g.submit->waits);
    g.submit->mode=2;CHECK(!before(&app,true) && !g.submit->waits && g.submit->jobs==3);g.submit->mode=1;
    CHECK(!before(&app,true) && g.submit->waits==1 && !g.submit->jobs);
    CHECK(refusedOf(&app,kIOReturnBusy) && !refusedOf(&app,0));g.submit->poison=true;CHECK(!refusedOf(&app,kIOReturnBusy));
    CHECK(before(&app,true)==kIOReturnNotReady && !slept);g.submit->poison=false;       // a dead GPU does not wait
    CHECK(wrongTable(true,&ws.s,100) && !wrongTable(true,&ws.s,200) && !wrongTable(true,&ws.s,1));
    IOLockUnlock(g.lock);
    // Two submitters and a hang check that needs the lock. A table never changes over a job, and the lock is held from the
    // drain to the submission.
    std::atomic<bool> stop{false};std::atomic<unsigned> hangs{0},recovered{0},switches{0};
    auto client=[&](Client *c,unsigned every) {
        for(unsigned n=0;n<4000;++n) {
            IOLockLock(g.lock);
            const IOReturn d=before(c,true);
            CHECK(!d && g.lock->mine());
            if(g.submit->table!=c->s.vm()) {CHECK(!g.submit->jobs);g.submit->table=c->s.vm();++switches;}
            ++g.submit->jobs;
            if(every && !(n%every)) {g.submit->hung=true;++hangs;}
            IOLockUnlock(g.lock);
            if(!(n&7))std::this_thread::sleep_for(std::chrono::microseconds(20));
        }
    };
    std::thread check([&] {while(!stop) {IOLockLock(g.lock);if(g.submit->hung) {g.submit->hung=false;g.submit->jobs=0;++recovered;}IOLockUnlock(g.lock);std::this_thread::sleep_for(std::chrono::microseconds(300));}});
    std::thread a(client,&ws,0),b(client,&app,200);a.join();b.join();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));stop=true;check.join();
    if(hangs!=20 || switches<=10 || g.submit->hung)printf("hangs=%u switches=%u recovered=%u hung=%d\n",hangs.load(),switches.load(),recovered.load(),g.submit->hung);
    CHECK(hangs==20 && switches>10 && !g.submit->hung);
    // Nobody rescues it: it gives up after about 5 s, with the lock.
    IOLockLock(g.lock);quick=true;slept=0;g.submit->jobs=1;g.submit->hung=true;g.submit->table=app.s.vm();
    CHECK(before(&ws,true)==kIOReturnTimeout && g.lock->mine() && slept==5000);IOLockUnlock(g.lock);
    printf("PASS clients: one WindowServer, N apps, a place given back, no drain without apps or when the GPU switches\n");
    printf("PASS clients: %u table changes over %u hangs, never over a job, lock held into the submission; an unrescued hang gives up after %u ms\n",switches.load(),hangs.load(),slept.load());
}
