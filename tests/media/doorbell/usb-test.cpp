// SPDX-License-Identifier: BSD-2-Clause-Patent
// The USB worker, the network worker and the interrupt part, the real sources (cut out by run.sh), against a model of the DWC3 and of
// the host behind the cable. Real threads, real time. The model completes transfers a little later, writes events, holds the interrupt
// line up while there are events and the mask bit is 0, and plays the interrupt controller. In most scenarios the sleeps are stretched to
// 3 s, so whatever nobody has rung for arrives late enough to be noticed.
#include <atomic>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#include "kernel.h"
#include "Dwc3Registers.h"
#include "PongNet.h"
#include "Ncm16.h"
#include "PongUsbIrq.h"
PongNet::State PongNet::net;
extern "C" {
unsigned host_bootarg=2;
_Thread_local int host_preemption;
void host_allow(int);void host_status(char *,size_t);unsigned host_late(void);unsigned host_naps(void);
void pong_log_knock(void);
}
static uint64_t us() {return mach_absolute_time()/1000;}
static void IODelay(unsigned n) {delay(int(n));}
static void IOSleep(unsigned ms) {usleep(ms*1000);}
static void log(const char *text);
__attribute__((format(printf,1,2))) static void IOLog(const char *f,...)
{
    char line[512];
    va_list v;va_start(v,f);vsnprintf(line,sizeof line,f,v);va_end(v);
    log(line);
}
[[noreturn]] static void die(const char *f,...)
{
    va_list v;va_start(v,f);vprintf(f,v);va_end(v);puts("");
    char text[400];host_status(text,sizeof text);puts(text);
    fflush(stdout);_exit(1);
}
template<class T> static T min(T a,T b) {return a<b?a:b;}

// ---- The controller ----
struct Fault {bool dead,stuck,hollow;unsigned drop;uint64_t diesAt;};
static Fault fault;
alignas(4096) static uint8_t ram[0x10000];
struct Dwc3 {
    std::mutex lock;
    std::atomic<uint32_t> regs[0x10000/4];
    unsigned head=0;
    std::atomic<unsigned> events{0};
    struct Job {bool on;uint32_t trb;uint64_t when;} job[32]={};
    std::minstd_rand dice{7};
    // The interrupt controller
    void (*handler)(void *)=nullptr;
    std::atomic<bool> masked{false},quit{false},asserted{false};
    std::atomic<unsigned> delivered{0},dropped{0};
    std::function<void(unsigned ep,volatile uint8_t *data,unsigned &size,uint32_t &control)> complete;
    std::function<unsigned(volatile uint8_t *)> netOut,serialOut;

