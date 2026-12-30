// SPDX-License-Identifier: BSD-2-Clause-Patent
// LTPO: slow the panel's own refresh while nothing is drawn, 120 -> 60 -> 10
// -> 1 Hz, and be back at 120 Hz before the next frame. PongDpu.h includes
// this at its end. kern.pong_ltpo: 0 off, 1/10/60 = automatic and never below
// that rate, 201/210/260 = straight to 1/10/60 Hz after 100 ms without a frame.
//
// Commands are those of Nothing's set_refresh_rate() (nt_display.c, LineageOS
// android_kernel_nothing_sm8475-modules 8bb924988b7a), which slows this panel
// while Android stays in its 120 Hz mode. In its order, with the bytes of the
// switch-*-command strings in dts/board17.dts:
//    60 Hz  5a 01 (TE follows)       6d 00 00  2f 30
//    10 Hz  5a 00 (TE does not)      6d 07 00  2f 30
//     1 Hz  (5a 00 left from 10 Hz)  6d 05 00  2f 30
//   120 Hz  2f 00
// The panel keeps its 120 Hz base scan and leaves out refreshes. So page 0 and
// "6f c5; ba" of the mode switch commands stay as the 120 Hz timing set them.
//
// The way down is only for the worker thread. The way up is for whoever is
// first: the worker after a touch or a queued swap, the panel worker before a
// brightness command, the display gate before a frame. All under the link lock.
#pragma once
#include <kern/sched_prim.h>
namespace PongLtpo {
using PongDpu::Driver;
using PongVsync::Counter;
enum Why : unsigned { Touched, Queued, Flip, Panel, Off, Whys };
enum Fault : unsigned { None, Slower, Faster, NoEdge };
constexpr unsigned HoldMs=100, To60Ms=500, To10Ms=1500, To1Ms=4000;
constexpr uint32_t Second=19200000, OnePeriod=166720*9/8, // counter ticks, one refresh and some slack
    Limit=Second*5/2; // two refreshes at 1 Hz and a half: then the panel ignores 2f 00
static unsigned mode, hz=120, fault, returning, resend, wake, started, why;
static unsigned kept;           // edges one refresh apart since the panel was slowed
static uint32_t toldAt;         // counter when the panel had its last rate command
static unsigned from, first;    // the slow rate it comes back from; an edge has come since 2f 00, 2 = within one refresh
static unsigned resent;         // how often 2f 00 had to be sent again
static unsigned proven[3];      // returns in a row whose second edge came one refresh after the first
static bool holding;            // display gate: a frame waits in beforeFrame()
static unsigned trouble, troubleIrq, troubleStatus; // what stopped the last failed command
static uint64_t activeAt, rateAt;
static struct {
    Counter down[3], up[Whys], busy, downUs, downMax, upUs, upMax;
    Counter gapUs, firstUs, backUs, backMax, waits, waitUs, waitMax, again, ms[4];
} count;
template<class T> static T get(const T &v) {return __atomic_load_n(&v,__ATOMIC_SEQ_CST);}
template<class T,class V> static void set(T &v,V n) {__atomic_store_n(&v,T(n),__ATOMIC_SEQ_CST);}
static uint32_t counter() {
    uint64_t now;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(now));
    return uint32_t(now);
}
static unsigned micro(uint32_t ticks) {return unsigned(uint64_t(ticks)*10/192);}
static unsigned step(unsigned rate) {return rate==60?0:rate==10?1:rate==1?2:3;}
static void timed(Counter &last,Counter &most,uint64_t begin) {
    const unsigned us=unsigned(PongDpu::micros()-begin);
    last.set(us);
    if(us>most.get())most.set(us);
}
static unsigned msSince(uint64_t at) {
    const uint64_t now=mach_absolute_time();
    uint64_t ns=0;
    if(now>at)absolutetime_to_nanoseconds(now-at,&ns);
    return ns>=1000000ull*UINT32_MAX?UINT32_MAX:unsigned(ns/1000000);
}

