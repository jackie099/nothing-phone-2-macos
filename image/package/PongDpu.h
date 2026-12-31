// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included once in the generated Legacy driver. The primary display gate
// owns all device state. sysctl only exchanges requests and counter words.
#pragma once
#include "PongSmmu.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include "PongDpuPlan.h"
#include "PongDispGate.h"
#include "PongColour.h"
extern "C" {
int pong_touch_ld32(uintptr_t,uint32_t *);
int pong_touch_ld64(uintptr_t,uint64_t *);
int pong_touch_st32(uintptr_t,uint32_t);
int pong_touch_st64(uintptr_t,uint64_t);
unsigned pong_touch_state(void);
unsigned pong_gpu_state(void);
uint32_t pong_metal_page(uint64_t,uint32_t);
uint64_t kvtophys(uintptr_t);
bool pong_panel_dark(void);
PongDispGate::Gate pong_display_gate;
}
namespace PongDpu {
using PongVsync::Counter;
static struct {
    Counter requested,level,ready,error,reason,restore,flips,copies,maps,hits,waits,escaped,refused;
    Counter hz,teHz,intfHz,frame,cmd,revision,dsictrl,tear,refresh,ctl,active,flush,pipe,version;
    Counter stride,fmt,unpack,op,group,smr,bank,cbar,cba2r,sctlr,fsr,irq,blocked;
    Counter lastUs,maxUs,sumUs,show,armed,mmio,where,srcStride,srcFmt;
    Counter width,height,planes,bytes,tagged,attr,wireStep,gcc,gdsc,ahb,mdp,byte,pclk,vsync,other,tc;
    Counter eligible,sampleUs,delta,mux,syncHeight,rdLine,wrLine,engine,countEn,routeMask,txn,waitStep;
    Counter tsCtl,tsEdges,tsTicks,tsHz;
    Counter cbWhy,cbOp,cbOff,cbWantHi,cbWantLo,cbGotHi,cbGotLo,cbUndo,cbEnable,ack;
    Counter prePage,wireCheck,wireOff,wireGot,wireWant;
    Counter check,checkOff,expect,seen,checkPhase,checkUndo,checkUs;
    Counter failFlush,failDsi,failIrq,failFrame,failRd,failWr;
    Counter startBit,liveAuto,dsiStatus,kicks,done,panelWait,dpuWait,dcs,dcsError;
    // Climb policy. hold belongs to the panel worker, order and autoOrder
    // to the sysctls (value+1, zero when taken), the rest to the gate.
    Counter hold,order,autoOrder,automatic,goal,phase,tries,good,waitMs;
    Counter climbs,drops,resumes,repeats,falls,lastFault,lastReason,lastWire,lastLatch;
    // Compressed front buffers.
    Counter decoder,pairs,paired,unpaired,unfit,packedMaps,packedFlips,packedErrors,packedDark,lastPacked;
    // Pictures larger than the panel.
    Counter shrunk,resizes,refills,shrinkFaults,shrinkSize,shrinkNow,image,differ,differOff,differWant,differGot,mdpCfg,pllL,pllAlpha;
} stats;
// Sticky first failure until a new survey. Keep the stage and the final
// sample together even when the GOP recovery immediately polls again.
enum Test : unsigned {
    Good, Read, Write, Ownership, Link, Pending, Frame, BusyOn, BusyOff, WriteLine,
    Auto, Tear, Start, PpClear, PpDone, FlushZero, Address, Row, Format, Size,
    Qseed, Revision, DsiCtrl, Engine, Counting, Mux, TearCheck, Height, Total,
    Compression, Smr, S2cr, Cbar, Cba2r, Sctlr, DsiFault, Foreign, BadClock,
    LastTest
};
static const char *testName(unsigned n) {
    static constexpr char names[][16]={
        "none","read","write","ownership","link","pending","frame","busyOn","busyOff","writeLine",
        "auto","tear","start","ppClear","ppDone","flush","address","row","format","size",
        "qseed","revision","dsiCtrl","engine","counting","mux","tearCheck","height","total",
        "compression","smr","s2cr","cbar","cba2r","sctlr","dsiFault","foreign","clock"
    };
    static_assert(sizeof(names)/sizeof(*names)==LastTest);
    return n<LastTest?names[n]:"unknown";
}
static void clearLatch() {
    stats.check.set(Good);stats.expect.set(0);stats.seen.set(0);stats.checkOff.set(0);
    stats.checkPhase.set(0);stats.checkUndo.set(0);stats.checkUs.set(0);
    stats.failFlush.set(0);stats.failIrq.set(0);stats.failDsi.set(0);
    stats.failFrame.set(0);stats.failRd.set(0);stats.failWr.set(0);
}
// This one process-lifetime, sleepable mutex covers panel FIFO operations
// and display transactions. The display gate is always OUTSIDE this lock.
// No HID, PM, registry or brightness callbacks under it. Never take it in
// a sysctl or interrupt. One instance even if the two workers start together.
static IOLock *linkLock;
static bool dcsFailed, linkUnsafe;
static IOLock *enterLink(bool panel) {
    IOLock *p=__atomic_load_n(&linkLock,__ATOMIC_ACQUIRE);
    if(!p) {
        IOLock *fresh=IOLockAlloc();
        if(!fresh)return nullptr;
        if(__atomic_compare_exchange_n(&linkLock,&p,fresh,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
            p=fresh;
        else IOLockFree(fresh);
    }
    if(!IOLockTryLock(p)) {
        (panel?stats.panelWait:stats.dpuWait).add();
        IOLockLock(p);
    }
    return p;
}
static void quiet();
struct Driver;
// kern.pong_dpu_scale: 1 the pipe's scaler shows pictures larger than the panel, 0 the CPU shrinks and copies them.
static unsigned scaling=1;
// What the pipe's clock ran at in the last survey, zero: unknown, no larger pictures. Before the first survey nothing is shown,
// but the climb there starts with steady frames that could be: ask no question of the clock yet.
static unsigned mdpHz=~0u;
static unsigned clockNow() {return __atomic_load_n(&mdpHz,__ATOMIC_RELAXED);}
// The size of a surface that the pipe can show on the whole panel, zero for every other.
static unsigned shape(uint64_t w,uint64_t h) {
    if(w==PongMode::Width && h==PongMode::Height)return raster();
    const unsigned size=w<=65535 && h<=65535?sizeOf(unsigned(w),unsigned(h)):0;
    return raster()==Full && shrinks(size,clockNow()) && __atomic_load_n(&scaling,__ATOMIC_RELAXED)?size:0;
}
extern "C" int pong_dpu_scale(int v) {
    if(v<0)return int(__atomic_load_n(&scaling,__ATOMIC_RELAXED));
    if(v>1)return EINVAL;
    __atomic_store_n(&scaling,unsigned(v),__ATOMIC_RELAXED);
    return 0;
}
extern "C" int pong_dpu_scale_format(char *buf,size_t capacity) {
    const auto &s=stats;
    const unsigned size=s.shrinkSize.get();
    return snprintf(buf,capacity,"on=%d now=%u src=%ux%u flips=%u resizes=%u refills=%u faults=%u mdpMHz=%u needMHz=%u needMBs=%u "
        "cfg=%x pll=%x,%x image=%x differ=%u off=%x want=%x got=%x",pong_dpu_scale(-1),s.shrinkNow.get(),wide(size),high(size),s.shrunk.get(),s.resizes.get(),
        s.refills.get(),s.shrinkFaults.get(),clockNow()==~0u?0:clockNow()/1000000,unsigned(mdpClock(size)/1000000),unsigned(mdpRate(size)/1000000),
        s.mdpCfg.get(),s.pllL.get(),s.pllAlpha.get(),s.image.get(),s.differ.get(),s.differOff.get(),s.differWant.get(),s.differGot.get());
}
// What macOS wants the panel's colours to be. WindowServer sends it from its own thread ahead of the frame it belongs to.
namespace Colour {
static IOLock *lock;
static PongColour::Wish wish=PongColour::Nothing;
static PongColour::Matrix asked=PongColour::carried(PongColour::Nothing,PongColour::White);
static Counter calls,changes,bad,ready,mixer,left,on;
static unsigned mode=1; // kern.pong_colour: 0 nothing, 1 macOS's wishes on a D65 white, 2 the same on the panel's own white
static void carry() {asked=PongColour::carried(wish,mode==1?PongColour::White:PongColour::Bare);}
static bool enter() {
    IOLock *p=__atomic_load_n(&lock,__ATOMIC_ACQUIRE);
    if(!p) {
        IOLock *fresh=IOLockAlloc();
        if(!fresh)return false;
        if(__atomic_compare_exchange_n(&lock,&p,fresh,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))p=fresh;
        else IOLockFree(fresh);
    }
    IOLockLock(p);
    return true;
}
static PongColour::Matrix wanted() {
    if(!__atomic_load_n(&mode,__ATOMIC_RELAXED) || !enter())return PongColour::Plain;
    const PongColour::Matrix m=asked;
    IOLockUnlock(lock);
    return m;
}
}
template<typename F> static int pong_dpu_wish(F change) {
    if(!Colour::enter())return kIOReturnNoMemory;
    change(Colour::wish);
    Colour::carry();
    IOLockUnlock(Colour::lock);
    Colour::calls.add();
    return kIOReturnSuccess;
}
// Night Shift.
extern "C" int pong_dpu_matrix(uint32_t place,const uint64_t (*m)[3][3]) {
    if(place!=PongColour::Place || !m)return kIOReturnUnsupported;
    return pong_dpu_wish([&](PongColour::Wish &w) {for(unsigned i=0;i<9;i++)w.night[i]=int64_t((*m)[i/3][i%3]);});
}
// Greyscale and the other colour filters: three offsets, nine factors, three offsets. WindowServer leaves the offsets zero. No
// matrix: no filter. An error would make WindowServer try again with every frame.
extern "C" int pong_dpu_filter(const void *matrix) {
    const int64_t *from=matrix?static_cast<const int64_t *>(matrix)+3:PongColour::Nothing.filter;
    return pong_dpu_wish([&](PongColour::Wish &w) {for(unsigned i=0;i<9;i++)w.filter[i]=from[i];});
}
// Invert colours, alone (1) or in grey (4).
extern "C" int pong_dpu_remap(uint32_t mode) {
    return pong_dpu_wish([&](PongColour::Wish &w) {w.inverse=mode==1 || mode==4;});
}
extern "C" int pong_dpu_colour(int v) {
    if(v<0)return int(__atomic_load_n(&Colour::mode,__ATOMIC_RELAXED));
    if(v>2)return EINVAL;
    if(!Colour::enter())return ENOMEM;
    __atomic_store_n(&Colour::mode,unsigned(v),__ATOMIC_RELAXED);
    Colour::carry();
    IOLockUnlock(Colour::lock);
    return 0;
}
// Factors in ten-thousandths: as macOS sent them, and as the controller gets them.
extern "C" int pong_dpu_colour_format(char *buf,size_t capacity) {
    PongColour::Wish w=PongColour::Nothing;
    PongColour::Matrix c=PongColour::Plain;
    if(Colour::enter()) {w=Colour::wish;c=Colour::asked;IOLockUnlock(Colour::lock);}
    size_t n=0;
    auto print=[&](int more) {if(more>0)n+=size_t(more);if(n>capacity)n=capacity;};
    print(snprintf(buf,capacity,"use=%d ready=%u mixers=%x left=%x calls=%u changes=%u on=%u bad=%u inverse=%u",pong_dpu_colour(-1),
        Colour::ready.get(),Colour::mixer.get(),Colour::left.get(),Colour::calls.get(),Colour::changes.get(),Colour::on.get(),
        Colour::bad.get(),unsigned(w.inverse)));
    for(unsigned k=0;k<30;k++) {
        static const char *const names[]={" night="," filter="," carried="," add="};
        const unsigned i=k%9;
        const int v=k<18?int(((k<9?w.night:w.filter)[i]>>16)*10000/65536):k<27?(int(c.word[3*(i%3)+i/3]<<14)>>14)*10000/32768:int(c.add[i]*10000/PongColour::One);
        print(snprintf(buf+n,capacity-n,"%s%d",i?i%3?",":"/":names[k/9],v));
    }
    return n<capacity?int(n):-1;
}
// Compressed (UBWC) front buffers. The GPU driver may draw a surface of WindowServer into a compressed companion, and names
// it here by the surface's first physical page. The flip then shows the companion. The surface itself is stale from then on:
// no copy, mirror or snapshot may read it. The driver asks for the mode every two seconds and goes back to the surface itself
// when it is not 2, so a fault here costs a moment of black and never the picture.
namespace Pairs {
struct Pair {uint64_t first;IOMemoryDescriptor *mem;Packed layout;};
static Pair pairs[16];
static IOLock *lock;
static uint64_t shown[Slots]; // first pages of the surfaces that are being flipped, for the driver's question
static unsigned sizes[Slots]; // and how large they are
static unsigned mode;         // 0 off, 1 apps, 2 WindowServer as well
static unsigned serving;      // the panel is reading surfaces of WindowServer by itself at this moment
static bool enter() {
    IOLock *p=__atomic_load_n(&lock,__ATOMIC_ACQUIRE);
    if(!p) {
        IOLock *fresh=IOLockAlloc();
        if(!fresh)return false;
        if(__atomic_compare_exchange_n(&lock,&p,fresh,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))p=fresh;
        else IOLockFree(fresh);
    }
    IOLockLock(p);
    return true;
}
static void leave() {IOLockUnlock(lock);}
static unsigned wanted() {return __atomic_load_n(&mode,__ATOMIC_RELAXED);}
static bool ready() {return wanted() && stats.decoder.get()==1;}
// A companion comes without the size of its picture. The driver only makes one for a surface that is being flipped.
static unsigned sizeAt(uint64_t first) {
    for(unsigned i=0;i<Slots;i++)if(__atomic_load_n(&shown[i],__ATOMIC_ACQUIRE)==first)return __atomic_load_n(&sizes[i],__ATOMIC_RELAXED);
    return raster();
}
// The caller owns a reference to what it gets.
static Pair find(uint64_t first) {
    Pair found={};
    if(!first || !stats.paired.get() || !enter())return found;
    for(auto &p:pairs)if(p.mem && p.first==first){found=p;p.mem->retain();break;}
    leave();
    return found;
}
static bool put(uint64_t first,IOMemoryDescriptor *mem,const Packed &layout) {
    if(!ready() || !first || (first&(Page-1)) || !mem || !layout.ok(sizeAt(first)) || layout.bytes>mem->getLength()) {
        stats.unfit.add();return false;
    }
    if(!enter())return false;
    Pair *at=nullptr;
    for(auto &p:pairs)if(p.mem && p.first==first){at=&p;break;}
    if(!at)for(auto &p:pairs)if(!p.mem){at=&p;break;}
    IOMemoryDescriptor *old=nullptr;
    if(at) {
        old=at->mem;mem->retain();*at={first,mem,layout};
        if(!old)stats.paired.add();
        stats.pairs.add();
    }
    leave();
    OSSafeReleaseNULL(old);
    return at!=nullptr;
}
// The driver draws into the surface itself again.
static void forget(uint64_t first) {
    if(!first || !stats.paired.get() || !enter())return;
    IOMemoryDescriptor *old=nullptr;
    for(auto &p:pairs)if(p.mem && p.first==first){old=p.mem;p={};stats.paired.set(stats.paired.get()-1);break;}
    leave();
    if(old)stats.unpaired.add();
    OSSafeReleaseNULL(old);
}
static void drop(IOMemoryDescriptor *mem) {
    if(!mem || !stats.paired.get() || !enter())return;
    unsigned n=0;
    for(auto &p:pairs)if(p.mem==mem){p={};++n;}
    if(n)stats.paired.set(stats.paired.get()-n);
    leave();
    while(n--)mem->release();
}
}
extern "C" bool native_adreno_dpu_ubwc_ready(void) {return Pairs::ready();}
extern "C" bool native_adreno_is_dpu_scanout_surface(uint64_t first) {
    if(first && Pairs::ready())for(auto &page:Pairs::shown)if(__atomic_load_n(&page,__ATOMIC_ACQUIRE)==first)return true;
    return false;
}
extern "C" bool native_adreno_note_ubwc_companion(uint64_t first,void *mem,uint32_t bytes,uint32_t pixels,uint32_t pitch,uint32_t flags) {
    return Pairs::put(first,static_cast<IOMemoryDescriptor *>(mem),{bytes,pixels,pitch,flags});
}
extern "C" void native_adreno_clear_ubwc_by_anchor(uint64_t first) {Pairs::forget(first);}
extern "C" void native_adreno_clear_ubwc_by_companion(void *mem) {Pairs::drop(static_cast<IOMemoryDescriptor *>(mem));}
// Compressed in place: every companion is announced so before it is paired, and so are compressed surfaces of apps. The panel only
// ever reads surfaces of WindowServer, which have no room for the flags, so there is nothing to remember.
extern "C" bool native_adreno_note_ubwc_surface(uint64_t,uint32_t,uint32_t,uint32_t,uint32_t) {return true;}
extern "C" void native_adreno_clear_ubwc_surface(uint64_t) {}
extern "C" int pong_ubwc(int v) {
    // While the CPU copies the picture nothing may be compressed, so the driver reads 0 then.
    if(v<0)return Pairs::ready() && __atomic_load_n(&Pairs::serving,__ATOMIC_ACQUIRE)?int(Pairs::wanted()):0;
    if(v>2)return EINVAL;
    if(v && stats.decoder.get()==2)return ENOTSUP;
    __atomic_store_n(&Pairs::mode,unsigned(v),__ATOMIC_RELEASE);
    return 0;
}
extern "C" int pong_ubwc_format(char *buf,size_t capacity) {
    const auto &s=stats;
    return snprintf(buf,capacity,"mode=%u serving=%u decoder=%u paired=%u pairs=%u unpaired=%u unfit=%u maps=%u flips=%u errors=%x dark=%u now=%u",
        Pairs::wanted(),__atomic_load_n(&Pairs::serving,__ATOMIC_RELAXED),s.decoder.get(),s.paired.get(),s.pairs.get(),
        s.unpaired.get(),s.unfit.get(),s.packedMaps.get(),s.packedFlips.get(),
        s.packedErrors.get(),s.packedDark.get(),s.lastPacked.get());
}
} // namespace PongDpu
namespace PongLtpo {
static void beforeFrame(PongDpu::Driver &);
static void beforePanel();
static bool held();
static int format(char *,size_t,int);
}
namespace PongDpu {
extern "C" int pong_panel_begin_dcs(void) {
    auto *p=enterLink(true);
    if(!p)return ENOMEM;
    if(PongDispGate::isClosed(pong_display_gate)) { // the display's power is off, or about to go
        IOLockUnlock(p);
        return EBUSY;
    }
    quiet();
    PongLtpo::beforePanel();
    if(linkUnsafe || stats.restore.get()==2 || dcsFailed) {
        IOLockUnlock(p);
        return EBUSY;
    }
    return 0;
}
extern "C" void pong_panel_end_dcs(bool ok,bool sent) {
    if(ok){if(sent)stats.dcs.add();}
    else {dcsFailed=true;stats.dcsError.add();}
    IOLockUnlock(__atomic_load_n(&linkLock,__ATOMIC_ACQUIRE));
}
struct Transfer {
    IOLock *lock;
    Transfer():lock(enterLink(false)) {}
    ~Transfer(){if(lock)IOLockUnlock(lock);}
    Transfer(const Transfer &)=delete;
    Transfer &operator=(const Transfer &)=delete;
};

// pong_metal_page: valid, managed, MAIR byte. Bit 10 only identifies
// the low ADT bank. Zero is an inconclusive resident-only lookup.
constexpr unsigned PageMask=0x3ff, PageNeed=0x300|(Mair0&255);
enum Check : unsigned {
    None, Descriptor, Object, Session, Pitch, Front, Capacity, Prepare, Mapping,
    ViewLength, Alignment, Span, Segment, TablesOverlap, GopOverlap, Managed,
    ViewWire, Resident, Attribute, Backing, MairRead, MairValue, Overlap, Tlb, ViewUnwire
};
static const char *checkName(unsigned n) {
    static constexpr char names[][16]={
        "none","descriptor","object","session","pitch","front","capacity","prepare","mapping",
        "viewLength","alignment","span","segment","tablesOverlap","gopOverlap","managed",
        "viewWire","resident","attribute","backing","mairRead","mairValue","overlap","tlb","viewUnwire"
    };
    static_assert(sizeof(names)/sizeof(*names)==ViewUnwire+1);
    return n<=ViewUnwire?names[n]:"unknown";
}
static void clearWire() {
    stats.wireStep.set(0);stats.wireCheck.set(None);stats.prePage.set(0);stats.attr.set(0);
    stats.wireOff.set(0);stats.wireGot.set(0);stats.wireWant.set(0);
}
static int wireError(unsigned step,Check check,unsigned got,unsigned want,unsigned off=0) {
    // Preserve the original failure if unwiring also fails. Never log VAs or PAs.
    if(!stats.wireCheck.get()) {
        stats.wireOff.set(off);stats.wireGot.set(got);stats.wireWant.set(want);
        stats.wireCheck.set(check);stats.wireStep.set(step);
    }
    IOLog("pong-dpu: wire=%u check=%s off=%x got=%x want=%x prePage=%x page=%x pageMask=%x pageNeed=%x\n",
          step,checkName(check),off,got,want,stats.prePage.get(),stats.attr.get(),PageMask,PageNeed);
    return -1;
}
enum Reason : unsigned {
    OK, Prereq, Clock, Access, Path, Geometry, Pixel, Scaler, Mode, Stream,
    Bank, Rate, Fault, Alloc, Sync, Configure, Changed, Store, Latch,
    Input, Wire, Unmanaged, Snapshot, Producer, Stop, Restore, Stalled,
    CbTcr2, CbTcr, CbMair, CbTtbr, CbInvalidate, CbSync, CbStatus, CbTimeout, CbSctlr
};
enum CbOp : unsigned { SaveRead=1, WriteAbort, ReadAbort, Mismatch, Busy, Invalid };
extern "C" bool pong_dpu_busy(void) {
    return stats.requested.get() || stats.level.get() || stats.restore.get()==2;
}
// The one interlock between display sleep and zero-copy. The panel worker
// stores hold and then reads level. The display gate stores level and then
// reads hold, before its first access. One of them always sees the other.
// True means that the copied path owns the pipe and stays its owner.
extern "C" bool pong_dpu_hold(bool on) {
    stats.hold.set(on);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if(!on || pong_dpu_busy())return false;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return true;
}
enum class Phase : unsigned {
    Off, Prereq, Rest, Frames, Climbing, Running, GaveUp, Held, Quarantine, Last
};
static const char *phaseName(unsigned n) {
    static constexpr char names[][12]={
        "off","prereq","rest","frames","climbing","running","gaveup","held","quarantine"
    };
    static_assert(sizeof(names)/sizeof(*names)==unsigned(Phase::Last));
    return n<unsigned(Phase::Last)?names[n]:"unknown";
}
constexpr unsigned MaxTries=4, SteadyFrames=60, EarnedFlips=600;
constexpr uint64_t StepUs=250000, SteadyUs=2000000, ResumeUs=300000, ProvenUs=60000000;
constexpr unsigned RestSeconds[MaxTries]={10,30,90,90};
// 0 unread, 1 off, 2 on. pong-dpu-auto=0 boots without the climb.
static bool automatic() {
    unsigned v=stats.automatic.get();
    if(!v) {
        unsigned on=1;
        PE_parse_boot_argn("pong-dpu-auto",&on,sizeof(on));
        v=on?2:1;
        stats.automatic.set(v);
    }
    return v==2;
}
extern "C" int pong_dpu_auto(int v) {
    if(v<0)return automatic();
    if(v>1)return EINVAL;
    if(v && stats.restore.get()==2)return EIO;
    __atomic_store_n(&stats.autoOrder.n,unsigned(v)+1,__ATOMIC_RELEASE);
    return 0;
}
extern "C" int pong_dpu_climb(char *buf,size_t capacity) {
    const auto &s=stats;
    return snprintf(buf,capacity,
      "auto=%u goal=%u level=%u phase=%s hold=%u good=%u tries=%u/%u waitMs=%u "
      "climbs=%u drops=%u resumes=%u repeats=%u falls=%u lastFault=%u lastReason=%u lastWire=%s lastLatch=%s",
      unsigned(automatic()),s.goal.get(),s.level.get(),phaseName(s.phase.get()),s.hold.get(),s.good.get(),
      s.tries.get(),MaxTries,s.waitMs.get(),s.climbs.get(),s.drops.get(),s.resumes.get(),s.repeats.get(),
      s.falls.get(),s.lastFault.get(),s.lastReason.get(),checkName(s.lastWire.get()),testName(s.lastLatch.get()));
}
extern "C" unsigned pong_dpu_level(void) {return stats.level.get();}
// 1: flips start as soon as a frame is ready and other display work runs
// during the panel transfer. 0: one flip per clock tick, gate held.
static unsigned earlyFlip=1;   // kern.pong_dpu=8 turns them off
static bool early() {return __atomic_load_n(&earlyFlip,__ATOMIC_RELAXED)!=0;}
extern "C" int pong_dpu_request(unsigned n) {
    // 8 and 9 switch early flips off and on. The level stays as it is.
    if(n==8 || n==9){__atomic_store_n(&earlyFlip,n-8,__ATOMIC_RELAXED);return 0;}
    if(PongVsync::request(n))return 0;
    if(n>4) return EINVAL;
    // The panel sleeps. Remember the level and climb to it after the wake.
    if(n && stats.hold.get() && stats.restore.get()!=2) {
        __atomic_store_n(&stats.order.n,n+1,__ATOMIC_RELEASE);
        return 0;
    }
    if(n && (pong_touch_state()!=208 || pong_gpu_state()!=5 || !PongVsync::enabled())) return EBUSY;
    unsigned old=stats.requested.get();
    if(n && (stats.blocked.get() || old!=stats.level.get() || n!=old+1 ||
             (old && stats.ready.get()!=old))) return EBUSY;
    if(!__atomic_compare_exchange_n(&stats.requested.n,&old,n,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
        return EBUSY;
    // Only an explicit zero after a confirmed rollback can acknowledge a fault.
    if(!n && !old && stats.blocked.get() && stats.restore.get()==1 && !stats.level.get())
        __atomic_store_n(&stats.ack.n,1u,__ATOMIC_RELEASE);
    __atomic_store_n(&stats.order.n,n+1,__ATOMIC_RELEASE);
    return 0;
}
// For the touch reader: the panel's next refresh after now. False while the clock is not locked to it.
extern "C" bool pong_display_edge(uint64_t now,uint64_t *next,uint64_t *period);
extern "C" int pong_dpu_format(char *buf,size_t capacity) {
    const auto &s=stats;
    const auto &c=PongVsync::pace;
    const int used=snprintf(buf,capacity,
      "hz=%u lock=%u unlock=%u periodUs=%u ageUs=%u phaseUs=%u want=%u level=%u ready=%u error=%u reason=%u restore=%u blocked=%u eligible=%u rev=%x cmd=%u dsi=%x tear=%x auto=%x "
      "mHz=%u te=%u intf=%u frame=%u ctl=%x active=%x flush=%x pipe=%x scale=%x pitch=%u fmt=%x unpack=%x op=%x "
      "group=%u smr=%x cb=%u bar=%x attr=%x sctlr=%x fsr=%x irq=%x mmio=%u at=%x "
      "shown=%u armed=%u flips=%u copies=%u maps=%u hits=%u waits=%u escape=%u refused=%u "
      "lastUs=%u maxUs=%u sumUs=%u srcStride=%u srcFmt=%x "
      "src=%ux%u planes=%u bytes=%u tagged=%u page=%x wire=%u gcc=%x gdsc=%x ahb=%x mdp=%x "
      "byte=%x pclk=%x vsync=%x other=%x tc=%x sampleUs=%u delta=%u mux=%x syncH=%u rd=%u wr=%u "
      "eng=%x en=%x intfMask=%x txn=%u phase=%u tsCtl=%x tsEdges=%u tsTicks=%u ts_mHz=%u "
      "cbWhy=%u cbOp=%u cbOff=%x cbWant=%08x%08x cbGot=%08x%08x cbUndo=%u cbEnable=%x "
      "prePage=%x pageMask=%x pageNeed=%x wireCheck=%s wireOff=%x wireGot=%x wireWant=%x "
      "latch=%s latchOff=%x latchWant=%x latchGot=%x latchPhase=%u latchUndo=%u latchUs=%u "
      "failFlush=%x failIrq=%x failDsi=%x failFrame=%u failRd=%u failWr=%u "
      "start=%x liveAuto=%x dsiStatus=%x kicks=%u done=%u panelWait=%u dpuWait=%u dcs=%u dcsError=%u",
      c.hz.get(),c.locked.get(),c.unlocked.get(),c.periodUs.get(),c.ageUs.get(),PongVsync::phaseUs,s.requested.get(),s.level.get(),s.ready.get(),s.error.get(),s.reason.get(),s.restore.get(),s.blocked.get(),s.eligible.get(),
      s.revision.get(),s.cmd.get(),s.dsictrl.get(),s.tear.get(),s.refresh.get(),s.hz.get(),s.teHz.get(),s.intfHz.get(),
      s.frame.get(),s.ctl.get(),s.active.get(),s.flush.get(),s.pipe.get(),s.version.get(),s.stride.get(),s.fmt.get(),
      s.unpack.get(),s.op.get(),s.group.get(),s.smr.get(),s.bank.get(),s.cbar.get(),s.cba2r.get(),s.sctlr.get(),
      s.fsr.get(),s.irq.get(),s.mmio.get(),s.where.get(),s.show.get(),s.armed.get(),s.flips.get(),s.copies.get(),
      s.maps.get(),s.hits.get(),s.waits.get(),s.escaped.get(),s.refused.get(),s.lastUs.get(),s.maxUs.get(),
      s.sumUs.get(),s.srcStride.get(),s.srcFmt.get(),
      s.width.get(),s.height.get(),s.planes.get(),s.bytes.get(),s.tagged.get(),s.attr.get(),s.wireStep.get(),
      s.gcc.get(),s.gdsc.get(),s.ahb.get(),s.mdp.get(),s.byte.get(),s.pclk.get(),s.vsync.get(),s.other.get(),s.tc.get(),
      s.sampleUs.get(),s.delta.get(),s.mux.get(),s.syncHeight.get(),s.rdLine.get(),s.wrLine.get(),
      s.engine.get(),s.countEn.get(),s.routeMask.get(),s.txn.get(),s.waitStep.get(),
      s.tsCtl.get(),s.tsEdges.get(),s.tsTicks.get(),s.tsHz.get(),
      s.cbWhy.get(),s.cbOp.get(),s.cbOff.get(),s.cbWantHi.get(),s.cbWantLo.get(),
      s.cbGotHi.get(),s.cbGotLo.get(),s.cbUndo.get(),s.cbEnable.get(),
      s.prePage.get(),PageMask,PageNeed,checkName(s.wireCheck.get()),s.wireOff.get(),
      s.wireGot.get(),s.wireWant.get(),
      testName(s.check.get()),s.checkOff.get(),s.expect.get(),s.seen.get(),s.checkPhase.get(),
      s.checkUndo.get(),s.checkUs.get(),s.failFlush.get(),s.failIrq.get(),s.failDsi.get(),
      s.failFrame.get(),s.failRd.get(),s.failWr.get(),s.startBit.get(),s.liveAuto.get(),
      s.dsiStatus.get(),s.kicks.get(),s.done.get(),s.panelWait.get(),s.dpuWait.get(),s.dcs.get(),s.dcsError.get());
    return PongLtpo::format(buf,capacity,used);
}
static void note(const char *msg) {
    IOLog("pong-dpu: %s level=%u ready=%u err=%u reason=%u restore=%u flips=%u\n",
        msg,stats.level.get(),stats.ready.get(),stats.error.get(),stats.reason.get(),stats.restore.get(),stats.flips.get());
}
static uint64_t micros() {
    uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;
}
static bool refuse(unsigned r) {stats.reason.set(r);stats.refused.add();return false;}
struct Map {
    IOMemoryMap *map;
    uintptr_t va;
    unsigned pa,size;
    bool open(unsigned base,unsigned length) {
        if(va) return base==pa && length==size;
        auto *desc=IOMemoryDescriptor::withPhysicalAddress(base,length,kIODirectionInOut);
        if(!desc) return false;
        map=desc->map(kIOMapAnywhere|kIOMapInhibitCache);
        desc->release();
        if(!map || map->getLength()!=length || !map->getVirtualAddress()) {
            OSSafeReleaseNULL(map);return false;
        }
        va=map->getVirtualAddress();pa=base;size=length;return true;
    }
    bool bad(unsigned off) {stats.mmio.add();stats.where.set(pa+off);return false;}
    // The last line of defence: without the display's power an access never ends. Whoever comes here then was not told, see pong_dpu_power().
    bool read(unsigned off,unsigned &out) {
        PongDispGate::Use use(pong_display_gate);
        return (use.ok && va && !(off&3) && off<size && !pong_touch_ld32(va+off,&out)) || bad(off);
    }
    bool is(unsigned off,unsigned v) {unsigned n;return read(off,n) && n==v;}
    bool put(unsigned off,unsigned v) {
        PongDispGate::Use use(pong_display_gate);
        return (use.ok && va && !(off&3) && off<size && !pong_touch_st32(va+off,v)) || bad(off);
    }
};
static void clean(void *base,unsigned size) {
    __asm__ volatile("dsb sy" ::: "memory");
    for(uintptr_t a=uintptr_t(base);a<uintptr_t(base)+size;a+=64)
        __asm__ volatile("dc cvac, %0"::"r"(a):"memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
struct Surface {
    OSObject *object;
    IOMemoryDescriptor *mem,*own;   // what the panel reads, and the surface's own memory: the same unless compressed
    IOMemoryMap *view;
    uint64_t first;                 // the surface's first page. Pinned, so that it names this surface for as long as the slot
    Packed packed;
    unsigned pitch,size,wired,pre,span;
    int pid;
    void drop() {
        OSSafeReleaseNULL(view);
        if(mem) mem->complete();
        if(own) own->complete();
        OSSafeReleaseNULL(mem);OSSafeReleaseNULL(own);OSSafeReleaseNULL(object);
        first=0;packed={};pitch=0;size=0;pre=0;span=0;pid=0;
    }
};
// What the pipe is told about its picture. meta is zero unless it is compressed.
struct Look {unsigned addr,row,fmt,unpack,op,meta,metaRow,ubwc,fetch,size;};
struct Driver {
    Look latched,firm; // latched last, and the firmware's
    Map gcc,cc,pll,mdss,dsi,smmu,dspp;
    PongColour::Matrix painted; // in the matrix behind the mixer, unless unsure
    bool tints,unsure;
    unsigned flushing;
    Route route;
    Tables table;
    IOBufferMemoryDescriptor *owner;
    Surface slots[Slots];
    unsigned index,stride,op,saved[Fields],image,bank,oldSctlr,oldTcr,oldTcr2,oldMair;
    uint64_t oldTtbr,startUs,lastUs;
    unsigned startTe,startIntf,lastFrame,shown,level,why,source;
    bool command,bankDirty,pipeDirty,scaled,imaged,measuring,confirmed,failed;
    // Climb policy, see plan(). since is the last change that it waits on.
    bool primed,active,resume,resuming;
    unsigned goal,reached,tries,good,from;
    uint64_t since,restUs,ticked;
    bool reject(unsigned r) {if(!why)why=r;return false;}
    bool clocks(bool log) {
        unsigned g=0,p=0,a=0,m=0,b=0,h=0,v=0;
        bool ok=gcc.read(0x3004,g) && (g&1) && (!(g>>31) || (g&2)) && g!=~0u &&
            cc.read(0x1000,p) && (p>>31) && p!=~0u &&
            cc.read(0xa4,a) && cc.read(0xc,m) && cc.read(0x28,b) && cc.read(4,h) && cc.read(0x24,v) &&
            ((a&m&b&h&v)&1) && !((a|m|b|h|v)>>31);
        if(log || !ok) {
            stats.gcc.set(g);stats.gdsc.set(p);stats.ahb.set(a);stats.mdp.set(m);
            stats.byte.set(b);stats.pclk.set(h);stats.vsync.set(v);
        }
        if(log) IOLog("pong-dpu: gcc=%x gdsc=%x ahb=%x mdp=%x byte=%x pclk=%x vsync=%x\n",g,p,a,m,b,h,v);
        return ok || reject(Clock);
    }
    // Reads only, and of the PLL's page only these two words. What it finds decides about larger pictures and nothing else.
    void speed() {
        unsigned cmd=0,cfg=0,l=0,alpha=0;
        bool ok=cc.read(0xec,cmd) && cc.read(0xf0,cfg);
        if(ok && answers(cfg) && mdpSource(cfg)==1)ok=pll.open(0xaf00000,0x4000) && pll.read(0x10,l) && pll.read(0x14,alpha);
        const unsigned hz=ok?mdpRunsAt(cmd,cfg,l,alpha):0;
        stats.mdpCfg.set(cfg);stats.pllL.set(l);stats.pllAlpha.set(alpha);
        __atomic_store_n(&mdpHz,hz,__ATOMIC_RELAXED);
        IOLog("pong-dpu: mdpHz=%u cmd=%x cfg=%x l=%x alpha=%x%s\n",hz,cmd,cfg,l,alpha,hz?"":" unknown clock, no scaler");
    }
    // All offsets below are MDP-relative. MDSS starts 4 KiB earlier.
    bool rd(unsigned off,unsigned &v) {return mdss.read(0x1000+off,v);}
    bool same(unsigned off,unsigned v) {return mdss.is(0x1000+off,v);}
    bool sameQseed(unsigned off,unsigned v) {unsigned n;return rd(off,n) && !((n^v)&~(1u<<31));}
    bool anchors() {
        unsigned cr=0;
        return smmu.read(0,cr) && (cr&PongSmmu::ControlMask)==PongSmmu::Handoff && smmu.is(0x20,0x4c017e71) &&
            smmu.is(0x24,0x6000004b) && smmu.is(0x28,0x5111) && smmu.is(0x48,0) &&
            smmu.is(0x800,0x80000000) && smmu.is(0xc00,73) &&
            smmu.is(0x9c0,0x800000e0) && smmu.is(0xdc0,74);
    }
    bool surveyBank(bool first) {
        if(!anchors()) return reject(Stream);
        Route r={};
        for(unsigned i=0;i<Groups;i++) {
            unsigned m=0,v=0;
            if(!smmu.read(0x800+i*4,m))return reject(Access);
            if(!(m>>31))continue;
            if(!smmu.read(0xc00+i*4,v) || !r.add(i,m,v))return reject(Stream);
            if(first && !((m^Sid)&0xffff&~(((m>>16)&0x7fff)|Mask)))
                IOLog("pong-dpu: group=%u smr=%x s2cr=%x\n",i,m,v);
        }
        stats.smr.set(r.match);stats.bank.set(r.bank);stats.group.set(r.group);
        if(!r.ok() || (!first && (r.group!=route.group || r.match!=route.match || r.bank!=bank)))
            return reject(Stream);
        if(first){route=r;bank=r.bank;}
        unsigned bar,attr,ctrl,fsr;
        if(!smmu.read(0x1000+bank*4,bar) || !smmu.read(0x1800+bank*4,attr) ||
           !smmu.read(cbPage(bank),ctrl) || !smmu.read(cbPage(bank)+0x58,fsr)) return reject(Access);
        if(!first && (bar!=stats.cbar.get() || ctrl!=oldSctlr))return reject(Changed);
        stats.cbar.set(bar);stats.cba2r.set(attr);stats.sctlr.set(ctrl);stats.fsr.set(fsr);
        if(first) IOLog("pong-dpu: CB%u bar=%x attr=%x sctlr=%x fsr=%x\n",bank,bar,attr,ctrl,fsr);
        // Only existing, exclusive, identity S1-bypass handoffs. Never
        // disable a bootloader's translation, alter a route or use CB72.
        // CBAR[17:16]=1, MEMATTR=f, BPSHCFG=0 on Cape. Preserve
        // firmware's attributes. The new tuple applies only to this route.
        bool cape=stats.revision.get()==Cape;
        if((cape ? (bank!=3 || r.group!=3 || bar!=0x1f000 || ctrl!=0xe0) :
                    (bar!=0x10000 && bar!=0x1f300)) ||
           attr!=1 || (ctrl&~0x10e6u) || (fsr&Faults))
            return reject(Bank);
        oldSctlr=ctrl;
        return true;
    }
    bool belongs() {
        return route.ok() && bank==route.bank && smmu.is(0x800+route.group*4,route.match) &&
            smmu.is(0xc00+route.group*4,bank) && smmu.is(0x1000+bank*4,stats.cbar.get()) &&
            smmu.is(0x1800+bank*4,1);
    }
    // Preserve the first failure across disable(). Log a second failure during
    // rollback too. For an abort no readback exists, even if cbGot is zero.
    bool cbError(Reason reason,CbOp op,unsigned off,uint64_t want,uint64_t got,bool undo=false) {
        if(!stats.cbWhy.get()) {
            stats.cbOp.set(op);stats.cbOff.set(off);stats.cbUndo.set(undo);
            stats.cbWantHi.set(unsigned(want>>32));stats.cbWantLo.set(unsigned(want));
            stats.cbGotHi.set(unsigned(got>>32));stats.cbGotLo.set(unsigned(got));
            stats.cbWhy.set(reason);
        }
        IOLog("pong-dpu: CB%u err=%u op=%u off=%x want=%08x%08x got=%08x%08x undo=%u\n",
            bank,unsigned(reason),unsigned(op),off,unsigned(want>>32),unsigned(want),
            unsigned(got>>32),unsigned(got),unsigned(undo));
        return reject(reason);
    }
    bool context(Reason reason,unsigned off,unsigned v,bool undo=false) {
        if(!bankDirty || !validBank(bank) || !bankWord(off))
            return cbError(reason,Invalid,off,v,0,undo);
        unsigned at=cbPage(bank)+off;
        if(!smmu.put(at,v))return cbError(reason,WriteAbort,off,v,0,undo);
        if(off==0x610 || off==0x7f0)return true;
        unsigned got;
        if(!smmu.read(at,got))return cbError(reason,ReadAbort,off,v,0,undo);
        if(!off) {
            stats.sctlr.set(got);
            if(!undo) {
                stats.cbEnable.set(got);
                // IHI 0062D.c 16.5: ASIDPNE is a hint. Live Cape CB6/7
                // return 0x27 for 0x1027. Pin the actual word for all later
                // checks. Never relax M, CFRE, stall/IRQ bits or restoration.
                if(stats.revision.get()==Cape && v==Enable && got==(Enable & ~0x1000u))return true;
            }
        }
        // Same TBI read-as-one quirk as the working touch/Wi-Fi banks.
        // Only on install. Restore must match the exact saved value.
        return got==v || (!undo && off==0x10 && v==Tcr2 && (got&~0x60u)==Tcr2) ||
               cbError(reason,Mismatch,off,v,got,undo);
    }
    bool ttbr(uint64_t v,bool undo=false) {
        if(!bankDirty || !validBank(bank))return cbError(CbTtbr,Invalid,0x20,v,0,undo);
        uintptr_t at=smmu.va+cbPage(bank)+0x20;
        uint64_t got=0;
        bool storeOK=!pong_touch_st64(at,v);
        if(!storeOK || pong_touch_ld64(at,&got)) {
            smmu.bad(cbPage(bank)+0x20);
            return cbError(CbTtbr,storeOK?ReadAbort:WriteAbort,0x20,v,0,undo);
        }
        return got==v || cbError(CbTtbr,Mismatch,0x20,v,got,undo);
    }
    bool sync(bool undo=false) {
        if(!context(CbInvalidate,0x610,Sid,undo) || !context(CbSync,0x7f0,~0u,undo))return false;
        unsigned v=0;
        for(unsigned i=0;i<500;i++) {
            if(!smmu.read(cbPage(bank)+0x7f4,v))return cbError(CbStatus,ReadAbort,0x7f4,0,0,undo);
            if(!v)return true;
            if(v!=1)return cbError(CbStatus,Mismatch,0x7f4,0,v,undo);
            IODelay(2);
        }
        return cbError(CbTimeout,Busy,0x7f4,0,v,undo);
    }
    bool allocate() {
        if(owner)return table.base!=nullptr;
        owner=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
            IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|
            IOOptionBits(kIOMemoryMapperNone),Bytes,16384);
        if(!owner)return reject(Alloc);
        IOByteCount n=0;
        uint64_t pa=owner->getPhysicalSegment(0,&n,kIOMemoryMapperNone);
        auto p=static_cast<uint64_t *>(owner->getBytesNoCopy());
        if(!p || n<Bytes || !validRun(pa,Bytes) || (pa&16383) || (uintptr_t(p)&63))return reject(Alloc);
        table={p,pa};return true;
    }
    bool enable() {
        if(!allocate() || !surveyBank(false))return false;
        unsigned cb=cbPage(bank);
        if(!smmu.read(cb+0x10,oldTcr2))return cbError(CbTcr2,SaveRead,0x10,0,0);
        if(!smmu.read(cb+0x30,oldTcr))return cbError(CbTcr,SaveRead,0x30,0,0);
        if(!smmu.read(cb+0x38,oldMair))return cbError(CbMair,SaveRead,0x38,0,0);
        if(pong_touch_ld64(smmu.va+cb+0x20,&oldTtbr)) {
            smmu.bad(cb+0x20);
            return cbError(CbTtbr,SaveRead,0x20,0,0);
        }
        table.init();clean(table.base,Bytes);
        if(!clocks(false) || !boundary() || !belongs() || !smmu.is(cb,oldSctlr) ||
           !onlyCtl() || !pathStill(gop(),false) || !healthy() || !same(Ctl+0x18,0) || stats.requested.get()!=3)return reject(Changed);
        bankDirty=true;
        if(!context(CbTcr2,0x10,Tcr2) || !context(CbTcr,0x30,Tcr) || !context(CbMair,0x38,Mair0) ||
           !ttbr(Asid|table.phys) || !sync() || !context(CbSctlr,0,Enable))return false;
        return healthy();
    }
    bool disable() {
        if(!bankDirty)return true;
        if(!belongs() || !context(CbSctlr,0,oldSctlr,true) || !sync(true) || !ttbr(oldTtbr,true) ||
           !context(CbMair,0x38,oldMair,true) || !context(CbTcr,0x30,oldTcr,true) ||
           !context(CbTcr2,0x10,oldTcr2,true))return false;
        bankDirty=false;stats.sctlr.set(oldSctlr);
        // Keep every descriptor prepared until all view wires are balanced.
        for(auto &s:slots)if(s.wired) {
            const unsigned rc=s.view->wireRange(kIODirectionNone,0,s.wired);
            if(rc!=kIOReturnSuccess) {
                wireError(5,ViewUnwire,rc,kIOReturnSuccess);
                return false;
            }
            s.wired=0;
        }
        __atomic_store_n(&Pairs::serving,0u,__ATOMIC_RELEASE);
        for(auto &page:Pairs::shown)__atomic_store_n(&page,0ull,__ATOMIC_RELEASE);
        for(auto &s:slots)s.drop();
        return true;
    }
    // New slots contain only page-aligned PAs (invalid entries) until
    // validation and overlap checks finish. On hits recheck the pinned
    // view against the published leaves without editing a live table.
    int checkView(Surface &s,const uint64_t *l3,unsigned span,unsigned step=Page) {
        stats.prePage.set(s.pre);
        uint64_t va=s.view->getVirtualAddress();
        if(!va || va>~uint64_t(0)-s.wired)return wireError(3,Mapping,0,1);
        if(va&(CpuPage-1))return wireError(3,Alignment,va&(CpuPage-1),0);
        for(unsigned off=0;off<span;off+=step) {
            const unsigned attr=pong_metal_page(va+off,1);
            const uint64_t pa=l3[off/Page]&~ScanPte;
            if(!off || (attr&PageMask)!=PageNeed)stats.attr.set(attr);
            if(!attr)return wireError(5,Resident,attr,PageNeed,off);
            if((attr&PageMask)!=PageNeed)return wireError(5,Attribute,attr&PageMask,PageNeed,off);
            if(kvtophys(va+off)!=pa) {
                stats.attr.set(attr);
                return wireError(5,Backing,0,1,off);
            }
        }
        unsigned mair;
        if(!smmu.read(cbPage(bank)+0x38,mair))return wireError(5,MairRead,0,1);
        if(mair!=Mair0)return wireError(5,MairValue,mair,Mair0);
        return 0;
    }
    // Keep a bounded prepared swapchain. No live unmap, no PTE reuse.
    // Exhaustion or producer replacement returns to GOP and tears it down.
    int acquire(OSObject *surface,IOMemoryDescriptor *own,unsigned pitch,unsigned size,int pid) {
        uint64_t first=0;
        for(auto &s:slots)if(s.own==own)first=s.first;
        if(!first && stats.paired.get() && own->prepare()==kIOReturnSuccess) {
            IOByteCount n=0;
            first=own->getPhysicalSegment(0,&n,kIOMemoryMapperNone);
            own->complete();
        }
        Pairs::Pair pair=Pairs::find(first);
        const int k=acquire(surface,own,pitch,size,pid,pair.mem?pair.mem:own,pair.layout);
        OSSafeReleaseNULL(pair.mem);
        return k;
    }
    int acquire(OSObject *surface,IOMemoryDescriptor *own,unsigned pitch,unsigned size,int pid,IOMemoryDescriptor *mem,const Packed &packed) {
        clearWire();
        if(packed.bytes && !packed.ok(size))return wireError(1,Pitch,packed.pitch,wide(size)*4);
        const unsigned span=((packed.bytes?packed.bytes:pitch*high(size))+Page-1)&~(Page-1);
        unsigned length=(span+CpuPage-1)&~(CpuPage-1);
        // The driver's descriptor of a companion ends with its last 4 KiB page.
        if(packed.bytes && length>mem->getLength())length=unsigned(mem->getLength());
        unsigned k=0;
        for(;k<Slots;k++) {
            auto &s=slots[k];
            if(!s.mem)break;
            if(s.own==own || s.object==surface) {
                if(s.own!=own)return wireError(1,Descriptor,0,1);
                if(s.object!=surface)return wireError(1,Object,0,1);
                if(s.pid!=pid)return wireError(1,Session,0,1);
                if(s.pitch!=pitch)return wireError(1,Pitch,pitch,s.pitch);
                if(s.size!=size)return wireError(1,Pitch,size,s.size);
                // It has become compressed, or is no longer: that is another picture, in a slot of its own.
                if(s.mem!=mem || memcmp(&s.packed,&packed,sizeof(packed)))continue;
                // k+1==shown is legitimate: WindowServer presents the buffer
                // on screen again after an in-place change. Send it once more.
                if(shown==k+1)stats.repeats.add();
                if(length!=s.wired)return wireError(3,ViewLength,s.wired,length);
                if(checkView(s,table.slot(k),span,CpuPage))return -1;
                stats.hits.add();return int(k);
            }
        }
        if(k==Slots)return wireError(1,Capacity,k+1,Slots);
        unsigned rc=mem->prepare();
        if(rc!=kIOReturnSuccess)return wireError(2,Prepare,rc,kIOReturnSuccess);
        auto &s=slots[k];s.mem=mem;mem->retain();s.object=surface;surface->retain();s.pitch=pitch;s.size=size;s.pid=pid;
        s.packed=packed;s.span=span;
        rc=own->prepare();
        if(rc!=kIOReturnSuccess)return wireError(2,Prepare,rc,kIOReturnSuccess);
        s.own=own;own->retain();
        {IOByteCount n=0;s.first=own->getPhysicalSegment(0,&n,kIOMemoryMapperNone);}
        s.view=mem->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapDefaultCache);
        if(!s.view || !s.view->getVirtualAddress())return wireError(3,Mapping,0,1);
        if(s.view->getLength()<mem->getLength())
            return wireError(3,ViewLength,unsigned(s.view->getLength()),unsigned(mem->getLength()));
        const uint64_t va=s.view->getVirtualAddress();
        if(va&(CpuPage-1))return wireError(3,Alignment,va&(CpuPage-1),0);
        if(span>room(size))return wireError(4,Span,span,room(size));
        if(length>mem->getLength())return wireError(4,Span,unsigned(mem->getLength()),length);
        if(va>~uint64_t(0)-length)return wireError(3,Mapping,0,1);
        auto l3=table.slot(k);
        for(unsigned at=0;at<span;) {
            IOByteCount bytes=0;
            uint64_t pa=mem->getPhysicalSegment(at,&bytes,kIOMemoryMapperNone);
            if(bytes>span-at)bytes=span-at;
            if(!validRun(pa,bytes))return wireError(4,Segment,0,1,at);
            if(pa<table.phys+Bytes && table.phys<pa+bytes)return wireError(4,TablesOverlap,1,0,at);
            if(pa<Gop+0x2b00000u && Gop<pa+bytes)return wireError(4,GopOverlap,1,0,at);
            for(unsigned i=0;i<bytes;i+=Page) {
                if(!pmap_valid_address(pa+i))return wireError(5,Managed,0,1,at+i);
                l3[(at+i)/Page]=pa+i;
            }
            at+=unsigned(bytes);
        }
        // prepare() pins the backing, not the new RO kernel VA. On
        // xnu-12377 wireRange uses kIODirectionIn as VM_PROT_READ.
        // Do this once per slot on the gated non-IRQ path. No pixel
        // reads, cache-mode changes or cacheable aperture maintenance.
        s.pre=pong_metal_page(va,1);stats.prePage.set(s.pre);
        rc=s.view->wireRange(kIODirectionIn,0,length);
        if(rc!=kIOReturnSuccess)return wireError(5,ViewWire,rc,kIOReturnSuccess);
        s.wired=length;
        if(checkView(s,l3,span))return -1;
        for(unsigned n=0;n<k;n++) {
            auto old=table.slot(n);
            const unsigned count=slots[n].span/Page,step=CpuPage/Page;
            // Both views passed checkView: whole CPU pages, their first quarter tells.
            for(unsigned a=0;a<span/Page;a+=step)
                for(unsigned b=0;b<count;b+=step)
                    if(l3[a]==(old[b]&~ScanPte))return wireError(6,Overlap,n+1,0,a*Page);
        }
        for(unsigned a=0;a<span/Page;a++)l3[a]|=ScanPte;
        table.guard(k,span/Page);clean(l3,SlotTables*Page);
        if(!sync())return wireError(7,Tlb,why,OK);
        stats.maps.add();
        if(packed.bytes)stats.packedMaps.add();
        __atomic_store_n(&Pairs::sizes[k],size,__ATOMIC_RELAXED);
        __atomic_store_n(&Pairs::shown[k],s.first,__ATOMIC_RELEASE);
        IOLog("pong-dpu: mapped slot=%u prePage=%x page=%x pageMask=%x pageNeed=%x span=%x wired=%x packed=%u\n",
              k+1,s.pre,stats.attr.get(),PageMask,PageNeed,span,length,packed.bytes);
        return int(k);
    }
    bool healthy() {
        unsigned irq,fifo,fsr=0;
        if(!rd(0x14,irq) || !dsi.read(0xc,fifo) ||
           (bankDirty && (!smmu.read(cbPage(bank)+0x58,fsr) || !smmu.is(0x48,0))))
            return reject(Access);
        stats.irq.set(irq);if(bankDirty)stats.fsr.set(fsr);
        unsigned bad=0;
        if(latched.meta && index<4 && !rd(Vig[index]+0x138,bad))return reject(Access);
        if(bad)stats.packedErrors.set(bad);
        return (!(irq&(1u<<26)) && !(fifo&0x89) && !(fsr&Faults) && !bad) || reject(Fault);
    }
    bool modeStill() {
        return mdss.is(0,stats.revision.get()) && dsi.is(4,stats.dsictrl.get()) &&
            same(Intf,stats.engine.get()) && same(Intf+0xa8,stats.countEn.get()) &&
            same(Intf+0x280,stats.mux.get()) && same(Intf+0x284,stats.tc.get()) &&
            same(Intf+0x288,stats.tear.get()) && same(Intf+0x28c,stats.syncHeight.get()) &&
            same(Intf+0x2b4,expectedAuto()) &&
            (stats.revision.get()!=Cape || (dsi.is(0x5c,0x096c00b4) && dsi.is(0x2a8,0x3901)));
    }
    // small: the source is one of our surfaces, not the GOP. A source of the panel's own size gets the firmware's words.
    unsigned field(unsigned i,unsigned size) const {return size==Full?saved[i]:scaler(i,size);}
    Look look(unsigned slot) const {
        const auto &s=slots[slot];
        const unsigned at=address(slot),how=s.size==Full?op:1u<<31;
        if(!s.packed.bytes)return {at,s.pitch,Bgrx,Unpack,how,0,0,firm.ubwc,firm.fetch,s.size};
        return {at+s.packed.pixels,s.packed.pitch,Bgrx|Tiled,UnpackRgba,how|PixelExt|Bwc,at,s.packed.flags,Rgb40,
                FetchReset|(BankBit<<18),s.size};
    }
    Look gop(unsigned at=Gop) const {Look l=firm;l.addr=at;return l;}
    bool pathStill(const Look &l,bool small) {
        if(index>=4 || (small && (!shown || shown>Slots)))return false;
        unsigned p=Vig[index];
        return same(Ctl+0xf4,2) && same(Ctl+0x14,stats.ctl.get()) &&
            same(Ctl+0xfc,1u<<(16+index)) && same(Ctl+0xec,0) && same(Ctl+0xf0,0) &&
            same(p+0x14,l.addr) && same(p+0x24,l.row) && same(p+0x1c,l.meta) && same(p+0x28,l.metaRow) &&
            same(p+0x30,l.fmt) && same(p+0x34,l.unpack) && same(p+0xc,Full) &&
            same(p,l.size) && same(p+8,0) && same(p+0x10,0) && same(p+0x170,0) &&
            sameQseed(p+0xa04,field(Fields-1,l.size)) &&
            same(p+0x38,l.op) && same(p+0xb4,0) && modeStill();
    }
    // +298 is TEAR_INT_COUNT_VAL (read-pointer frame:line).
    // Keep it diagnostic. +ac is INTF_FRAME_COUNT even in command mode.
    bool counts(unsigned &te,unsigned &frame) {
        unsigned pair,wr;
        if(!rd(Intf+0x298,pair) || !rd(Intf+0x2b0,wr) || !edge(frame))return reject(Access);
        stats.rdLine.set(pair&65535);stats.wrLine.set(wr&65535);
        te=pair>>16;return true;
    }
    bool edge(unsigned &v) {
        if(!rd(Intf+0xac,v))return reject(Access);
        stats.frame.set(v);return true;
    }
    // When the panel last began a refresh, and how long ago that is, both in
    // 19.2 MHz counter ticks. Two reads, no state, never a reason to stop.
    uint64_t nextEdge,period;
    bool panelEdge(uint32_t &stamp,uint32_t &age,uint32_t limit=1920000) {
        unsigned v;
        if(!(stats.tsCtl.get()&1) || !clocks(false) || !mdss.read(0x1000+Intf+0x214,v))return false;
        uint64_t now;
        __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(now));
        stamp=v;age=uint32_t(now)-v;
        return v && age<limit;
    }
    // Cape has PANEL_VSYNC_TS, not the MDP timestamp (SDE 9+).
    // Only inspect an already enabled latch. The low 32 bits of QTMR
    // suffice for these short, unsigned intervals, including wrap.
    bool sampleTimestamp() {
        unsigned control,prev;
        if(!rd(Intf+0x210,control))return reject(Access);
        stats.tsCtl.set(control);
        if(!(control&1))return true;
        if(!rd(Intf+0x214,prev))return reject(Access);
        uint64_t start=micros(),at=start,first=0;
        unsigned edges=0,sum=0,lo=~0u,hi=0;
        for(unsigned i=0;i<72 && at-start<72000;i++) {
            IOSleep(1);
            unsigned now;
            if(!clocks(false) || !rd(Intf+0x214,now))return reject(Access);
            uint64_t t=micros();
            // Discard ambiguous or missed edges. This signal is never
            // consulted by eligibility, the watchdog, or a flip.
            if(t-at>6000 || (!edges && t-start>22000) || !stats.requested.get())break;
            at=t;
            if(prev==now)continue;
            unsigned period=now-prev;
            prev=now;
            stats.tsEdges.set(++edges);
            if(edges==1){first=t;continue;}
            if(period<134400 || period>384000)break;
            if(period<lo)lo=period;
            if(period>hi)hi=period;
            sum+=period;
            if(edges==4) {
                stats.tsTicks.set(sum);
                uint64_t span=sum*10ull/192;
                unsigned check;
                if(!rd(Intf+0x210,check))return reject(Access);
                if(check==control && hi-lo<=lo/40 && span<=t-first+6000 && t-first<=span+6000)
                    stats.tsHz.set(unsigned(3ull*19200000*1000/sum));
                break;
            }
        }
        return true;
    }
    bool onlyCtl() {
        unsigned mask=0;
        for(unsigned i=1;i<6;i++) {
            const unsigned c=Ctl+0x1000*i;
            if(!same(c+0xf4,0) || !same(c+0xfc,0) || !same(c+0xec,0) || !same(c+0xf0,0))
                mask|=1u<<i;
        }
        stats.other.set(mask);
        return !mask;
    }
    // The matrix behind the mixer is ours if mixer 0 alone makes the picture and the firmware left the block unused.
    void colours() {
        unsigned mixers=0,left=0,v;
        bool ok=dspp.open(PongColour::Base,PongColour::Length);
        for(unsigned i=0;i<6;i++)if((ok=ok && rd(Ctl+(i==5?0x24:4*i),v)) && v)mixers|=1u<<i;
        for(unsigned i=0;i<PongColour::Words;i++)if((ok=ok && dspp.read(PongColour::Pcc+4*i,v)) && v && (i<4 || i>12))left|=1u<<i;
        tints=ok && mixers==1 && !left;
        painted=PongColour::Plain;unsure=false;
        Colour::ready.set(tints);Colour::mixer.set(mixers);Colour::left.set(left);Colour::on.set(0);
        IOLog("pong-dpu: colour matrix ready=%u mixers=%x left=%x\n",unsigned(tints),mixers,left);
    }
    // Shadow words: they take effect together with the frame whose flush names them.
    bool paint(bool plain) {
        flushing=Flush[index];
        if(!tints)return true;
        const PongColour::Matrix want=plain?PongColour::Plain:Colour::wanted();
        if(!unsure && want==painted)return true;
        unsure=true;
        const bool on=!(want==PongColour::Plain);
        for(unsigned i=0;on && i<12;i++)if(!tint(PongColour::Add+4*i,i<3?want.add[i]:want.word[i-3]))return false;
        if(!tint(0,on))return false;
        if(!mdss.put(0x1000+Ctl+PongColour::FlushPart,PongColour::PartPcc))
            return miss(Write,mdp(Ctl+PongColour::FlushPart),PongColour::PartPcc,0,Store);
        painted=want;
        flushing|=PongColour::FlushDspp;
        return true;
    }
    bool tint(unsigned off,unsigned v) {
        off+=PongColour::Pcc;
        return dspp.put(off,v) || miss(Write,dspp.pa+off,v,0,Store);
    }
    // After the frame: the block's words, read once for each change.
    void painting() {
        if(flushing==Flush[index])return;
        const bool on=!(painted==PongColour::Plain);
        bool ok=dspp.is(PongColour::Pcc,on);
        for(unsigned i=0;on && i<12;i++)ok=dspp.is(PongColour::Pcc+PongColour::Add+4*i,i<3?painted.add[i]:painted.word[i-3]) && ok;
        if(!ok)Colour::bad.add();
        unsure=false;Colour::on.set(on);Colour::changes.add();
    }
    bool survey(unsigned pitch) {
        if(!gcc.open(0x134000,0x4000) || !cc.open(0xaf08000,0x4000) ||
           !mdss.open(0xae00000,0x3c000) || !dsi.open(0xae94000,0x4000) ||
           !smmu.open(0x15000000,0x100000))return reject(Alloc);
        if(!clocks(true))return false;
        speed();
        unsigned rev,ctrl,top,active,refresh,tear,tc,engine,en,flush,tot,comp,mux,height,mask,init,irq,status;
        if(!mdss.read(0,rev) || !dsi.read(4,ctrl) || !dsi.read(0x5c,tot) || !dsi.read(0x2a8,comp) ||
           !rd(Ctl+0x14,top) || !rd(Ctl+0xfc,active) || !rd(Ctl+0x18,flush) ||
           !rd(Intf+0x2b4,refresh) || !rd(Intf+0x288,tear) || !rd(Intf+0x284,tc) ||
           !rd(Ctl+0xf4,mask) || !rd(Intf+0x280,mux) || !rd(Intf+0x28c,height) ||
           !rd(Intf+0x294,init) || !rd(Intf+0x2a4,irq) || !rd(Intf+0x26c,status) ||
           !rd(Intf,engine) || !rd(Intf+0xa8,en) || !counts(startTe,startIntf))return reject(Access);
        startUs=micros();measuring=true;
        stats.mux.set(mux);stats.syncHeight.set(height);stats.engine.set(engine);stats.countEn.set(en);
        stats.routeMask.set(mask);
        stats.revision.set(rev);stats.dsictrl.set(ctrl);stats.ctl.set(top);stats.active.set(active);stats.flush.set(flush);
        stats.tc.set(tc);stats.refresh.set(refresh);stats.liveAuto.set(refresh);stats.tear.set(tear);command=(top&(1<<17))!=0;stats.cmd.set(command);
        IOLog("pong-dpu: rev=%x ctl0=%x fetch=%x flush=%x dsi0=%x total=%x comp=%x cmd=%u\n",
            rev,top,active,flush,ctrl,tot,comp,unsigned(command));
        IOLog("pong-dpu: intf1 en=%x count=%x tc=%x sync=%x auto=%x te=%u frame=%u\n",
            engine,en,tc,tear,refresh,startTe,startIntf);
        IOLog("pong-dpu: mask=%x mux=%x height=%x init=%x rdIRQ=%x rd=%u wr=%u status=%x\n",
              mask,mux,height,init,irq,stats.rdLine.get(),stats.wrLine.get(),status);
        bool mode=command ? ((ctrl&7)==5 && !(engine&1) && (tc&1) && (tear&0x180000)==0x180000 &&
                             refresh==0x80000001) :
                            ((ctrl&3)==3 && (engine&1) && (en&1) && !(refresh>>31));
        if(rev==Cape && (!command || top!=0xf0020000 || ctrl!=0x1f5 || tot!=0x096c00b4 ||
           comp!=0x3901 || engine || en || tc!=1 || tear!=0x180042))mode=false;
        if(!mode)reject(Mode);
        // Additional displays could be using the same stream even
        // with only one SMR. Refuse any other active CTL before S1.
        if(!onlyCtl())reject(Path);
        if((rev!=Cape && rev!=Waipio) || (rev==Cape && active!=0x10000) ||
           flush || mask!=2 || !same(Ctl+0xec,0) ||
           !same(Ctl+0xf0,0))reject(Path);
        colours();
        index=4;
        for(unsigned i=0;i<8;i++) {
            unsigned p=i<4?Vig[i]:0x24000+(i-4)*0x2000;
            unsigned addr,size,out,row,f,u,o;
            if(!rd(p+0x14,addr) || !rd(p,size) || !rd(p+0xc,out) || !rd(p+0x24,row) ||
               !rd(p+0x30,f) || !rd(p+0x34,u) || !rd(p+0x38,o))return reject(Access);
            if(!addr && !size)continue;
            IOLog("pong-dpu: sspp=%x addr=%x sz=%x dst=%x pitch=%x fmt=%x unpack=%x op=%x\n",
                  p,addr,size,out,row,f,u,o);
            if(addr!=Gop)continue;
            stats.pipe.set(p);stats.stride.set(row);stats.fmt.set(f);stats.unpack.set(u);stats.op.set(o);
            if(i>=4 || index<4 || active!=(1u<<(16+i))) {reject(Path);continue;}
            index=i;stride=row;op=o;
            if((rev==Cape && row!=4320) || size!=Full || out!=Full || row!=pitch || row<4320 || row>5120 ||
               !same(p+8,0) || !same(p+0x10,0) || !same(p+0x170,0) || !same(p+0xb4,0))reject(Geometry);
            if(!formatOK(f,u,o) || (rev==Cape && (f!=0x237ff || o!=0x80000000)))reject(Pixel);
            unsigned q;
            if(!rd(p+0xa00,q))return reject(Access);
            stats.version.set(q);
            for(unsigned j=0;j<Fields;j++)if(!rd(p+Scale[j].offset,saved[j]))return reject(Access);
            firm={Gop,row,f,u,o,0,0,0,0,Full};
            if(!rd(p+0x44,firm.ubwc) || !rd(p+0x48,firm.fetch) || !rd(p+ImageSize,image))return reject(Access);
            stats.image.set(image);
            if(!same(p+0x1c,0) || !same(p+0x28,0))reject(Path);
            latched=firm;
            bool same4=rev==Cape;
            for(const auto &d:Decoder)same4=same4 && mdss.is(d[0],d[1]);
            stats.decoder.set(same4?1:2);
            if(q!=0x3001 || (saved[Fields-1]&1))reject(Scaler);
        }
        if(index>=4)reject(Path);
        surveyBank(true);
        healthy();
        source=Gop;
        if(!why && rev==Cape && !sampleTimestamp())return false;
        return true; // Measure even if this handoff cannot be programmed.
    }
    bool finishSurvey() {
        unsigned te,v;
        if(!clocks(false) || !counts(te,v))return false;
        uint64_t us=micros()-startUs;
        unsigned frames=elapsedFrames(startIntf,v);
        unsigned th=milliHz((te-startTe)&65535,us),vh=milliHz(frames,us);
        stats.sampleUs.set(unsigned(us));stats.delta.set(frames);
        stats.teHz.set(th);stats.intfHz.set(vh);stats.hz.set(vh);
        IOLog("pong-dpu: sampleUs=%llu TE_mHz=%u INTF_mHz=%u QSEED=%x\n",
              (unsigned long long)us,th,vh,stats.version.get());
        IOLog("pong-dpu: delta=%u tsCtl=%x tsEdges=%u tsTicks=%u ts_mHz=%u\n",
              frames,stats.tsCtl.get(),stats.tsEdges.get(),stats.tsTicks.get(),stats.tsHz.get());
        measuring=false;
        if(us<SampleUs || us>4000000 || !saneRate(stats.revision.get(),vh))return reject(Rate);
        lastUs=micros();lastFrame=v;
        return !why && onlyCtl() && surveyBank(false) && healthy() && same(Ctl+0x18,0) && pathStill(gop(),false);
    }
    bool word(unsigned offset,unsigned value) {
        if(!pipeDirty || index>=4 || !pipeWord(offset))return reject(Store);
        return mdss.put(0x1000+Vig[index]+offset,value) || miss(Write,mdp(Vig[index]+offset),value,0,Store);
    }
    // Only Cape's surveyed command-mode handoff may issue manual starts.
    static constexpr unsigned TearReg=Intf+0x288,AutoReg=Intf+0x2b4;
    static constexpr unsigned StartReg=Ctl+0x1c,FlushReg=Ctl+0x18;
    static constexpr unsigned Pp0=1u<<8,ExternalTE=1u<<20,AutoEnable=1u<<31;
    bool manual,outstanding,undoing,timingDirty;
    uint64_t latchStart;
    bool cape() const {return command && stats.revision.get()==Cape;}
    unsigned expectedAuto() const {return stats.refresh.get() & (manual?~AutoEnable:~0u);}
    bool miss(Test test,unsigned off,unsigned want,unsigned got,Reason reason=Latch) {
        unsigned us=unsigned(micros()-latchStart);
        if(!stats.check.get()) {
            stats.checkOff.set(off);stats.expect.set(want);stats.seen.set(got);
            stats.checkPhase.set(stats.waitStep.get());stats.checkUndo.set(undoing);stats.checkUs.set(us);
            stats.failFlush.set(stats.flush.get());stats.failIrq.set(stats.irq.get());
            stats.failDsi.set(stats.dsiStatus.get());stats.failFrame.set(stats.frame.get());
            stats.failRd.set(stats.rdLine.get());stats.failWr.set(stats.wrLine.get());
            stats.check.set(test);
        }
        IOLog("pong-dpu: latch=%s off=%x want=%x got=%x phase=%u undo=%u us=%u flush=%x start=%x irq=%x dsi=%x frame=%u rd=%u wr=%u auto=%x\n",
              testName(test),off,want,got,stats.waitStep.get(),unsigned(undoing),us,stats.flush.get(),
              stats.startBit.get(),stats.irq.get(),stats.dsiStatus.get(),stats.frame.get(),
              stats.rdLine.get(),stats.wrLine.get(),stats.liveAuto.get());
        return reject(reason);
    }
    bool expect(Map &m,unsigned off,Test what,unsigned value) {
        unsigned n;
        if(!m.read(off,n))return miss(Read,m.pa+off,value,0,Access);
        if(what==Auto)stats.liveAuto.set(n);
        return n==value || miss(what,m.pa+off,value,n);
    }
    bool expectMdp(unsigned off,Test what,unsigned value) {
        return expect(mdss,0x1000+off,what,value);
    }
    // Bit 31 is blend_cfg. Linux writes it, but Cape's QSEED3LITE 3.1 reads it
    // back as zero (wrote 80034001, read 00034001).
    static constexpr unsigned QseedStored=~(1u<<31);
    bool expectQseed(unsigned off,unsigned value) {
        unsigned n;
        if(!rd(off,n))return miss(Read,mdp(off),value,0,Access);
        return !((n^value)&QseedStored) || miss(Qseed,mdp(off),value,n);
    }
    bool verifyLatch(const Look &l) {
        unsigned p=Vig[index];
        stats.waitStep.set(8);
        return expectMdp(FlushReg,FlushZero,0) &&
            expect(mdss,0,Revision,stats.revision.get()) && expect(dsi,4,DsiCtrl,stats.dsictrl.get()) &&
            expectMdp(Intf,Engine,stats.engine.get()) && expectMdp(Intf+0xa8,Counting,stats.countEn.get()) &&
            expectMdp(Intf+0x280,Mux,stats.mux.get()) && expectMdp(Intf+0x284,TearCheck,stats.tc.get()) &&
            expectMdp(TearReg,Tear,stats.tear.get()) && expectMdp(Intf+0x28c,Height,stats.syncHeight.get()) &&
            expectMdp(AutoReg,Auto,expectedAuto()) &&
            (!cape() || (expect(dsi,0x5c,Total,0x096c00b4) && expect(dsi,0x2a8,Compression,0x3901))) &&
            expectMdp(p+0x14,Address,l.addr) && expectMdp(p+0x24,Row,l.row) &&
            expectMdp(p+0x1c,Address,l.meta) && expectMdp(p+0x28,Row,l.metaRow) &&
            expectMdp(p+0x30,Format,l.fmt) && expectMdp(p+0x34,Format,l.unpack) && expectMdp(p+0x38,Format,l.op) &&
            expectMdp(p,Size,l.size) &&
            expectQseed(p+0xa04,field(Fields-1,l.size)) &&
            ((route.ok() && bank==route.bank) || miss(Ownership,0,route.bank,bank)) &&
            expect(smmu,0x800+route.group*4,Smr,route.match) && expect(smmu,0xc00+route.group*4,S2cr,bank) &&
            expect(smmu,0x1000+bank*4,Cbar,stats.cbar.get()) && expect(smmu,0x1800+bank*4,Cba2r,1) &&
            expect(smmu,cbPage(bank),Sctlr,bankDirty?stats.cbEnable.get():oldSctlr);
    }
    // Which of the scaler's words read back as something else. Only SRC_SIZE and the operation are known to read back as
    // written, and those two are checked above. The rest is evidence in kern.pong_dpu_scale_stats, not a reason to stop.
    void compare(const Look &l) {
        unsigned n=0;
        for(unsigned i=0;i<=Fields;i++) {
            const unsigned off=i<Fields?Scale[i].offset:ImageSize;
            const unsigned want=off==0x38?l.op:i<Fields?field(i,l.size):l.size;
            unsigned got;
            if(!rd(Vig[index]+off,got))return;
            if(!((got^want)&(off==0xa04?QseedStored:~0u)) || n++)continue;
            stats.differOff.set(off);stats.differWant.set(want);stats.differGot.set(got);
        }
        stats.differ.set(n);
    }
    bool sample() {
        if(!clocks(false))return miss(BadClock,0,1,0,Clock);
        unsigned flush,irq,frame,rdptr,wr,status,start;
        if(!rd(FlushReg,flush) || !rd(0x14,irq) || !edge(frame) ||
           !rd(Intf+0x298,rdptr) || !rd(Intf+0x2b0,wr) || !dsi.read(8,status) ||
           !rd(StartReg,start))return miss(Read,stats.where.get(),1,0,Access);
        stats.flush.set(flush);stats.irq.set(irq);stats.rdLine.set(rdptr&65535);stats.wrLine.set(wr&65535);
        stats.dsiStatus.set(status);stats.startBit.set(start&1);
        if(status>>31)return miss(DsiFault,dsi.pa+8,0,status,Fault);
        if(flush&~(Flush[index]|flushing))return miss(Foreign,mdp(FlushReg),0,flush,Changed);
        return true;
    }
    unsigned mdp(unsigned off) const {return mdss.pa+0x1000+off;}
    bool idle() const {
        unsigned wr=stats.wrLine.get();
        return !(stats.dsiStatus.get()&6) && (!wr || wr==2412);
    }
    bool waitFailure(bool needDone) {
        if(stats.flush.get())return miss(FlushZero,mdp(FlushReg),0,stats.flush.get());
        if(stats.startBit.get())return miss(Start,mdp(StartReg),0,stats.startBit.get());
        if(needDone && !(stats.irq.get()&Pp0))return miss(PpDone,mdp(0x14),Pp0,stats.irq.get()&Pp0);
        if(stats.dsiStatus.get()&6)return miss(BusyOff,dsi.pa+8,0,stats.dsiStatus.get()&6);
        return miss(WriteLine,mdp(Intf+0x2b0),2412,stats.wrLine.get());
    }
    // With AUTO off, there can be at most one start. Do not depend on
    // sampling its busy pulse, or on repeated INTF counts during WS idle.
    // One panel transfer takes 8 to 17 ms. If present() held the display gate
    // for all of it, WindowServer could not queue the next frame meanwhile.
    // Only the thread inside present() lets go, one millisecond at a time.
    // The link lock stays held: every other user of it on the gate must go
    // through stop(), which first waits for the flight to land.
    IOWorkLoop *gate;
    thread_t flyer;
    void (*onNap)(void *);
    void *napper;
    // A new address goes live at the panel's next refresh: wake just after it.
    uint64_t soon() const {
        uint64_t t,after;
        clock_interval_to_deadline(1,kMillisecondScale,&t);
        nanoseconds_to_absolutetime(60000,&after);
        const uint64_t edge=nextEdge+after;
        return nextEdge && edge>mach_absolute_time() && edge<t?edge:t;
    }
    // IOWorkLoop::sleepGate() is protected. commandSleep() would need another
    // event source for the same call.
    struct Gate : IOWorkLoop {using IOWorkLoop::sleepGate;};
    void rest(void *event) {
        AbsoluteTime until=soon();
        int (IOWorkLoop::*wait)(void *,AbsoluteTime,UInt32)=&Gate::sleepGate;
        (gate->*wait)(event,until,THREAD_UNINT);
    }
    void nap() {
        if(!gate || flyer!=current_thread() || !gate->inGate()) {IOSleep(1);return;}
        rest(&flyer);
        if(onNap)onNap(napper);
    }
    bool landed() {
        for(unsigned i=0;i<120 && flyer && flyer!=current_thread();i+=!PongLtpo::held()) {
            if(!gate || !gate->inGate())IOSleep(1);
            else rest(&onNap);
        }
        return !flyer || flyer==current_thread();
    }
    bool drain(bool needDone) {
        stats.waitStep.set(needDone?7:5);
        if(needDone)pongPoint(34);
        uint64_t end=micros()+42000;
        for(unsigned i=0;i<43 && micros()<end;i++) {
            if(!sample())return false;
            if(!stats.flush.get() && !stats.startBit.get() && idle() &&
               (!needDone || (stats.irq.get()&Pp0))) {
                if(needDone){outstanding=false;stats.done.add();pongPoint(35,stats.wrLine.get());}
                lastFrame=stats.frame.get();lastUs=micros();
                return true;
            }
            if(needDone)nap();
            else IOSleep(1);
        }
        return waitFailure(needDone);
    }
    // The new address is live once FLUSH and START have cleared. From then on
    // nothing reads the previous buffer (its own transfer was drained first),
    // so the swap may complete while the panel still receives this one.
    // `outstanding` stays set. The next user of the link drains it.
    bool taken() {
        stats.waitStep.set(7);
        const uint64_t begin=micros();
        for(unsigned i=0;i<400 && micros()-begin<42000;i++) {
            if(!sample())return false;
            if(!stats.flush.get() && !stats.startBit.get()){pongPoint(33,unsigned(micros()-begin));return true;}
            if(micros()-begin<200)IODelay(10);
            else nap();
        }
        return waitFailure(false);
    }
    bool control(unsigned off,unsigned value,Test test) {
        if(!mdss.put(0x1000+off,value))return miss(Write,mdp(off),value,0,Store);
        __asm__ volatile("dsb sy" ::: "memory");
        return expectMdp(off,test,value);
    }
    bool pauseAuto() {
        if(manual)return drain(false);
        // Linux dpu_hw_intf_disable_autorefresh: gate external TE, preserve
        // interval, settle and drain, reconnect TE even on an abort.
        stats.waitStep.set(5);
        timingDirty=true;
        unsigned tear=stats.tear.get();
        bool ok=control(TearReg,tear&~ExternalTE,Tear);
        if(ok) {
            manual=true; // restore even on a lost readback
            ok=control(AutoReg,expectedAuto(),Auto);
            if(ok){IODelay(100);ok=drain(false);}
        }
        bool restored=control(TearReg,tear,Tear);
        return ok && restored;
    }
    bool clearDone() {
        // PP0 is the only active path on the pinned Cape handoff. W1C
        // just this sticky raw status. Never change interrupt enables.
        if(!mdss.put(0x1000+0x18,Pp0))return miss(Write,mdp(0x18),Pp0,0,Store);
        __asm__ volatile("dsb sy" ::: "memory");
        unsigned irq;
        if(!rd(0x14,irq))return miss(Read,mdp(0x14),0,0,Access);
        stats.irq.set(irq);
        return !(irq&Pp0) || miss(PpClear,mdp(0x14),0,irq&Pp0);
    }
    bool resumeAuto() {
        stats.waitStep.set(9);
        if(!control(TearReg,stats.tear.get(),Tear) ||
           !control(AutoReg,stats.refresh.get(),Auto))return false;
        manual=false;
        // CPU GOP requires autonomous fetches even without more swaps.
        if(!boundary())return false;
        timingDirty=false;
        return true;
    }
    bool submit() {
        if(cape()) {
            stats.waitStep.set(6);
            if(!expectMdp(AutoReg,Auto,expectedAuto()) || !expectMdp(TearReg,Tear,stats.tear.get()) ||
               !expectMdp(FlushReg,FlushZero,0))return false;
            unsigned irq;
            if(!rd(0x14,irq))return miss(Read,mdp(0x14),0,0,Access);
            stats.irq.set(irq);
            if(irq&Pp0)return miss(PpClear,mdp(0x14),0,irq&Pp0);
            if(!manual)return miss(Auto,mdp(AutoReg),1,stats.liveAuto.get());
        }
        __asm__ volatile("dsb sy" ::: "memory");
        if(!mdss.put(0x1000+FlushReg,flushing))return miss(Write,mdp(FlushReg),flushing,0,Store);
        if(!cape())return boundary();
        __asm__ volatile("dsb sy" ::: "memory");
        outstanding=true;
        if(!mdss.put(0x1000+StartReg,1))return miss(Write,mdp(StartReg),1,0,Store);
        stats.kicks.add();
        pongPoint(32,stats.kicks.get());
        __asm__ volatile("dsb sy" ::: "memory");
        return flyer && early()?taken():drain(true);
    }
    // The display gate owns software state and pins. Hold the shared link
    // only around hardware work. No DCS in the gap before stop() on failure.
    bool transact(unsigned target,const Look &l={}) {
        Transfer guard;
        latchStart=micros();undoing=target==0;
        if(guard.lock && !dcsFailed)PongLtpo::beforeFrame(*this);
        if(!guard.lock || dcsFailed)return miss(Link,0,1,0,Prereq);
        bool ok=false;
        switch(target) {
        case 0:
            ok=pipeDirty?latch(gop(),false,true):(!timingDirty || (clocks(false) && resumeAuto()));
            break;
        case 2: ok=surveyBank(false) && boundary() && latch(gop(),false);break;
        case 3: ok=enable() && latch(gop(Alias),false) && latch(gop(),false);break;
        case 4: ok=latch(l,true);break;
        }
        linkUnsafe=!ok && (pipeDirty || timingDirty);
        return ok;
    }
    // AUTO handoff rehearsal and restart. Waipio retains dpu4 sequencing.
    bool boundary() {
        unsigned before;
        if(!edge(before))return miss(Read,mdp(Intf+0xac),1,0,Access);
        const uint64_t begin=micros();
        bool busy=false;
        stats.waitStep.set(1);
        for(unsigned i=0;i<42 && micros()-begin<42000;i++) {
            IOSleep(1);
            if(!sample())return false;
            if(stats.flush.get()) {
                if(busy)return miss(Pending,mdp(FlushReg),0,stats.flush.get(),Changed);
                continue;
            }
            stats.waitStep.set(2);
            unsigned n=stats.frame.get();
            if(n==before)continue;
            if(!passed(before,n))return miss(Frame,mdp(Intf+0xac),before+1,n,Stalled);
            if(command) {
                if(stats.dsiStatus.get()&4)busy=true;
                stats.waitStep.set(busy?4:3);
                if(!busy || !idle())continue;
            }
            lastFrame=n;lastUs=micros();stats.waitStep.set(0);
            return true;
        }
        if(stats.flush.get())return miss(FlushZero,mdp(FlushReg),0,stats.flush.get());
        if(stats.frame.get()==before)return miss(Frame,mdp(Intf+0xac),before+1,before);
        if(!busy)return miss(BusyOn,dsi.pa+8,4,stats.dsiStatus.get()&4);
        return waitFailure(false);
    }
    bool latch(const Look &l,bool small,bool undo=false) {
        latchStart=micros();undoing=undo;
        if(index>=4 || !clocks(false))return miss(BadClock,0,1,0,Clock);
        if(outstanding && !drain(true))return false;
        unsigned pending;
        if(!rd(FlushReg,pending))return miss(Read,mdp(FlushReg),0,0,Access);
        if(pending && (cape() || (pending&~Flush[index]) || !undo || !boundary()))
            return miss(Pending,mdp(FlushReg),0,pending,Changed);
        if(!onlyCtl() || !modeStill() || !same(FlushReg,0) ||
           !same(Ctl+0xfc,1u<<(16+index)) || !same(Ctl+0xf4,2) ||
           !same(Ctl+0xec,0) || !same(Ctl+0xf0,0) || !same(Ctl+0x14,stats.ctl.get()) ||
           !belongs() || !smmu.is(cbPage(bank),bankDirty?stats.cbEnable.get():oldSctlr))
            return miss(Ownership,0,1,0,Changed);
        if(!undo && (!pathStill(latched,scaled) || !healthy()))return reject(Changed);
        if(!undo && (!stats.requested.get() || pong_touch_state()!=208 || pong_gpu_state()!=5))return reject(Prereq);
        const bool layout=small!=scaled || l.size!=latched.size || undo,larger=l.size!=Full && l.size!=Half;
        if(small && scaled && !shown)return reject(Geometry);
        const bool other=layout || !l.meta!=!latched.meta || l.row!=latched.row || l.metaRow!=latched.metaRow;
        if(cape()) {
            // Prove PP0 activity on the inherited path, then discard its
            // sticky completion BEFORE touching a shadow register.
            if(!manual && !(stats.irq.get()&Pp0))return miss(PpDone,mdp(0x14),Pp0,0);
            if(!pauseAuto() || !clearDone())return false;
        }
        pipeDirty=true;
        if(layout) {
            for(unsigned i=0;i<Fields;i++)
                if(!word(Scale[i].offset,field(i,l.size)))return false;
            if(larger || imaged) {
                imaged=true; // until the firmware's word has latched again
                if(!word(ImageSize,larger?l.size:image))return false;
            }
        }
        if(other && (!word(0x30,l.fmt) || !word(0x34,l.unpack) || !word(0x38,l.op) || !word(0x24,l.row) || !word(0x28,l.metaRow) ||
                     !word(0x44,l.ubwc) || !word(0x48,l.fetch) || !word(0x138,1u<<31)))return false;
        if((other || l.meta) && !word(0x1c,l.meta))return false;
        if(!paint(!small) || !word(0x14,l.addr) || !submit() || !verifyLatch(l))return false;
        painting();
        latched=l;imaged=larger;
        if(layout && larger)compare(l);
        if(!undo && !healthy())return false;
        if(cape() && l.addr==Gop && !resumeAuto())return false;
        stats.waitStep.set(0);
        source=l.addr;scaled=small;pipeDirty=l.addr!=Gop || small;
        stats.txn.add();
        return true;
    }
    // The display gate pins the last successfully latched front until
    // completion. Copy visible bytes only. PFB1 via=cpu, as for a blit.
    PongSnap::Result snapshot(PongSnap::Presented &p) {
        if(!shown || shown>Slots || !scaled || failed || source!=look(shown-1).addr)
            return {EIO,"front"};
        const auto &s=slots[shown-1];
        if(s.packed.bytes && s.size!=raster())return {EIO,"scaled"}; // more than a packet holds, and no reader knows its size
        if(!s.packed.bytes!=!PongSnap::packed)return {EIO,s.packed.bytes?"compressed":"linear"};
        if(s.pid<=0 || s.pid!=p.pid || s.pid!=PongSnap::currentWS())
            return {ECANCELED,"session"};
        if(!s.mem || !s.view || !s.view->getVirtualAddress() ||
           s.view->getLength()<s.mem->getLength() ||
           !(s.packed.bytes?s.packed.bytes<=PongSnap::PackedBytes && s.packed.bytes<=s.mem->getLength():
                            allowedSurface(s.pitch,s.mem->getLength(),s.mem->getLength(),s.size)))
            return {EIO,"mapping"};
        if(!PongSnap::claim())return {ETIMEDOUT,"claim"};
        const auto *src=static_cast<const uint8_t *>(pongStage(s.mem,s.view));
        auto *dst=PongSnap::packet->pixels;
        if(s.packed.bytes) {
            // As the panel reads it. Only the GPU can unpack it.
            memcpy(dst,src,s.packed.bytes);
            PongSnap::layout={s.packed.bytes,s.packed.pixels,s.packed.pitch,s.packed.flags};
            p.finish(s.pid,stride,dst,true);
            return {ETIMEDOUT,"writer"};
        }
        if(s.size!=raster())PongMode::shrink(dst,src,s.pitch,wide(s.size),high(s.size));
        else for(unsigned y=0;y<PongMode::Height;++y)
            memcpy(dst+y*PongMode::Width,src+y*s.pitch,PongMode::Width*4);
        p.finish(s.pid,stride,dst,true);
        return {ETIMEDOUT,"writer"};
    }
    // Rebuild GOP only for an explicit idle switch. An invalidated
    // session gets black, never an untagged snapshot or a prior desktop.
    void mirror(IOMemoryMap *boot) {
        if(!shown || !boot || boot->getPhysicalAddress()!=Gop ||
            boot->getLength()<uint64_t(stride)*2412)return;
        auto &s=slots[shown-1];
        void *dst=reinterpret_cast<void *>(boot->getVirtualAddress());
        if(!dst)return;
        const uint32_t from[4]={0,0,wide(s.size),high(s.size)},to[4]={0,0,1080,2412};
        const bool ours=s.pid>0 && s.pid==PongSnap::currentWS() && s.mem && s.view && !s.packed.bytes;
        if(ours && s.size==raster())
            PongMode::copyRows<false>(dst,stride,pongStage(s.mem,s.view),s.pitch,nullptr);
        else if(!ours || !native_legacy_blit_scaled(dst,boot->getLength(),stride,1080,2412,pongStage(s.mem,s.view),
                                                    s.mem->getLength(),s.pitch,from,to,0,nullptr,0xff000000U))
            native_legacy_fill_pixels(dst,boot->getLength(),stride,1080,2412,0xff000000U);
        __asm__ volatile("dsb sy":::"memory");
    }
    void stop(IOMemoryMap *boot,unsigned fault=0,unsigned line=__builtin_LINE()) {
        // Another gate client may arrive while present() sleeps. If its
        // flight never lands, quarantine: the pins must outlive the DMA.
        if(!landed()){stats.restore.set(2);failed=true;note("flight stuck, pins held");return;}
        if(failed || (!level && !measuring && !pipeDirty && !timingDirty && !bankDirty && !stats.requested.get()))return;
        // The caller's line names the check that gave up.
        const bool packedFront=latched.meta!=0;
        // The picture that was on its way, or else the one on screen.
        const unsigned last=stats.armed.get()?stats.armed.get():shown;
        const bool large=last && slots[last-1].mem && slots[last-1].size!=raster(),largePacked=large && slots[last-1].packed.bytes;
        IOLog("pong-dpu: stop line=%u fault=%u why=%u shown=%u outstanding=%u flips=%u\n",
              line,fault,unsigned(why),unsigned(shown),unsigned(outstanding),stats.flips.get());
        if(pipeDirty || bankDirty || timingDirty) {
            mirror(boot);
            // Until the physical address has latched, losing translation
            // could send DMA to a stale IOVA. Quarantine on uncertainty.
            bool ok=(!(pipeDirty || timingDirty) || transact(0)) && disable();
            stats.restore.set(ok?1:2);
            if(!ok){failed=true;fault=Restore;}
            else {shown=0;stats.show.set(0);}
        }
        if(fault){stats.blocked.set(1);stats.error.set(fault);}
        // Not the first suspect, but the only one that can go: the driver unpacks its surfaces again.
        if(fault && packedFront && fault!=Prereq) {
            __atomic_store_n(&Pairs::mode,0u,__ATOMIC_RELEASE);
            IOLog("pong-dpu: compressed front off, fault=%u errors=%x\n",fault,stats.packedErrors.get());
        }
        // The same for the scaler, once compressed pictures are out of question: the CPU shrinks and copies again.
        if(large && (fault==Fault || fault==Latch || fault==Stalled || fault==Store)) {
            stats.shrinkFaults.add();
            if(!largePacked) {
                __atomic_store_n(&scaling,0u,__ATOMIC_RELAXED);
                IOLog("pong-dpu: scaler off, fault=%u\n",fault);
            }
        }
        stats.shrinkNow.set(0);
        __atomic_thread_fence(__ATOMIC_SEQ_CST); // all of the above before pong_dpu_hold sees zero
        stats.eligible.set(0);stats.requested.set(0);stats.ready.set(0);stats.level.set(0);
        if(!failed)stats.armed.set(0);
        level=0;measuring=false;confirmed=false;good=0;stats.good.set(0);
        nextEdge=0;
        note(failed?"unconfirmed GOP, pins held":fault?"refused":"off");
        why=0;
    }
    void phase(Phase p) {
        stats.phase.set(unsigned(p));stats.goal.set(goal);stats.tries.set(tries);
    }
    // Sleep, or a WindowServer blank. Not a fault: drain, restore the
    // firmware pipe, then climb to the same goal after the wake.
    void drop(IOMemoryMap *boot) {
        resume=goal!=0;
        stats.drops.add();
        stop(boot);
    }
    void blanked(IOMemoryMap *boot) {
        good=0;
        if(shown)drop(boot);
    }
    // Every retired copy of a surface. Only a full frame of the current
    // WindowServer session counts as good.
    void copied(bool tagged) {
        good=!tagged?0:good<~0u?good+1:good;
        stats.good.set(good);
    }
    static unsigned take(Counter &c) {return __atomic_exchange_n(&c.n,0u,__ATOMIC_ACQ_REL);}
    void orders() {
        if(!primed) {
            primed=true;
            if(automatic())goal=4;
        }
        if(const unsigned v=take(stats.autoOrder)) {
            stats.automatic.set(v);
            tries=0;
            // Off freezes the present level. It doesn't tear anything down.
            if(v==2){goal=4;restUs=0;}
            else if(!resume)goal=level;
        }
        if(const unsigned v=take(stats.order)) {
            goal=v-1;tries=0;restUs=0;
            resume=goal && !level && !stats.requested.get();
        }
    }
    // The same proof as for an explicit zero. restore==0 means that this
    // climb had not written anything yet.
    bool rearm() {
        if(bankDirty || pipeDirty || timingDirty || measuring || shown || stats.armed.get() ||
           stats.restore.get()==2)return false;
        stats.error.set(0);stats.reason.set(0);stats.blocked.set(0);
        note("rearmed");
        return true;
    }
    // Back at the copied path. Keep the evidence, choose the pause.
    void fell(uint64_t now) {
        const bool parked=resume;
        active=resuming=false;reached=0;since=now;restUs=0;
        if(parked || !goal)return;
        const unsigned fault=stats.blocked.get()?stats.error.get():0;
        stats.falls.add();
        stats.lastFault.set(fault);stats.lastReason.set(stats.reason.get());
        stats.lastWire.set(stats.wireCheck.get());stats.lastLatch.set(stats.check.get());
        // A lost prerequisite, a frame that isn't ours to flip, or a third
        // surface set after a good run are normal life. All else is a try.
        const bool normal=fault==Prereq || (!fault && stats.reason.get()==Input) ||
            (fault==Wire && stats.wireCheck.get()==Capacity && stats.flips.get()-from>=EarnedFlips);
        restUs=RestSeconds[normal?0:tries<MaxTries?tries:MaxTries-1]*1000000ull;
        if(!normal)++tries;
    }
    void ask(unsigned from) {
        __atomic_compare_exchange_n(&stats.requested.n,&from,from+1,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
    }
    // Chooses only the next level to ask for. tick() keeps every check and
    // is the only code that goes on to the hardware.
    void plan(bool on) {
        const uint64_t now=micros();
        const unsigned want=stats.requested.get(),ready=stats.ready.get();
        stats.waitMs.set(0);
        if(want || level) {
            active=true;
            if(ready!=reached){reached=ready;since=now;}
            phase(Phase::Climbing);
            if(want!=level || ready!=level)return;
            if(level<goal) {
                if(now-since>=StepUs)ask(level);
                return;
            }
            phase(Phase::Running);
            if(resuming){resuming=false;stats.resumes.add();note("resumed");}
            if(tries && now-since>=ProvenUs)tries=0;
            return;
        }
        if(active)fell(now);
        // Without the automatic climb a refusal or a stop ends it, as ever.
        if(!automatic() && (!resume || stats.blocked.get())){goal=0;resume=false;}
        if(!goal){phase(Phase::Off);return;}
        if(stats.dcsError.get() || (tries>=MaxTries && !resume)){phase(Phase::GaveUp);return;}
        if(!on || pong_touch_state()!=208 || pong_gpu_state()!=5 || pong_panel_dark()) {
            since=now;phase(Phase::Prereq);return;
        }
        const uint64_t pause=resume?ResumeUs:restUs>SteadyUs?restUs:SteadyUs;
        if(now-since<pause) {
            stats.waitMs.set(unsigned((pause-(now-since))/1000));
            phase(Phase::Rest);return;
        }
        if(good<(resume?1:SteadyFrames)){phase(Phase::Frames);return;}
        if(stats.blocked.get() && !rearm()){phase(Phase::GaveUp);return;}
        resuming=resume;resume=false;active=true;from=stats.flips.get();
        stats.climbs.add();
        phase(Phase::Climbing);
        ask(0);
    }
    // Frames that follow each other without a pause start early flips and
    // never come back to the clock tick. It must still run: for the sleep
    // hold, for new orders, and every 50 ms for the USB and fault checks.
    bool due() const {
        return stats.hold.get() || stats.order.get() || stats.autoOrder.get() || micros()-ticked>50000;
    }
    void tick(IOMemoryMap *boot,bool on) {
        if(flyer && flyer!=current_thread())return; // mid-flight, look again next tick
        confirmed=false;ticked=micros();
        if(failed){phase(Phase::Quarantine);return;}
        orders();
        if(stats.hold.get()) {
            if(level || stats.requested.get())drop(boot);
            copied(false); // only frames after the wake count
            phase(failed?Phase::Quarantine:Phase::Held);
            return;
        }
        plan(on);
        unsigned want=stats.requested.get();
        if(!want && !level) {
            // Only this gate owns the dirty flags and pins. A zero is not
            // permission to release quarantine or retry a failed rollback.
            if(__atomic_exchange_n(&stats.ack.n,0u,__ATOMIC_ACQUIRE) &&
               !bankDirty && !pipeDirty && !timingDirty && !measuring && !shown && !stats.armed.get() &&
               stats.restore.get()==1 && stats.blocked.get()) {
                stats.error.set(0);stats.reason.set(0);stats.blocked.set(0);
                note("rearmed");
            }
            return;
        }
        if(!want || !on || stats.dcsError.get() || pong_touch_state()!=208 || pong_gpu_state()!=5) {
            stop(boot,want?Prereq:0);return;
        }
        if(!level) {
            clearWire();clearLatch();
            stats.restore.set(0);stats.reason.set(0);stats.hz.set(0);
            stats.cbWhy.set(0);stats.cbOp.set(0);stats.cbOff.set(0);stats.cbUndo.set(0);
            stats.cbWantHi.set(0);stats.cbWantLo.set(0);stats.cbGotHi.set(0);stats.cbGotLo.set(0);
            stats.cbEnable.set(0);
            stats.tsCtl.set(0);stats.tsEdges.set(0);stats.tsTicks.set(0);stats.tsHz.set(0);
            stats.sampleUs.set(0);stats.delta.set(0);stats.waitStep.set(0);stats.teHz.set(0);stats.intfHz.set(0);
            level=1;stats.level.set(1);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            if(stats.hold.get()){drop(boot);return;}
            PE_Video video={};
            if(!boot || boot->getPhysicalAddress()!=Gop || PE_current_console(&video) ||
               video.v_baseAddr!=Gop || video.v_width!=1080 || video.v_height!=2412 ||
               video.v_rotate || video.v_depth!=32 || video.v_rowBytes>5120 ||
               boot->getLength()<video.v_rowBytes*2412 || !survey(unsigned(video.v_rowBytes))) {
                stop(boot,why?why:Prereq);return;
            }
            note("survey");return;
        }
        if(measuring) {
            if(micros()-startUs<SampleUs)return;
            if(!finishSurvey()){stop(boot,why?why:Changed);return;}
            if(stats.requested.get()!=1){stop(boot);return;}
            stats.eligible.set(1);stats.ready.set(1);note("eligible");return;
        }
        if(level>=1) {
            unsigned n;
            if(!clocks(false) || !healthy() || !edge(n) || !pathStill(latched,scaled) ||
               (bankDirty && (!belongs() || !smmu.is(cbPage(bank),stats.cbEnable.get())))) {
                stop(boot,why?why:Changed);return;
            }
            if(n!=lastFrame){lastFrame=n;lastUs=micros();}
            else if(!manual && micros()-lastUs>70000){stop(boot,Stalled);return;}
        }
        if(want==level)return;
        if(want!=level+1 || ((want==2 || want==3) && !transact(want))) {
            stop(boot,why?why:Changed);return;
        }
        level=want;stats.level.set(level);stats.ready.set(level);note("ready");
    }
    bool mixed(unsigned size) const {
        for(const auto &s:slots)if(s.mem && s.size!=size)return true;
        return false;
    }
    // Never give CA a page which the hardware could still be reading.
    bool owns(const void *page) const {return !shown || slots[shown-1].own==page;}
    bool quarantine() const {return failed && (shown || stats.armed.get());}
    bool live() const {return level==4 && !failed && stats.requested.get()==4;}
    bool present(IOMemoryMap *boot,OSObject *surface,IOMemoryDescriptor *mem,
                 uint64_t pitch,uint64_t allocation,unsigned format,int pid,bool fence,
                 uint64_t w=PongMode::Width,uint64_t h=PongMode::Height) {
        if(!live())return false;
        const unsigned size=shape(w,h);
        stats.srcStride.set(unsigned(pitch));stats.srcFmt.set(format);
        unsigned bad=!fence?Producer:
            pid<=0 || format!=Bgra || !size || !allowedSurface(pitch,mem->getLength(),allocation,size)?Input:OK;
        if(bad) {
            if(shown)stop(boot);
            return refuse(bad);
        }
        // Another size is another layout and brings its own row. The same size with another row is not a change that we know.
        const bool resized=shown && slots[shown-1].size!=size;
        if(shown && ((slots[shown-1].pitch!=pitch && !resized) || slots[shown-1].pid!=pid)) {
            stop(boot);return refuse(Input);
        }
        if(!belongs() || !healthy() || !smmu.is(cbPage(bank),stats.cbEnable.get())) {
            stop(boot,why?why:Changed);return refuse(Changed);
        }
        const uint64_t begin=micros();
        int k=acquire(surface,mem,unsigned(pitch),size,pid);
        if(k<0 && stats.wireCheck.get()==Capacity && mixed(size)) {
            // The surfaces of the size before still have their slots, and no entry is reused while the panel reads through
            // the table. Go through the firmware's picture once, as for a sleep, and come back with an empty table.
            stats.refills.add();
            drop(boot);return refuse(Input);
        }
        if(k<0) {
            refuse(Wire);stop(boot,why?why:Wire);return false;
        }
        if(!live() || pong_gpu_state()!=5 || pong_touch_state()!=208 ||
           pid!=PongSnap::currentWS()) {
            stop(boot);return refuse(Prereq);
        }
        const unsigned next=unsigned(k);
        stats.armed.set(next+1);
        flyer=early()?current_thread():nullptr;
        pongPoint(30,stats.flips.get()+1);
        const bool flown=transact(4,look(next));
        pongPoint(31,stats.flips.get()+1,flown);
        flyer=nullptr;
        if(!flown) {
            refuse(why?why:Latch);stop(boot,why?why:Latch);return false;
        }
        shown=next+1;stats.show.set(shown);stats.armed.set(0);
        unsigned us=unsigned(micros()-begin);
        stats.sumUs.add(us);stats.lastUs.set(us);
        if(us>stats.maxUs.get())stats.maxUs.set(us);
        confirmed=true;
        if(stats.flips.add()==1)note("first flip");
        stats.lastPacked.set(latched.meta!=0);
        if(resized)stats.resizes.add();
        stats.shrinkNow.set(size!=raster());
        if(size!=raster()){stats.shrunk.add();stats.shrinkSize.set(size);}
        __atomic_store_n(&Pairs::serving,1u,__ATOMIC_RELEASE);
        if(latched.meta)stats.packedFlips.add();
        return true;
    }
};
static Driver device;
// Read only. A panel command must not start while a frame is on its way.
// The caller holds the link lock, so no new frame can start meanwhile.
static void quiet() {
    for(unsigned i=0;i<43 && __atomic_load_n(&device.outstanding,__ATOMIC_ACQUIRE);i++) {
        unsigned irq,status;
        if(!device.rd(0x14,irq) || !device.dsi.read(8,status))return;
        if((irq&(1u<<8)) && !(status&6))return;
        IOSleep(1);
    }
}
// Sleep/PongDispCold.cpp takes the display's power away (false) or has brought it back with every register as it was (true).
// Away only while the panel's worker holds the driver at the firmware's picture and there is nothing left to undo: then the display gate
// writes nothing, and the next climb looks at every register afresh. Under the link lock, so no command or frame is on its way.
extern "C" bool pong_dpu_power(bool on) {
    using namespace PongDispGate;
    if(on){open(pong_display_gate);return true;}
    Transfer guard;
    if(!guard.lock || !stats.hold.get() || pong_dpu_busy() || dcsFailed || linkUnsafe || device.failed || device.bankDirty ||
       device.pipeDirty || device.timingDirty || device.measuring || device.outstanding)return false;
    close(pong_display_gate);
    for(unsigned ms=0;!isEmpty(pong_display_gate);ms++) {
        if(ms==100){open(pong_display_gate);return false;}
        IOSleep(1);
    }
    return true;
}
static bool fenceOK;
// Whether the driver draws this surface into a companion. Then its own memory shows an old picture.
static bool stale(IOMemoryDescriptor *mem) {
    if(!stats.paired.get() || !mem || mem->prepare()!=kIOReturnSuccess)return false;
    IOByteCount n=0;
    Pairs::Pair pair=Pairs::find(mem->getPhysicalSegment(0,&n,kIOMemoryMapperNone));
    mem->complete();
    const bool yes=pair.mem!=nullptr;
    OSSafeReleaseNULL(pair.mem);
    if(yes)stats.packedDark.add();
    return yes;
}
} // namespace PongDpu
#include "PongLtpo.h"
extern "C" bool pong_display_edge(uint64_t now,uint64_t *next,uint64_t *period) {
    if(!PongLtpo::known())return false;
    uint64_t edge=__atomic_load_n(&PongDpu::device.nextEdge,__ATOMIC_RELAXED);
    const uint64_t p=__atomic_load_n(&PongDpu::device.period,__ATOMIC_RELAXED);
    if(!edge || !p || edge>now+2*p)return false;
    if(edge<=now) {
        const uint64_t n=(now-edge)/p+1;
        if(n>240)return false;
        edge+=n*p;
    }
    *next=edge;*period=p;
    return true;
}