    uint32_t read(unsigned o) {
        if (o==DWC3_GEVNTCOUNT(0)) return events;
        if (o==DWC3_DSTS) return halted?DWC3_DSTS_DEVCTRLHLT:0;
        return regs[o/4];
    }
    std::atomic<bool> halted{false};
    std::atomic<unsigned> writers{0};                   // the model waits for the CPU, never the other way round
    void write(unsigned o,uint32_t v) {
        writers++;
        std::lock_guard<std::mutex> g(lock);
        writers--;
        if (o==DWC3_GEVNTCOUNT(0)) {assert(v<=events);events-=v;return;}
        if (o==DWC3_DCTL && !(v&DWC3_DCTL_RUN_STOP)) halted=true;
        for (unsigned ep=0;ep<32;ep++) if (o==DWC3_DEPCMD(ep)) {
            assert(v&DWC3_DEPCMD_CMDACT);
            assert((v&15)==DWC3_DEPCMD_STARTTRANSFER);
            assert(!job[ep].on);
            const uint32_t trb=regs[DWC3_DEPCMDPAR1(ep)/4];
            job[ep]={true,trb,(ep==2||ep==6)?0:us()+20+dice()%200};
            regs[o/4]=(ep+1)<<16;
            return;
        }
        regs[o/4]=v;
    }
    void event(uint32_t e) {
        *reinterpret_cast<volatile uint32_t *>(ram+head)=e;
        head=(head+4)&0xfff;
        events+=4;
    }
    void finish(unsigned ep,Job &j) {                   // with the lock
        auto t=reinterpret_cast<volatile uint32_t *>(ram+j.trb);
        unsigned size=t[2],at=t[0];
        unsigned left=0;
        if (ep==3||ep==7) sent(ep,ram+at,size);
        else if (ep==2) {unsigned n=serialOut?serialOut(ram+at):0;if (!n) return;left=size-n;}
        else if (ep==6) {unsigned n=netOut?netOut(ram+at):0;if (!n) return;left=size-n;}
        t[2]=left;
        t[3]=t[3]&~DWC3_TRB_CTRL_HWO;
        j.on=false;
        event(ep<<1|DWC3_DEPEVT_XFERCOMPLETE<<6);
    }
    std::function<void(unsigned,volatile uint8_t *,unsigned)> sent;
    void run() {
        bool dropping=false;
        while (!quit) {
            while (writers) {}
            {
                std::lock_guard<std::mutex> g(lock);
                const uint64_t now=us();
                for (unsigned ep=2;ep<32;ep++) if (job[ep].on && now>=job[ep].when && events<0x800) finish(ep,job[ep]);
            }
            const bool quiet=regs[DWC3_GEVNTSIZ(0)/4]>>31;
            const bool line=(events && !quiet) || (fault.stuck && handler && delivered) || (fault.hollow && handler && !quiet);
            asserted=line;
            if (!line) dropping=false;
            else if (handler && !masked && !dropping) {
                if (fault.dead || (fault.diesAt && us()>=fault.diesAt)) continue;
                if (fault.drop && !(dice()%fault.drop)) {dropping=true;dropped++;continue;}
                std::this_thread::sleep_for(std::chrono::microseconds(dice()%8));
                // The worker may have taken the events meanwhile. Then the line is down, and nothing is delivered.
                if (!fault.stuck && !fault.hollow && (!events || regs[DWC3_GEVNTSIZ(0)/4]>>31)) continue;
                delivered++;
                handler(nullptr);
            }
            else if (!events) delay(1);
        }
    }
};
static Dwc3 dwc;
static std::atomic<unsigned> attached{0};
extern "C" int armcpu_spi_attach(uint32_t id,bool edge,void (*f)(void *),void *,uint32_t *,uint64_t *)
{
    assert(id==165 && !edge);
    attached++;
    dwc.handler=f;
    return 0;
}
extern "C" int armcpu_spi_mask(uint32_t id,bool on) {assert(id==165);dwc.masked=on;return 0;}
struct Map {
    volatile uint32_t *p;
    int kind;
    uint32_t r(unsigned o) {return kind==0?dwc.read(o):kind==1?0x7fffffffu:0;}
    void w(unsigned o,uint32_t v) {if (kind==0) dwc.write(o,v);}
};

// ---- The RAM log ----
constexpr unsigned LogCap=((0x200000u-12)/8u&~15u)-32;
static std::vector<uint8_t> logData(LogCap);
static std::mutex logLock;
static uint64_t logTotal;
static std::vector<uint64_t> lineAt;                    // when each test line was written
extern "C" int pong_ramlog_snapshot(uint32_t i,uint32_t cap,volatile const uint8_t **data,uint64_t *total)
{
    assert(cap==LogCap);
    std::unique_lock<std::mutex> g(logLock,std::try_to_lock);
    if (i || !g) return 0;
    *data=logData.data();*total=logTotal;
    return 1;
}
extern "C" uint32_t pong_ramlog_drops(void) {return 0;}
static inline uint8_t maskOf(uint32_t at)
{
    uint32_t h=at*0x9e3779b1u+0x6a09e667u;
    h^=h>>16;h*=0x85ebca6bu;h^=h>>13;h*=0xc2b2ae35u;h^=h>>16;
    return uint8_t(h);
}
static void log(const char *text)
{
    {
        std::lock_guard<std::mutex> g(logLock);
        for (;*text;text++,logTotal++) logData[logTotal%LogCap]=uint8_t(*text)^maskOf(uint32_t(logTotal%LogCap));
    }
    pong_log_knock();
}