// One panel command from the DSI FIFO: PanelDsi::send (Panel/Dsi.h), the same
// registers in the same order. Different: the display driver's own mapping
// with guarded access, no frame may be on the link, and it first looks every
// 5 us because the display work loop may be waiting for it. After a fault an
// error bit does not stop the way back to 120 Hz.
enum Result : unsigned { Sent, Refused, Broken }; // Broken: the transfer may still be running
static bool clocks(Driver &d) {
    static constexpr unsigned branch[]={0xa4,0x28,0x2c,0x38,0x04};
    unsigned v;
    if(!d.cc.read(0x1000,v) || v==~0u || !(v>>31))return false;
    for(unsigned reg:branch)if(!d.cc.read(reg,v) || v>>31 || !(v&1))return false;
    return true;
}
static Result stuck(unsigned at,unsigned irq,unsigned status,Result r) {
    trouble=at;troubleIrq=irq;troubleStatus=status;return r;
}
static Result send(Driver &d,unsigned header,unsigned data,unsigned words) {
    constexpr unsigned Ctrl=4, Status=8, Dma=0x3c, Len=0x4c, Trigger=0x84, Go=0x90, Irq=0x110,
        Pattern=0x15c, Data=0x17c, ResetFifo=0x1ec;
    constexpr unsigned Busy=2, InFrame=4, Done=1, Error=1u<<24, Enables=0xa222aa02u, Fifo=0x30006;
    auto &h=d.dsi;
    unsigned version,ctrl,status=0,dma,len,trigger,pattern,irq=0;
    const unsigned fatal=get(fault)?0:Error;
    if(!clocks(d) || !h.read(0,version) || !h.read(Ctrl,ctrl) || !h.read(Status,status) || !h.read(Dma,dma) ||
       !h.read(Len,len) || !h.read(Trigger,trigger) || !h.read(Pattern,pattern) || !h.read(Irq,irq))return stuck(1,irq,status,Refused);
    if(version>>16!=0x2006 || (ctrl&0x1f5)!=0x1f5 || (status&(Busy|InFrame)) || (pattern&7) || (irq&fatal))
        return stuck(2,irq,status,Refused);
    if((irq&(Done|Error)) && (!h.put(Irq,(irq&Enables)|Done|Error) || !h.read(Irq,irq) || (irq&(Done|fatal))))
        return stuck(3,irq,status,Refused);
    const unsigned config=(dma&~0xe5000000u)|0x10000000u;
    Result result=stuck(4,irq,status,Refused);
    if(h.put(Trigger,(trigger&~7u)|4u|0x1000u) && h.put(Pattern,Fifo) && h.put(Data,header) && h.put(Data,data) &&
       h.put(Dma,config) && h.put(Len,words*4) &&
       h.is(Pattern,Fifo) && h.is(Dma,config) && h.is(Len,words*4)) {
        const uint64_t begin=PongDpu::micros();
        h.put(Go,1);
        for(;;) {
            const uint64_t us=PongDpu::micros()-begin;
            if(!h.read(Irq,irq) || !h.read(Status,status) || us>50000)
                return stuck(6,irq,status,Broken); // leave the FIFO alone
            if((irq&Done) && !(status&Busy))break;
            if(us<300)IODelay(5);
            else IOSleep(1);
        }
        h.put(Irq,(irq&Enables)|Done);
        result=irq&fatal?stuck(5,irq,status,Refused):Sent;
    }
    h.put(Pattern,0);
    h.put(ResetFifo,1);IODelay(1);h.put(ResetFifo,0);
    h.put(Dma,dma);h.put(Len,len);h.put(Trigger,trigger);
    if(pattern)h.put(Pattern,pattern);
    return result;
}
// DCS short write with one parameter (0x15), and the one long write (0x39).
static Result put(Driver &d,unsigned reg,unsigned value) {return send(d,0x80150000|value<<8|reg,0,1);}
static Result tell(Driver &d,unsigned rate) {
    if(rate==120)return put(d,0x2f,0x00);
    const unsigned skip=rate==60?0x00:rate==10?0x07:0x05;
    Result r=put(d,0x5a,rate==60);
    if(r==Sent)r=send(d,0xc0390003,0xff00006d|skip<<8,2);
    if(r==Sent)r=put(d,0x2f,0x30);
    return r;
}