// ---- What else PongUsb.cpp needs ----
namespace PongTouch {
static void checkDeadline(uint64_t) {}
static void beforeReset() {}
}
extern "C" void pong_run_session(unsigned) {}
extern "C" bool pong_run_offer(uint32_t,uint32_t,const char *) {return false;}
namespace PongUsb {
constexpr unsigned kQsHsPhyCtrl=0,kQsSsPhyCtrl=0;
constexpr uint32_t kHsSession=(1u<<20)|(1u<<28),kSsSession=1u<<24;
static Map core{reinterpret_cast<volatile uint32_t *>(dwc.regs),0},qscratch{nullptr,1},smmu{nullptr,2};
static volatile uint8_t *dmaVirt=ram;
static uint64_t physical=0;
static unsigned smmuBank=0,smmuPages=0,smmuSlot=0;
static const char *failureReason,*decision;
static bool faultsClear(unsigned) {return true;}
static void replayDump(unsigned) {}
static void warmReset() {PongTouch::beforeReset();}
// The host role is off, as it is without its boot argument. usb-host/role-test.cpp has its logic.
static bool hostArmed;
static void armHost() {}
static bool hostRole(uint64_t) {return hostArmed;}
extern "C" bool pong_usb_active(void) {return true;}
// Only what a rest does to the interrupt: closed while the port stands still, then opened again. usb-host/rest-test.cpp has the rest of it.
namespace Rest {
static bool wanted;
static unsigned rests;
static bool round()
{
    static uint64_t next,until;
    const uint64_t now=us();
    if (!wanted) return false;
    if (until) {
        if (now<until) return true;
        until=0;next=now+300000;rests++;
        pong_usbirq_again();
        return false;
    }
    if (!next) next=now+1000000;
    if (now<next) return false;
    pong_usbirq_close();
    until=now+60000;
    return true;
}
}
#include "usb-worker.inc"
}

// ---- The network interface ----
static std::atomic<unsigned> linkSpeed{0};
static std::atomic<uint64_t> delivered{0};
static std::atomic<uint64_t> worstIn{0};
static void worst(std::atomic<uint64_t> &w,uint64_t v) {if (v>w) w=v;}
struct PongEthernet {
    bool forced=false;
    bool link(unsigned speed) {linkSpeed=speed;return true;}
    bool deliver(const PongNet::Frame *f,unsigned length) {
        uint64_t n,at;
        memcpy(&n,f->data+14,8);memcpy(&at,f->data+22,8);
        if (length!=60+n%1000 || n!=delivered) die("received frame %llu as number %llu",n,uint64_t(delivered));
        worst(worstIn,us()-at);
        delivered++;
        return true;
    }
    bool setProperty(const char *,const char *) {return true;}
};
static uint64_t uptimeMs() {return us()/1000;}
typedef int wait_result_t;
#include "net-worker.inc"

// ---- The host ----
static std::string heard;                               // the console, as it arrives
static size_t lines;
static std::atomic<uint64_t> linesIn{0},framesOut{0},worstLine{0},worstOut{0},unsafeLine{0};
static std::atomic<uint64_t> toDeliver{0},queuedIn{0};
static void take(char c)
{
    if (c!='\n') {heard+=c;return;}
    unsigned long long n,at;int unsafe;
    if (sscanf(heard.c_str(),"test %llu %llu %d",&n,&at,&unsafe)==3) {
        if (n!=lines) die("line %llu arrived as number %zu",n,lines);
        lines++;
        worst(unsafe?unsafeLine:worstLine,us()-at);
        linesIn++;
    } else if (heard.find("log bytes lost")!=std::string::npos) die("%s",heard.c_str());
    heard.clear();
}
static void hostTakes(unsigned ep,volatile uint8_t *data,unsigned size)
{
    if (ep==3) {for (unsigned i=0;i<size;i++) take(char(data[i]));return;}
    const unsigned count=(Ncm16::get16(data+16)-12)/4;
    assert(Ncm16::get16(data)==0x434e && count);
    for (unsigned i=0;i<count;i++) {
        const unsigned at=Ncm16::get16(data+20+4*i),length=Ncm16::get16(data+22+4*i);
        uint64_t n,when;
        memcpy(&n,const_cast<uint8_t *>(data)+at+14,8);memcpy(&when,const_cast<uint8_t *>(data)+at+22,8);
        if (n!=framesOut || length!=60+n%1000) die("sent frame %llu as number %llu",n,uint64_t(framesOut));
        worst(worstOut,us()-when);
        framesOut++;
    }
}
static unsigned hostSends(volatile uint8_t *p)
{
    unsigned count=unsigned(min<uint64_t>(toDeliver-queuedIn,8));
    if (!count) return 0;
    unsigned at=12+12+4*count;
    const unsigned table=12;
    memset(const_cast<uint8_t *>(p),0,at);
    Ncm16::put32(p,0x484d434e);Ncm16::put16(p+4,12);Ncm16::put16(p+10,table);Ncm16::put32(p+table,0x304d434e);Ncm16::put16(p+table+4,12+4*count);
    for (unsigned i=0;i<count;i++) {
        const uint64_t n=queuedIn++,now=us();
        const unsigned length=60+unsigned(n%1000);
        at=(at+3)&~3u;
        memset(const_cast<uint8_t *>(p)+at,0,length);
        memcpy(const_cast<uint8_t *>(p)+at+14,&n,8);memcpy(const_cast<uint8_t *>(p)+at+22,&now,8);
        Ncm16::put16(p+table+8+4*i,at);Ncm16::put16(p+table+10+4*i,length);
        at+=length;
    }
    Ncm16::put16(p+8,at);
    return at;
}