// Everything down to beforePanel() runs with the link lock held.
static void told(unsigned rate) {
    const uint64_t now=mach_absolute_time();
    uint64_t ns=0;
    if(rateAt)absolutetime_to_nanoseconds(now-rateAt,&ns);
    count.ms[step(get(hz))].add(unsigned(ns/1000000));
    set(rateAt,now);
    set(toldAt,counter());
    if(rate==120) {
        if(get(hz)!=120)set(from,step(get(hz)));
        set(first,0);set(resent,0);set(returning,1);
    } else {set(returning,0);set(kept,0);}
    set(hz,rate);
}
static void broke(Driver &d,unsigned what,Result r) {
    // Off until the next boot. The panel must not stay slow: try again if the
    // link is free. A transfer in doubt ends all panel commands, as in Panel.h.
    set(mode,0);
    if(!get(fault))set(fault,what*10+trouble);
    unsigned tries=0;
    for(;r==Refused && tries<5;tries++) {IODelay(200);r=tell(d,120);}
    if(r==Broken) {PongDpu::dcsFailed=true;PongDpu::stats.dcsError.add();}
    else set(resend,1); // the worker sends 2f 00 once more, and 5a 00
    IOLog("pong-ltpo: off until reboot, fault=%u irq=%x status=%x rate=%u 120Hz=%s tries=%u\n",get(fault),
          troubleIrq,troubleStatus,get(hz),r==Sent?"sent":r==Refused?"refused":"in doubt",tries);
}
static void faster(Driver &d,unsigned by) {
    if(get(hz)==120)return;
    const uint64_t begin=PongDpu::micros();
    const Result r=tell(d,120);
    if(r!=Sent)broke(d,Faster,r);
    told(120);
    count.up[by].add();
    timed(count.upUs,count.upMax,begin);
}
static bool fresh(uint32_t stamp,uint32_t age) { // an edge from after the last command
    const uint32_t at=get(toldAt);
    return int32_t(stamp-at)>0 || (age<OnePeriod && counter()-at>Second/10);
}
static void lost() {
    set(returning,0);set(mode,0);
    if(!get(fault))set(fault,NoEdge*10);
    set(resend,1);
    IOLog("pong-ltpo: the panel's edges did not come back after 2f 00, off until reboot\n");
}
// What the panel's edges say, on the display gate: from the clock's tick and
// from a frame that waits. It is back at 120 Hz with two edges one refresh apart.
static void edge(uint32_t stamp,uint32_t age) {
    static uint32_t last, firstAt, looked;
    static bool steady;
    const uint32_t now=counter(), away=now-looked;
    looked=now;
    // The display slept before two edges were seen: look at it afresh.
    if(away>Second/4 && get(returning) && now-get(toldAt)>Second/4) {set(first,0);set(resent,0);set(toldAt,now);}
    if(stamp!=last) {
        steady=stamp-last<OnePeriod;
        count.gapUs.set(micro(stamp-last));
        last=stamp;
        if(!steady)set(kept,0);
        else if(get(hz)!=120)__atomic_add_fetch(&kept,1u,__ATOMIC_SEQ_CST);
    }
    if(age>=OnePeriod) {steady=false;set(kept,0);}
    if(!get(returning))return;
    const uint32_t since=now-get(toldAt);
    if(!fresh(stamp,age)) {
        if(since>Limit)lost();
        return;
    }
    if(!get(first)) {
        firstAt=stamp;
        count.firstUs.set(micro(stamp-get(toldAt)));
        set(first,stamp-get(toldAt)<OnePeriod?2:1);
    }
    unsigned &good=proven[get(from)];
    if(steady) {
        good=stamp-firstAt<OnePeriod && !get(resent)?good+1:0;
        set(returning,0);
        const unsigned us=micro(stamp-get(toldAt));
        count.backUs.set(us);
        if(us>count.backMax.get())count.backMax.set(us);
    } else if(since>Limit) {good=0;lost();}
}
// No frame is on the link or waits for its edge.
static bool clear(Driver &d) {
    unsigned irq,status;
    return d.rd(0x14,irq) && (!d.outstanding || (irq&Driver::Pp0)) && d.dsi.read(8,status) && !(status&6);
}
// Nothing reads the panel's answers. No edges 0.4 and 0.8 s after 2f 00: in case it was lost, again.
static void remind(Driver &d) {
    const unsigned n=get(resent);
    if(!get(returning) || n>=2 || uint32_t(counter()-get(toldAt))<=Second*2/5*(n+1) || !clear(d))return;
    set(resent,n+1);count.again.add();
    const Result r=tell(d,120);
    if(r!=Sent)broke(d,Faster,r);
}
// Before every transaction with the display controller. A frame started
// between two edges of a slow panel would wait longer than the 42 ms after
// which the driver gives up, and giving up needs edges too. So wait here until
// the edges are back. That is over already if a touch or the queued swap came
// early enough, and there is no wait if the edges never got sparse. A first
// edge within one refresh is enough once it was the start of 120 Hz three
// times in a row, but not on the way back to the GOP: nothing catches a miss there.
static void beforeFrame(Driver &d) {
    set(activeAt,mach_absolute_time());
    faster(d,Flip);
    if(!get(returning))return;
    const uint64_t begin=PongDpu::micros();
    for(;;) {
        uint32_t stamp,age;
        if(PongDpu::dcsFailed || !d.panelEdge(stamp,age,~0u))break; // cannot tell
        if(!holding && get(kept)>=12 && age<OnePeriod)break;
        edge(stamp,age);
        if(!get(returning) || (get(first)==2 && !d.undoing && age<OnePeriod && proven[get(from)]>=3))break;
        const uint64_t us=PongDpu::micros()-begin;
        if(us>micro(Limit)) {lost();break;}
        if(!holding) {holding=true;count.waits.add();}
        remind(d);
        d.nap();
    }
    holding=false;
    timed(count.waitUs,count.waitMax,begin);
}
static bool held() {return holding;} // Driver::landed(): the frame hasn't started yet
static void beforePanel() {
    set(activeAt,mach_absolute_time());
    faster(PongDpu::device,Panel);
}