int main(int argc,char **argv)
{
    const std::string what=argc>1?argv[1]:"good";
    // One direction alone, and the next only when the last has arrived: no other ring makes up for a lost one.
    const bool exact=what=="log" || what=="out" || what=="in";
    const unsigned seconds=argc>2?unsigned(atoi(argv[2])):4;
    if (what=="dead") fault.dead=true;
    else if (what=="dies") fault.diesAt=us()+seconds*400000ull;
    else if (what=="flaky") fault.drop=40;
    else if (what=="stuck") fault.stuck=true;
    else if (what=="hollow") fault.hollow=true;
    else if (what=="off") host_bootarg=0;
    else if (what=="rest") PongUsb::Rest::wanted=true;
    else if (what!="good" && !exact && what!="toggle" && what!="halt") die("no such scenario");
    using namespace PongUsb;
    dwc.sent=hostTakes;dwc.netOut=hostSends;
    dwc.regs[DWC3_GEVNTSIZ(0)/4]=kEventBytes|1u<<31;
    // As after the enumeration, with the console and the network open.
    dumpStart=nowMs()-kInterruptAfterMs+200;
    nextReplay=sizeof replayTimes/sizeof replayTimes[0];
    configured=everConfigured=dtr=true;stage=Setup;packet=512;netAlt=1;
    transfers[0]={Active,1,8,0};
    PongNet::change(PongNet::kEnabled,PongNet::kEnabled);
    PongNet::change(PongNet::kSpeed,netRate());
    std::thread model([]{dwc.run();}),worker([]{pollDevice();}),network([]{PongEthernet c;networkWorker(&c,0);});
    network.detach();
    usleep(50000);

    std::atomic<bool> stop{false};
    // One producer for each direction.
    uint64_t written=0,out=0;
    std::thread logger([&]{
        if (exact && what!="log") return;
        std::minstd_rand dice(1);
        while (!stop) {
            char line[80];
            // One in 16 with preemption off: nobody rings then, the worker's own rhythm has to fetch it.
            const bool unsafe=!exact && what!="good" && !(dice()%16);
            snprintf(line,sizeof line,"test %llu %llu %d\n",written,us(),unsafe);
            host_preemption=unsafe;
            log(line);
            host_preemption=0;
            written++;
            if (exact) {const uint64_t from=us();while (linesIn<written) if (us()-from>10000000) die("line %llu never came",written);delay(int(dice()%200));}
            else if (!(dice()%8)) usleep(dice()%30000);
        }
    });
    std::thread sender([&]{
        if (exact && what!="out") return;
        std::minstd_rand dice(2);
        while (!stop) {
            using namespace PongNet;
            const uint64_t epoch=current();
            Frame *f=active(epoch)?reserve(net.tx,epoch):nullptr;
            if (!f) {usleep(100);continue;}
            const uint64_t now=us();
            memset(f->data,0,60);
            memcpy(f->data+14,&out,8);memcpy(f->data+22,&now,8);
            commit(f,unsigned(60+out%1000));
            pong_usbirq_frame();
            out++;
            if (exact) {const uint64_t from=us();while (framesOut<out) if (us()-from>10000000) die("frame %llu never went",out);delay(int(dice()%200));}
            else if (!(dice()%16)) usleep(dice()%20000);
        }
    });
    std::thread receiver([&]{
        if (exact && what!="in") return;
        std::minstd_rand dice(3);
        while (!stop) {
            // Not faster than the queue of 64 takes them: a full queue drops, as before.
            if (toDeliver-delivered<(exact?1:16)) toDeliver++;
            else if (exact) delay(int(dice()%100));
            else usleep(50);
            if (!exact && !(dice()%16)) usleep(dice()%20000);
        }
    });
    const uint64_t end=us()+seconds*1000000ull;
    while (us()<end) {
        usleep(20000+rand()%30000);
        if (what=="toggle") {host_allow(0);usleep(rand()%20000);host_allow(1);}
        if (what=="off" && us()>end-seconds*500000ull) host_allow(1);
        else if (what=="off" && attached) die("the interrupt was touched although switched off");
        if (what=="halt" && us()>end-seconds*500000ull) break;
    }
    if (what=="halt") {
        IOLog("last words\n");
        fault.hollow=true;                              // an event storm at the worst moment
        failed=true;
        worker.join();
        const unsigned irqs=dwc.delivered;
        usleep(200000);
        if (!dwc.masked || !(dwc.regs[DWC3_GEVNTSIZ(0)/4]>>31) || dwc.delivered>irqs+1) die("the interrupt is still on after the stop");
        printf("halted, interrupt off after %u\n",irqs);
        fflush(stdout);_exit(0);
    }
    stop=true;
    logger.join();sender.join();receiver.join();
    const uint64_t from=us();
    while (linesIn<written || framesOut<out || delivered<toDeliver)
        if (us()-from>12000000) die("missing: lines %llu of %llu, out %llu of %llu, in %llu of %llu",uint64_t(linesIn),written,uint64_t(framesOut),out,
            uint64_t(delivered),uint64_t(toDeliver));
    char text[400];host_status(text,sizeof text);
    const bool sleeps=strstr(text,"usb sleeps");
    const uint64_t limit=what=="dead"||what=="stuck"||what=="hollow"||what=="off"||what=="toggle"||what=="dies"||what=="flaky"?250:1000;
    printf("%s: %llu lines %llu ms (%llu ms unrung), %llu out %llu ms, %llu in %llu ms, irqs %u dropped %u; %s\n",what.c_str(),written,
        uint64_t(worstLine)/1000,uint64_t(unsafeLine)/1000,out,uint64_t(worstOut)/1000,uint64_t(delivered),uint64_t(worstIn)/1000,
        unsigned(dwc.delivered),unsigned(dwc.dropped),text);
    fflush(stdout);
    if (worstLine/1000>limit || worstOut/1000>limit || worstIn/1000>limit || unsafeLine/1000>limit) die("too late");
    if (what=="rest" && Rest::rests<5) die("only %u rests",Rest::rests);
    // Here the traffic goes on during a rest, so what waits at its end was not announced. On the phone nothing waits.
    if (what=="rest" && (!sleeps || !strstr(text,"off=no"))) die("the interrupt is not back after a rest");
    if (what=="good"||exact) {
        if (!sleeps || host_late() || !strstr(text,"off=no")) die("a good interrupt was not trusted");
    }
    if ((what=="dead"||what=="dies") && sleeps) die("a dead interrupt is trusted");
    if (what=="stuck" && strstr(text,"off=no")) die("a line that stays up was not switched off");
    if (what=="hollow" && !strstr(text,"off=empty")) die("a line without events was not switched off");
    if (what=="off" && !sleeps) die("did not start after it was switched on");
    if (written+out+delivered<300 || (!exact && (written<100 || out<100 || delivered<100))) die("hardly any traffic");
    _exit(0);
}