// The clock on the display gate. While this is true it runs on from the last
// edge with the period it has measured, however old that edge is.
static bool sparse() {return get(hz)!=120 || get(returning);}
// Whether the clock's edges are the panel's, for the touch reader.
static bool known() {return !sparse() || get(kept)>=12;}

static void post(unsigned by) {
    set(why,by);
    if(!__atomic_exchange_n(&wake,1u,__ATOMIC_SEQ_CST))thread_wakeup(reinterpret_cast<event_t>(&wake));
}
// A frame is coming. Any thread, never waits.
static void active(unsigned by) {
    set(activeAt,mach_absolute_time());
    if(get(hz)!=120)post(by);
}
// At 60 Hz the driver still gets its edges in time if 2f 00 does nothing. From
// 10 Hz on a frame would be lost and the display with it. So 10 Hz only after
// a good return from 60 Hz since the boot, and 1 Hz only after one from 10 Hz.
static bool allowed(unsigned rate) {return rate==10?get(proven[0]):rate==1?get(proven[1]):true;}
static unsigned target(unsigned &ms) {
    const unsigned m=get(mode), idle=msSince(get(activeAt));
    static constexpr struct {unsigned ms,hz;} steps[]={{To60Ms,60},{To10Ms,10},{To1Ms,1}};
    ms=1000;
    if(!m || get(fault))return 120;
    if(m>200) {
        if(idle>=HoldMs)return m-200;
        ms=HoldMs-idle;return 120;
    }
    unsigned rate=120;
    for(const auto &s:steps) {
        if(s.hz<m || !allowed(s.hz))break;
        if(idle<s.ms){ms=s.ms-idle;break;}
        rate=s.hz;
    }
    return rate;
}
// The panel is at the slowest rate it may have now, and no change is under way.
static bool rests() {
    unsigned ms;
    const unsigned rate=target(ms), now=get(hz);
    return get(mode) && !get(fault) && !get(returning) && now!=120 && rate==now && ms==1000;
}
// Only from a panel at a proven 120 Hz: zero-copy with manual starts, the last
// frame has landed, and the clock follows the edges.
static bool landed(Driver &d) {
    const unsigned us=PongVsync::pace.periodUs.get();
    return !get(returning) && d.live() && d.manual && PongDpu::early() && !PongDpu::dcsFailed && !PongDpu::linkUnsafe &&
        PongVsync::counts.running.get() && d.nextEdge && us>=8000 && us<=9400 && clear(d);
}
static bool slower(unsigned rate) {
    auto &d=PongDpu::device;
    IOLock *lock=__atomic_load_n(&PongDpu::linkLock,__ATOMIC_ACQUIRE);
    if(!lock || !IOLockTryLock(lock))return false;
    unsigned ms;
    const bool go=landed(d) && target(ms)==rate;
    if(go) {
        const uint64_t begin=PongDpu::micros();
        const Result r=tell(d,rate);
        told(rate);
        count.down[step(rate)].add();
        if(r!=Sent) {broke(d,Slower,r);told(120);}
        timed(count.downUs,count.downMax,begin);
    }
    IOLockUnlock(lock);
    return go;
}
static void worker(void *,wait_result_t) {
    auto &d=PongDpu::device;
    unsigned later=20; // a sleeping display can take hours
    for(;;) {
        const bool again=get(resend);
        unsigned ms;
        const unsigned rate=target(ms), now=get(hz);
        if(again || (rate==120 && now!=120)) {
            IOLock *lock=PongDpu::enterLink(true);
            const bool off=PongDispGate::isClosed(pong_display_gate); // no power: the panel's wake ends its slow rate too
            if(!off)PongDpu::quiet();
            const bool go=lock && !off && (PongDpu::dcsFailed || !d.live() || clear(d));
            if(go) {
                set(resend,0);
                faster(d,again?unsigned(Off):get(why));
                // Written 0, or a refused command: the start of stock's switch to 120 Hz, whatever we think the panel does.
                if(again && d.live() && !PongDpu::dcsFailed) {
                    Result r=put(d,0x2f,0x00);
                    if(r==Sent)r=put(d,0x5a,0x00);
                    IOLog("pong-ltpo: 2f 00, 5a 00 result=%u\n",unsigned(r));
                    if(r==Broken)broke(d,Faster,r);
                }
            }
            if(lock)IOLockUnlock(lock);
            if(go)continue;
            ms=off?1000:20;
        } else if(rate!=now) {
            if(slower(rate)) {later=20;continue;}
            count.busy.add();
            ms=later;
            later=later<80?later*2:d.live()?160:1000;
        } else later=20;
        if(get(returning) && d.live()) {
            if(ms>200)ms=200;
            IOLock *lock=__atomic_load_n(&PongDpu::linkLock,__ATOMIC_ACQUIRE);
            if(lock && IOLockTryLock(lock)) { // else a frame has it, and does this itself
                if(!PongDpu::dcsFailed)remind(d);
                IOLockUnlock(lock);
            }
        }
        if(__atomic_exchange_n(&wake,0u,__ATOMIC_SEQ_CST))continue;
        assert_wait_timeout(reinterpret_cast<event_t>(&wake),THREAD_UNINT,ms,kMillisecondScale);
        if(__atomic_exchange_n(&wake,0u,__ATOMIC_SEQ_CST))clear_wait(current_thread(),THREAD_AWAKENED);
        else thread_block(THREAD_CONTINUE_NULL);
    }
}
static int format(char *buf,size_t size,int used) {
    if(used<0 || size_t(used)>=size)return used;
    const auto &c=count;
    const uint64_t at=get(rateAt);
    unsigned ms[4];
    for(unsigned i=0;i<4;i++)ms[i]=c.ms[i].get()+(at && i==step(get(hz))?msSince(at):0);
    const int n=snprintf(buf+used,size-used," ltpo=%u panelHz=%u ltpoFault=%u down=%u/%u/%u up=%u/%u/%u/%u/%u busy=%u downUs=%u/%u upUs=%u/%u "
        "gapUs=%u firstUs=%u backUs=%u/%u edgeWaits=%u edgeWaitUs=%u/%u again=%u proven=%u/%u/%u msAt=%u/%u/%u/%u",
        get(mode),get(hz),get(fault),c.down[0].get(),c.down[1].get(),c.down[2].get(),
        c.up[Touched].get(),c.up[Queued].get(),c.up[Flip].get(),c.up[Panel].get(),c.up[Off].get(),c.busy.get(),
        c.downUs.get(),c.downMax.get(),c.upUs.get(),c.upMax.get(),c.gapUs.get(),c.firstUs.get(),c.backUs.get(),c.backMax.get(),
        c.waits.get(),c.waitUs.get(),c.waitMax.get(),c.again.get(),get(proven[0]),get(proven[1]),get(proven[2]),ms[3],ms[0],ms[1],ms[2]);
    if(n>=0 && size_t(n)<size-used)return used+n;
    buf[used]=0; // never lose the line because of these
    return used;
}
} // namespace PongLtpo
extern "C" void pong_ltpo_touch(void) {PongLtpo::active(PongLtpo::Touched);}
extern "C" int pong_ltpo_mode(void) {return int(PongLtpo::get(PongLtpo::mode));}
extern "C" int pong_ltpo_request(int n) {
    using namespace PongLtpo;
    if(n!=0 && n!=1 && n!=10 && n!=60 && n!=201 && n!=210 && n!=260)return EINVAL;
    if(n && get(fault))return EIO;
    if(n>200 && !allowed(unsigned(n)-200))return EAGAIN; // first 260, then 210, then 201
    if(n && !__atomic_exchange_n(&started,1u,__ATOMIC_SEQ_CST)) {
        thread_t t=nullptr;
        if(kernel_thread_start(worker,nullptr,&t)!=KERN_SUCCESS) {set(started,0);return EAGAIN;}
        thread_deallocate(t);
    }
    if(!get(started))return 0;
    if(!get(rateAt))set(rateAt,mach_absolute_time());
    set(activeAt,mach_absolute_time());
    set(mode,n);
    if(!n)set(resend,1);
    post(Off);
    return 0;
}
