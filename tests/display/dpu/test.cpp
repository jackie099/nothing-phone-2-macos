#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cerrno>
#include <map>
#include <cstring>
#include "NativeScanReturn.h"
#include <vector>
#ifndef ZOOM
#define ZOOM 2
#endif
#include "PongDpuPlan.h"
// What the kernel would find on its command line.
extern "C" int PE_parse_boot_argn(const char *n,void *v,int z){
 assert(!strcmp(n,"pong-zoom") && z==4);*static_cast<unsigned *>(v)=ZOOM;return 1;
}
using namespace PongDpu;
// A frame as macOS allocates it: rows of 64 pixels, the length in CPU pages.
static constexpr unsigned FrameRow=ZOOM==1?4352:2304,Rows=2412/ZOOM,Wide=1080/ZOOM,SpanOf=(FrameRow*Rows+4095)&~4095u,
 LengthOf=(SpanOf+16383)&~16383u,SizeOf=ZOOM==1?Full:Half,ScalerOf=ZOOM==1?0x4000:0x34001;
static_assert(ZOOM==1?SpanOf==0xa03000 && LengthOf==0xa04000:SpanOf==0x2a7000 && LengthOf==2785280);
static constexpr unsigned D=0xae94000,M=0xae01000,S=0x15000000,C=S+cbPage(3),P=M+Vig[0];
#include <mutex>
#include <thread>
#include <atomic>
using IOLock=std::mutex;
static IOLock *IOLockAlloc(){return new IOLock;}
static void IOLockFree(IOLock *p){delete p;}
#ifdef JOINED
// One virtual clock for all threads: a blocked lock must let the owner run.
void simSleep(unsigned ms);uint64_t simNow();
static void IOLockLock(IOLock *p){while(!p->try_lock())simSleep(1);}
#else
static void (*lockWait)();static void *lockOwner;static char *me(){static thread_local char c;return &c;}
static void IOLockLock(IOLock *p){if(!lockWait)p->lock();else while(!p->try_lock())lockWait();lockOwner=me();}
#endif
// The panel worker was told that it owns the display.
#ifdef JOINED
bool quietNow();
#else
static std::atomic<bool> granted;
static bool quietNow(){return granted;}
#endif
using AbsoluteTime=uint64_t;using UInt32=uint32_t;using thread_t=void *;
enum{THREAD_UNINT,kMillisecondScale};
static thread_t current_thread(){static thread_local char me;return &me;}
static void clock_interval_to_deadline(unsigned n,unsigned,uint64_t *t);
static void gateNap();
#ifdef CLOCK
static void napUntil(uint64_t);
#endif
// The recursive gate, with the same one-millisecond open windows.
class IOWorkLoop {
 thread_t owner=nullptr;unsigned depth=0;
public:
 unsigned naps=0,visits=0;
 bool inGate() const {return owner==current_thread();}
 void closeGate(){if(!inGate())while(owner)gateNap();owner=current_thread();depth++;}
 void openGate(){assert(inGate());if(!--depth)owner=nullptr;}
protected:
 int sleepGate(void *event,AbsoluteTime until,UInt32 how){
  assert(inGate() && event && how==THREAD_UNINT);
  const unsigned n=depth;owner=nullptr;depth=0;naps++;
#ifdef CLOCK
  do napUntil(until);while(owner);
#else
  (void)until;do gateNap();while(owner);
#endif
  owner=current_thread();depth=n;return 0;
 }
};
#ifdef JOINED
static bool IOLockTryLock(IOLock *p){return p->try_lock();}
static void IOLockUnlock(IOLock *p){p->unlock();}
#else
static bool IOLockTryLock(IOLock *p){if(!p->try_lock())return false;lockOwner=me();return true;}
static void IOLockUnlock(IOLock *p){lockOwner=nullptr;p->unlock();}
#endif
static std::atomic<bool> inDcs;
static uint64_t us;
static unsigned fps,deny,stall,wc=0x744;
static bool hangBusy=false,noBusy=false,stuck=false,frozenTe=false,simulateLog=false;
static unsigned baseFrame,activeAddress,activeWidth,activePitch;
static bool ignoreTbi,midLine,ignoreHint;
static unsigned inject,corrupt,abortOnce,abortAfterStore,statusReads,statusValue;
static uint64_t flipMask;
static uint64_t mockRead(uintptr_t a,uint64_t v) {
 if(a==corrupt){corrupt=0;return v^flipMask;}
 if(a==C+0x7f4 && statusReads){--statusReads;return statusValue;}
 return v;
}
static unsigned timestampRate;
static std::map<uint64_t,uint64_t> r;
static std::vector<unsigned> writes;
static constexpr unsigned AutoPort=M+Intf+0x2b4,TePort=M+Intf+0x288,GoPort=M+Ctl+0x1c,
 FlushPort=M+Ctl+0x18,PP=M+0x14,Ack=M+0x18,Pcc=0xae56700,DsppPort=M+Ctl+0x13c,DsppBit=1u<<29;
static struct {bool on;unsigned add[3],word[9];} shownColour; // what the panel gets, taken over with a frame like the address
static bool xfer,lostPP,oldPP,missPulse,stickyStart;
static unsigned until;
static bool (*fifo)(uintptr_t,unsigned);
static bool (*seen)(unsigned base);          // whether TE comes with this refresh of the 120 Hz base
static unsigned lastBase,teCount,teBase;
static unsigned teEdges(uint64_t t) {
 const unsigned now=unsigned(t*fps/1000000);
 if(now<lastBase)lastBase=teCount=teBase=0;
 while(lastBase<now)if(++lastBase,!seen || seen(lastBase)){teCount++;teBase=lastBase;}
 return teCount;
}
static void (*moment)();
static unsigned pllReads;
static unsigned largeSize,largeRow;         // a picture larger than the panel may be on screen as well (scale.cpp)
static void setTime(uint64_t t){
 unsigned prev=seen?teEdges(us):(us*fps)/1000000;
 us=t;
 unsigned frame=seen?teEdges(us):(us*fps)/1000000;
 if(seen && timestampRate) {
  r[M+Intf+0x214]=unsigned(0xfffa0000ull+uint64_t(teBase)*19200000/fps);
 } else
 if(timestampRate)r[M+Intf+0x214]=unsigned(0xfffa0000ull+us*timestampRate/1000000*19200000/timestampRate);
 bool cape=r[M-4096]==Cape, automatic=r[AutoPort]>>31;
 r[M+Intf+0x298]=frozenTe?0:frame<<16;
 if(!cape || !us)r[M+Intf+0xac]=baseFrame+frame;else if(automatic)r[M+Intf+0xac]+=frame-prev;
 if(xfer && us>=until) {
    xfer=false;
    if(!lostPP)r[PP]|=0x100;
 }
 if(!stuck && frame!=prev && r[FlushPort] && (!cape || r[GoPort])) {
    if(cape){
        assert(!automatic && !xfer && (r[TePort]&0x100000) && !(r[PP]&0x100));
        if(!stickyStart)r[GoPort]=0;
        ++r[M+Intf+0xac];xfer=true;until=us+(missPulse?0:5000);
        if(missPulse){xfer=false;if(!lostPP)r[PP]|=0x100;}
    }
    activeAddress=r[P+0x14];activePitch=r[P+0x24];activeWidth=r[P];
    if(activeAddress==Gop || activeAddress==Alias)
       assert(activeWidth==Full && activePitch==4320);
    else assert(((activeWidth==SizeOf && activePitch==FrameRow) || (largeSize && activeWidth==largeSize && activePitch==largeRow)) && r[C]==(ignoreHint?0x27:Enable));
    if(r[FlushPort]&DsppBit) {
        assert(r[DsppPort]==0x10);r[DsppPort]=0;
        shownColour.on=r[Pcc]&1;
        for(unsigned i=0;i<9;i++)shownColour.word[i]=unsigned(r[Pcc+0x10+4*i]);
        for(unsigned i=0;i<3;i++)shownColour.add[i]=unsigned(r[Pcc+4+4*i]);
    }
    r[FlushPort]=0;
 }
 if(cape && automatic && frame!=prev)r[PP]|=0x100;
 r[D+8]=(hangBusy || xfer || ((!cape || automatic) && !noBusy && (us*fps)%1000000<690000))?4:0;
 r[M+Intf+0x2b0]=(r[D+8] || midLine)?1000:2412;
 if(moment)moment();
}
#ifdef JOINED
static void IOSleep(unsigned n){simSleep(n);if(simNow()>us)setTime(simNow());}
#else
static void IOSleep(unsigned n){setTime(us+1000*n);}
#endif
static void IODelay(unsigned n){setTime(us+n);}
static uint64_t mach_absolute_time(){return us;}
static void absolutetime_to_nanoseconds(uint64_t n,uint64_t *out){*out=n*1000;}
extern "C" {
int pong_touch_ld32(uintptr_t a,unsigned *v){
 assert(!quietNow());
 if(a==deny)return 1;
 if(a==abortOnce){abortOnce=0;return 1;}
 assert(a<0x150c8000 && a!=S+0x1120 && a!=S+0x1920);
 if(a>=0xaf00000 && a<0xaf08000){assert(a==0xaf00010 || a==0xaf00014);pllReads++;} // the display PLL: two words, no others
 *v=unsigned(mockRead(a,r[a]));return 0;
}
int pong_touch_ld64(uintptr_t a,uint64_t *v){assert(a==C+0x20);
 if(a==abortOnce){abortOnce=0;return 1;}
 *v=mockRead(a,r[a]);return 0;}
int pong_touch_st32(uintptr_t a,unsigned v){
 if(fifo && a>=D && a<D+0x1000)return fifo(a,v)?0:1;
 assert(!quietNow());
 assert((a>=P && a<P+0x1000 && pipeWord(a-P)) || (a>=C && a<C+4096 && bankWord(a-C)) ||
        (a==FlushPort && (v==1 || v==(1|DsppBit))) || (a==DsppPort && v==0x10) ||
        (a==Pcc && v<2) || (a>=Pcc+0x10 && a<Pcc+0x34 && !(v>>18)) || (a>Pcc && a<Pcc+0x10 && !(v>>16)) || (a==Ack && v==0x100) || (a==GoPort && v==1) ||
        (a==AutoPort && (v==0x80000001 || v==1)) || (a==TePort && (v==0x180042 || v==0x80042)));
 if(a<C)assert(!inDcs);
 writes.push_back(unsigned(a));if(a==stall){stall=0;return 1;}
 if(a==Ack) {if(!oldPP)r[PP]&=~v;return 0;}
 if(r[M-4096]==Cape){
   if(a==GoPort)assert((r[FlushPort]&~uint64_t(DsppBit))==1 && !xfer && r[AutoPort]==1 && r[TePort]==0x180042 && !(r[PP]&0x100));
   if(a==AutoPort && v==1)assert(r[TePort]==0x80042);
   if(a==AutoPort && v!=1)assert(activeAddress==Gop && !xfer && !r[GoPort] && !r[FlushPort]);
   if((a>=P && a<P+4096) || (a>=Pcc && a<Pcc+0x90) || a==DsppPort)assert(r[AutoPort]==1 && !xfer && !r[GoPort]);
 }
 if(a==C && !(v&1))assert(activeAddress==Gop);
 if((a>=P && a<P+4096) || (a>=Pcc && a<Pcc+0x90) || a==DsppPort)assert(!r[M+Ctl+0x18]);
 if(a==C && ignoreHint)v&=~0x1000u;
 if(a==inject){inject=0;corrupt=unsigned(a);}
 if(a==abortAfterStore){abortAfterStore=0;abortOnce=unsigned(a);}
 if(a==P+0xa04)v&=~(1u<<31);
 r[a]=a==C+0x10 && ignoreTbi?v|0x60:v;return 0;
}
int pong_touch_st64(uintptr_t a,uint64_t v){assert(a==C+0x20);writes.push_back(a);
 if(a==stall){stall=0;return 1;}
 if(a==inject){inject=0;corrupt=unsigned(a);}
 if(a==abortAfterStore){abortAfterStore=0;abortOnce=unsigned(a);}
 r[a]=v;return 0;}
extern "C++" {static unsigned touchNow();static unsigned gpuNow();static bool vsyncNow();}
unsigned pong_touch_state(){return touchNow();}
unsigned pong_gpu_state(){return gpuNow();}

}
struct OSObject{int refs=1;void retain(){refs++;}void release(){assert(--refs>=0);}};
enum {kIODirectionNone=0,kIODirectionIn=1};
static unsigned badOffset,otherAttr,wireRC,unwireRC,prepRC,vaMismatch,paUnmanaged,pins,unpins,lookups;
static bool lazy=true,failMap=false,brokenSegment=false,misalign=false,fragmented=false;
static uint64_t gap(unsigned off){return fragmented?uint64_t(off/16384)*16384:0;}
struct IOMemoryMap:OSObject{
 unsigned locked=0;
 unsigned wireRange(unsigned op,unsigned off,unsigned size){
   assert(off==0 && !(size&16383) && size<=length && size>0);
   if(op==kIODirectionIn) {
      assert(!locked && r[C]&1);
      if(wireRC)return wireRC;
      ++pins;locked=size;
   } else {
      assert(!op && locked==size && r[C]==0xe0 && activeAddress==Gop);
      if(unwireRC)return unwireRC;
      ++unpins;locked=0;
   }
   return 0;
 }
 uint64_t addr=Gop,length=4320*2412;
 uintptr_t getVirtualAddress(){return addr;}
 uint64_t getPhysicalAddress(){return addr;}
 uint64_t getLength(){return length;}
};
static IOMemoryMap boot;
using IOByteCount=uint64_t;using IOOptionBits=unsigned;
enum{kIOMapAnywhere,kIOMapInhibitCache,kIODirectionInOut,kIOMemoryPhysicallyContiguous,kIOMemoryMapperNone,
 kIOReturnSuccess=0,kIOReturnUnsupported=0x2c7,kIOReturnNoMemory=0x2bd,kIOMapReadOnly,kIOMapDefaultCache,kernel_task};
struct IOMemoryDescriptor:OSObject{
 IOMemoryMap view;
 unsigned wired=0;uint64_t pa=0x808000000;
 static IOMemoryDescriptor *withPhysicalAddress(uint64_t a,unsigned n,unsigned){
  static IOMemoryDescriptor pool[2048];static unsigned i=0;assert(i<2048);
  auto s=&pool[i++];s->view.addr=a;s->view.length=n;return s;
 }
 IOMemoryMap *map(unsigned opt){
   if(wired) {
      assert(opt==(kIOMapAnywhere|kIOMapReadOnly|kIOMapDefaultCache));
      if(failMap)return nullptr;
      view.addr=(uintptr_t(this)<<24) + (misalign?4096:0);
   }
   view.retain();return &view;
 }
 int prepare(){if(prepRC)return prepRC;wired++;return 0;}
 void complete(){assert(!view.locked && view.refs==1 && wired--);}
 uint64_t getLength(){return view.length;}
 uint64_t getPhysicalSegment(unsigned at,IOByteCount *n,unsigned){*n=brokenSegment && at?0:at || (fragmented && wired)?16384:Bytes;return pa+at+gap(at);}
};
static constexpr unsigned Surfaces=Slots+2; // more than fit
static IOMemoryDescriptor mem[Surfaces];
static IOMemoryDescriptor &mapping(uint64_t va){
 for(auto &s:mem)if(s.wired && va>=s.view.addr && va<s.view.addr+s.view.length)return s;
 assert(false);
}
extern "C" unsigned pong_metal_page(uint64_t va,unsigned kernel){
 assert(kernel==1);
 auto &s=mapping(va);unsigned off=unsigned(va-s.view.addr);
 if(!s.view.locked && lazy)return 0;
 if(s.view.locked)assert(off<s.view.locked);
 return off==badOffset?otherAttr:wc;
}
extern "C" uint64_t kvtophys(uintptr_t va){
 ++lookups;
 auto &s=mapping(va);unsigned off=unsigned(va-s.view.addr);
 assert(s.view.locked>off);
 return s.pa+off+gap(off)+(off==vaMismatch?4096:0);
}
alignas(16384) static uint64_t arena[Bytes/8];
struct IOBufferMemoryDescriptor:IOMemoryDescriptor{
 static IOBufferMemoryDescriptor *inTaskWithOptions(unsigned,unsigned,unsigned,unsigned){
  static IOBufferMemoryDescriptor b;b.pa=0x900000000;return &b;
 }
 void *getBytesNoCopy(){return arena;}
};
static bool pmap_valid_address(uint64_t pa){return pa<MaxPa && pa!=0x808000000ull+paUnmanaged;}
static uint32_t pixels[Rows][FrameRow/4];
static IOMemoryDescriptor *staged;
static void *pongStage(IOMemoryDescriptor *d,IOMemoryMap *v){
 assert(v==&d->view);
 staged=d;
 return pixels;
}
static struct {unsigned fills,same,shrunk,blits,w,h,row;uint64_t bytes;} drawn; // which way the CPU made a picture
static void native_legacy_fill_pixels(void*,uint64_t,unsigned,unsigned,unsigned,unsigned){drawn.fills++;}
static int native_legacy_blit_scaled(void *,uint64_t to,uint64_t row,uint32_t w,uint32_t h,const void *,uint64_t bytes,uint64_t from,
 const uint32_t src[4],const uint32_t dst[4],int half,const uint8_t *,uint32_t){
 assert(to>=row*2412 && row==4320 && w==1080 && h==2412 && !half && !src[0] && !src[1] && !dst[0] && !dst[1] && dst[2]==w && dst[3]==h);
 assert(from*src[3]<=bytes && from>=src[2]*4);
 drawn.blits++;drawn.w=src[2];drawn.h=src[3];drawn.row=unsigned(from);drawn.bytes=bytes;return 1;
}
namespace PongMode{
template<bool> void copyRows(void*,unsigned,void*,unsigned,void*){drawn.same++;}
static void shrink(uint32_t *,const uint8_t *,uint64_t row,unsigned w,unsigned h){drawn.shrunk++;drawn.w=w;drawn.h=h;drawn.row=unsigned(row);}
}
namespace PongSnap{
static unsigned state;
static int currentWS(){return 59;}
struct Result{int rc;const char *why;};
constexpr size_t PackedBytes=10665984;
static bool packed;
static struct {unsigned bytes,pixels,pitch,flags;} layout;
static struct {uint32_t pixels[PackedBytes/4];} pkt,*packet=&pkt;
static bool claim(){return state==2;}
struct Presented {
 int pid=59;
 void finish(int tag,uint64_t stride,uint32_t *dst,bool ok){
    assert(tag==59 && ok && stride==4320 && dst==packet->pixels && state==2);
    state=3;
 }
};
}
struct PE_Video{unsigned v_baseAddr=Gop,v_width=1080,v_height=2412,v_depth=32,v_rotate=0,v_rowBytes=4320;};
static int PE_current_console(PE_Video*){return 0;}
#ifndef CLOCK
namespace PongVsync{
struct Counter{unsigned n;
 unsigned get()const{return __atomic_load_n(&n,__ATOMIC_RELAXED);}
 void set(unsigned v){__atomic_store_n(&n,v,__ATOMIC_RELAXED);}
 unsigned add(unsigned v=1){return __atomic_add_fetch(&n,v,__ATOMIC_RELAXED);}};
static bool enabled(){return vsyncNow();}
static unsigned phaseUs=300;
static struct {Counter locked,unlocked,periodUs,ageUs,hz;} pace;
static struct {Counter running;} counts;
static bool request(unsigned n){return n>=10;}
}
static void pongPoint(unsigned,uint64_t=0,uint64_t=0,uint64_t=0,uint64_t=0){}
#endif
#define OSSafeReleaseNULL(x) do {if(x)(x)->release();(x)=nullptr;}while(0)
#define IOLog(...) do {if(simulateLog)printf(__VA_ARGS__);}while(0)
#ifdef CLOCK
struct OriginalLegacySwapRequest {uint8_t raw[0x800];};
#include "PongVsync.h"
#endif
static unsigned bootAuto;   // boot argument pong-dpu-auto
static bool panelDark;
#ifdef JOINED
extern "C" bool pong_panel_dark();
#else
extern "C" bool pong_panel_dark(){return panelDark;}
#endif
static unsigned touchState=208,gpuState=5;
static bool vsyncOn=true;
static void (*midTick)();
static unsigned touchNow(){if(midTick){auto f=midTick;midTick=nullptr;f();}return touchState;}
static unsigned gpuNow(){return gpuState;}
static bool vsyncNow(){return vsyncOn;}
static bool PE_parse_boot_argn(const char *n,unsigned *v,unsigned z){
 assert(!strcmp(n,"pong-dpu-auto") && z==4);
 if(bootAuto==2)return false;
 *v=bootAuto;return true;
}
static void clock_interval_to_deadline(unsigned n,unsigned,uint64_t *t){*t=us+1000*n;}
static void gateNap(){IOSleep(1);}
static void nanoseconds_to_absolutetime(uint64_t ns,uint64_t *t){*t=ns/1000;}
static uint64_t mockCounter(){return 0xfffa0000ull+us*192/10;} // the counter that the TE latch copies
// The worker's scheduler calls. ltpo.cpp gives them a thread, elsewhere nobody starts one.
using event_t=void *;using wait_result_t=int;using kern_return_t=int;
enum{KERN_SUCCESS=0,THREAD_AWAKENED=0};
#define THREAD_CONTINUE_NULL nullptr
static int (*startThread)(void (*)(void *,wait_result_t));
static void (*blockThread)();static void (*wakeThread)();static uint64_t waitUntil;
static int kernel_thread_start(void (*f)(void *,wait_result_t),void *,thread_t *t){*t=nullptr;return startThread?startThread(f):1;}
static void thread_deallocate(thread_t){}
static void thread_wakeup(event_t){if(wakeThread)wakeThread();}
static int assert_wait_timeout(event_t,int,unsigned ms,int){waitUntil=us+1000*ms;return 0;}
static int clear_wait(thread_t,int){return 0;}
static int thread_block(void *){blockThread();return 0;}
#include "host.inc"
static void reset(bool cmd=true,unsigned rate=60) {
 for(auto &s:mem){s=IOMemoryDescriptor{};s.view.length=LengthOf;}
 lazy=true;failMap=brokenSegment=misalign=fragmented=false;
 wireRC=unwireRC=prepRC=otherAttr=pins=unpins=lookups=0;
 badOffset=vaMismatch=paUnmanaged=~0u;
 xfer=lostPP=oldPP=missPulse=stickyStart=false;
 linkUnsafe=dcsFailed=false;
 device={};stats={};fenceOK=false;r.clear();writes.clear();fps=rate;
 largeSize=largeRow=0;drawn={};
 timestampRate=0;baseFrame=0;activeAddress=Gop;activeWidth=Full;activePitch=4320;
 midLine=ignoreTbi=frozenTe=ignoreHint=false;
 abortOnce=abortAfterStore=corrupt=inject=statusReads=statusValue=0;flipMask=1;
 panelDark=false;touchState=208;gpuState=5;vsyncOn=true;
 stall=deny=0;wc=0x744;stuck=hangBusy=noBusy=false;PongSnap::state=0;
 r[0x137004]=1;r[0xaf09000]=0x80000000;
 for(unsigned x:{0xa4,0xc,0x28,4,0x24})r[0xaf08000+x]=1;
 r[0xaf080f0]=0x105;r[0xaf00010]=0x4e;r[0xaf00014]=0x2000;mdpHz=~0u;pllReads=0; // 500 MHz: 19.2 * 78.125 / 3
 r[M-0x1000]=0x80010000;r[D+4]=cmd?5:3;
 r[M+Ctl+0x14]=cmd?0xf0020000:0xf0000000;r[M+Ctl+0xfc]=0x10000;r[M+Ctl+0xf4]=2;
 r[M+Intf+0x288]=0x180044;r[M+Intf+0x284]=1;r[M+Intf+0x2b4]=cmd?0x80000001:0;
 r[M+Intf+0xa8]=3;r[M+Intf]=!cmd;
 r[P]=r[P+0xc]=Full;r[P+0x14]=Gop;r[P+0x24]=4320;r[P+0x30]=Bgrx;r[P+0x34]=Unpack;
 r[P+0xa00]=0x3001;r[P+0xa04]=0x4000;
 r[S]=0x210406;r[S+0x20]=0x4c017e71;r[S+0x24]=0x6000004b;r[S+0x28]=0x5111;
 r[S+0x800]=0x80000000;r[S+0xc00]=73;r[S+0x9c0]=0x800000e0;r[S+0xdc0]=74;
 r[S+0x80c]=0x84022800;r[S+0xc0c]=3;r[S+0x100c]=0x10000;r[S+0x180c]=1;r[C]=0xe0;
 r[M+Ctl]=0x1000000;shownColour={}; // mixer 0 has a picture, the others none
 setTime(0);
}
#include "survey.inc"
static void step(unsigned n){
 assert(!pong_dpu_request(n));
 device.tick(&boot,true);
 if(n==1){assert(writes.empty());setTime(SampleUs);device.tick(&boot,true);assert(writes.empty());}
}
static void through(unsigned end){
 for(unsigned n=1;n<=end;n++){step(n);assert(stats.ready.get()==n);}
}

static bool show(unsigned i,bool fence=true){
 auto &d=mem[i];d.pa=0x808000000+i*0x2000000ull;d.view.length=LengthOf;
 return device.present(&boot,&d,&d,FrameRow,d.view.length,Bgra,59,fence);
}
static void back() {
 assert(activeAddress==Gop && !stats.eligible.get());
 if(r[M-4096]==Cape)assert(r[AutoPort]==0x80000001 && r[TePort]==0x180042 && !xfer && !linkUnsafe);
 assert(!device.bankDirty && !device.pipeDirty && !device.failed && !device.shown);
 assert(r[C]==0xe0 && r[C+0x20]==0 && r[P]==Full && r[P+0x14]==Gop &&
        r[P+0x24]==4320 && r[P+0xa04]==0x4000);
 for(auto &s:mem)assert(!s.wired && s.refs==1 && s.view.refs==1 && !s.view.locked);
 assert(pins==unpins);
}
static void capeTests() {
 char msg[2048];
 handoff();simulateLog=true;
 assert(!pong_dpu_request(1));device.tick(&boot,true);
 assert(!stats.ready.get() && !stats.eligible.get() && pong_dpu_request(2)==EBUSY);
 setTime(originalUs);r[M+Intf+0xac]=baseFrame+delta;device.tick(&boot,true);
 assert(stats.eligible.get() && stats.ready.get()==1 && !stats.error.get());
 assert(stats.hz.get()==measured && !stats.teHz.get() && stats.delta.get()==232 && writes.empty());
 int n=pong_dpu_format(msg,sizeof(msg));
 assert(n>0 && n<2048 && strstr(msg,"eligible=1") && strstr(msg,"intf=115095"));
 printf("SIMULATED %s\n",msg);simulateLog=false;step(0);assert(writes.empty());
 puts("PASS saved 20:43 words, reconstructed 232 events, read-only eligible, cancel");
 for(unsigned hz:{60,90,115,120}) {
   handoff();timestampRate=hz;r[M+Intf+0x210]=1;setTime(0);through(1);
   assert(writes.empty() && stats.tsEdges.get()==4 && stats.tsTicks.get());
   assert(stats.tsHz.get()>=hz*1000-2 && stats.tsHz.get()<=hz*1000+2 && stats.hz.get()==115000);
 }
 handoff();r[M+Intf+0x210]=1;through(1);
 assert(!stats.tsHz.get() && !stats.tsEdges.get() && writes.empty());
 handoff();timestampRate=500;r[M+Intf+0x210]=1;through(1);
 assert(!stats.tsHz.get() && writes.empty());
 puts("PASS read-only vsync timestamp 60/90/115/120 Hz independent of INTF 115 Hz, QTMR wrap, disabled, static and invalid");
 handoff();simulateLog=true;through(1);simulateLog=false;
 assert(!stats.teHz.get() && stats.hz.get()==115000 && stats.eligible.get());
 assert(writes.empty() && stats.frame.get()==baseFrame+46);
 setTime(SampleUs+90000);device.tick(&boot,true);assert(stats.ready.get()==1);
 ignoreTbi=true;r[C+0x10]=0x60;
 step(2);step(3);step(4);
 assert(stats.txn.get()==3 && stats.ready.get()==4 && activeAddress==Gop);
 native_display::ScanReturn ca;
 for(unsigned i=0;i<160;i++) {
   const unsigned k=i%2;
   assert(device.owns(ca.lastShown()));
   assert(!device.owns(&mem[k]) || i==0);
   unsigned at=writes.size();
   assert(show(k));assert(activeAddress==address(k));
   assert(stats.show.get()==k+1 && stats.frame.get()==r[M+Intf+0xac]);
   if(i>1)assert(writes.size()==at+4 && writes[at]==Ack && writes[at+1]==P+0x14 && writes[at+2]==FlushPort && writes[at+3]==GoPort);
   ca.taken(i+1,&mem[k]);
   assert(ca.retired(i+1)==(i?&mem[k^1]:nullptr));
   assert(!ca.back(&mem[k]));
 }
 assert(stats.flips.get()==160 && stats.txn.get()==163 && stats.hits.get()==158);
 step(0);back();assert(r[C+0x10]==0x60 && stats.restore.get()==1);
 puts("PASS fast 400 ms eligible, TE frozen at zero, TBI readback, GOP then alias, 160 alternating shadow commits, previous-page return, address only after setup, off");
 for(auto [a,val]:std::map<unsigned,unsigned>{{M-4096,0x80060000},{M+Ctl+0xf4,4},{M+Ctl+0xec,1},
   {M+Ctl+0x18,1},{M+Ctl+0x14,0xf0000000},{M+Intf+0x284,0},{M+Intf+0x288,0x80042},
   {M+Intf+0x2b4,0x80000002},{M+Intf,1},{D+4,5},{D+0x5c,Full},{D+0x2a8,0},{S+0x100c,0x1f100},
   {C,0xe1},{C+0x58,0x402},{M+0x14,1u<<26},{P+0xb4,1},{P+0x170,1}}){
    handoff();r[a]=val;step(1);
    assert(!stats.ready.get() && !stats.eligible.get() && stats.blocked.get() && writes.empty());
 }
 for(unsigned f:{0,60,90,106,128,180}) {
   handoff();fps=f;step(1);assert(stats.error.get()==Rate && writes.empty());
 }
 handoff();fps=120;through(1);assert(stats.hz.get()==120000);
 handoff();assert(!pong_dpu_request(1));device.tick(&boot,true);
 setTime(SampleUs);r[M+Intf+0x298]=48u<<16;r[M+Intf+0xac]=baseFrame;
 device.tick(&boot,true);assert(stats.error.get()==Rate && stats.teHz.get()==120000 && writes.empty());
 handoff();through(1);setTime(us+90000);r[M+Intf+0xac]=stats.frame.get();
 device.tick(&boot,true);assert(stats.error.get()==Stalled && writes.empty());
 handoff();through(1);r[M+Intf+0x280]=12;step(2);assert(stats.error.get()==Changed && writes.empty());
 handoff();through(1);hangBusy=true;step(2);assert(stats.error.get()==Latch && writes.empty());
 handoff();through(1);midLine=true;step(2);assert(stats.error.get()==Latch && writes.empty());
 handoff();through(1);noBusy=true;step(2);assert(stats.error.get()==Latch && writes.empty());
 handoff();through(4);assert(show(0));
 {unsigned k=stats.kicks.get(),at=writes.size();
  assert(show(0) && show(0));
  assert(stats.repeats.get()==2 && stats.kicks.get()==k+2 && stats.flips.get()==3 && stats.show.get()==1);
  assert(writes.size()==at+8 && writes[at+1]==P+0x14 && writes[at+3]==GoPort && activeAddress==address(0));
  assert(device.owns(&mem[0]) && !stats.blocked.get() && show(1) && show(0));step(0);back();}
 for(bool cmd:{true,false}) {
  reset(cmd);through(4);assert(show(0));assert(show(0));
  assert(!stats.blocked.get() && stats.repeats.get()==1);step(0);back();
 }
 handoff();through(4);assert(show(0));assert(!device.present(&boot,&mem[1],&mem[1],FrameRow+(ZOOM==1?64:-64),mem[1].view.length,Bgra,59,true));back();
 handoff();through(4);assert(show(0));stuck=true;assert(!show(1));
 assert(device.quarantine() && stats.armed.get()==2 && stats.show.get()==1 && stats.flips.get()==1);
 assert(activeAddress==Window && r[P+0x14]==address(1) && r[C]==Enable && r[M+Ctl+0x18]);
 assert(mem[0].wired && mem[1].wired);
 for(auto &d:mem){d.refs=1;d.wired=0;}
 puts("PASS Cape bad path, layout, DSC, route, rate, TE-only progress, idle-only, busy-only, mid-line, stale mux, front shown again, different stride and stuck flush quarantine");
}
#include "faults.inc"
#include "wire.inc"
#include "manual.inc"
#ifdef stage_TEST
int main() {
 setbuf(stdout,nullptr);
 // The fault cases check each transfer to its end. climb.cpp and the
 // simulation run with early flips, as the kernel does.
 assert(!pong_dpu_request(8));manualTests();
 wireTests();
 faults();
 capeTests();
 assert(passed(65535,0) && !passed(0,65535) && !passed(17,17));
 assert(!allowedSurface(4320/ZOOM-4,1,1) && !allowedSurface(4320/ZOOM,SlotBytes,SlotBytes));
 assert(!validRun(MaxPa-Page,8192) && !validRun(0x80000001,4096));
 Tables t{arena,0x900000000};t.init();
 unsigned pages=0;
 for(uint64_t a=0;a<(1ull<<32);a+=Page) {
  uint64_t e=t.base[a>>30];
  if(e) {
   assert((e&3)==3);
   e=arena[((e&~4095ull)-t.phys)/8+((a>>21)&511)];
   if((e&3)==3)e=arena[((e&~4095ull)-t.phys)/8+((a>>12)&511)];
  }
  bool g=a>=Gop && a<Gop+0x2b00000,alias=a>=Alias && a<Alias+6*Block;
  assert(!!e==(g||alias));
  if(e) {
   uint64_t dest=(e&~(Leaf|3))|((e&3)==3?0:a&(Block-1));
   assert((e&Leaf)==Leaf && dest==(alias?a-Alias+Gop:a));pages++;
  }
 }
 assert(pages==55*256);puts("PASS exhaustive 32-bit walk, RO GOP, alias, no exterior mappings, geometry and wrap");
 for(bool cmd:{true,false})for(unsigned hz:{60,120}) {
  reset(cmd,hz);assert(pong_dpu_request(4)==EBUSY);
  through(4);assert(stats.hz.get()==hz*1000);
  assert(show(0));assert(show(1));assert(show(0));assert(stats.hits.get()==1);
  assert(r[P]==SizeOf && r[P+0xa04]==ScalerOf && r[P+0x14]==Window && r[P+0x24]==FrameRow);
  assert(t.slot(0)[0]==(mem[0].pa|ScanPte));
  for(unsigned i=0;i<4;i++)assert(t.slot(0)[SpanOf/4096+i]==(t.pa(Scratch+i)|Pte));
  assert(!show(1,false));back();
 }
 puts("PASS command and video, 60/120 counter models, latch, reuse, fences and rollback");
 for(auto [a,val]:std::map<unsigned,unsigned>{{0x137004,0},{P+0xa00,0x3004},{P+0x34,0},
  {S+0x80c,0x84022801},{S+0xc0c,72},{C,1},{M+Ctl+0xfc,1},{M+Intf+0x2b4,0},{S+0x180c,0},{D+4,3}}) {
  reset();r[a]=val;step(1);assert(!stats.ready.get() && stats.blocked.get() && writes.empty());
 }
 reset();r[S+0x810]=0x800005a3;r[S+0xc10]=3;step(1);assert(stats.error.get()==Stream && writes.empty());
 reset(true,0);step(1);assert(stats.error.get()==Rate && writes.empty());
 reset();deny=P+0x14;step(1);assert(stats.error.get()==Access && writes.empty());
 reset();through(1);noBusy=true;step(2);assert(stats.blocked.get() && !stats.ready.get());
 reset();through(2);stall=C+0x30;step(3);assert(stats.blocked.get());back();
 handoff();ignoreHint=true;through(4);assert(show(0));PongSnap::state=2;
 // Devscreen can now snapshot a latched slot instead of rolling back on a pending shot.
 assert(show(1));assert(activeAddress==address(1) && stats.cbEnable.get()==0x27);
 for(unsigned y=0;y<Rows;y++)for(unsigned x=0;x<FrameRow/4;x++)pixels[y][x]=y*(FrameRow/4)+x;
 PongSnap::Presented data;
 data.pid=58;assert(device.snapshot(data).rc==ECANCELED && PongSnap::state==2);
 data.pid=59;
 auto start=writes.size();
 device.snapshot(data);
 assert(PongSnap::state==3 && staged==&mem[1] && writes.size()==start);
 for(unsigned y=0;y<Rows;y++)for(unsigned x=0;x<Wide;x++)
     assert(PongSnap::packet->pixels[Wide*y+x]==pixels[y][x]);
 assert(show(0));step(0);back();
 puts("PASS simultaneous CB3 0x27 readback, pending shot, second flip, visible pixels only, session refusal, rollback");

 reset();through(4);wc=0x7ff;assert(!show(2));back();
 reset();through(4);for(unsigned i=0;i<Slots;i++)assert(show(i));assert(!show(Slots));back();
 reset();through(4);assert(show(0));touchState=207;device.tick(&boot,true);back();
 reset();through(4);assert(show(0));gpuState=4;device.tick(&boot,true);back();
 reset();through(4);assert(show(0));r[C+0x58]=2;device.tick(&boot,true);back();
 reset();through(4);assert(show(0));step(0);back();
 writes.clear();setTime(0);through(4);assert(show(0));step(0);back();
 reset();r[M+Ctl+0x1000+0xfc]=1;step(1);assert(stats.other.get()==2 && writes.empty());
 reset();through(4);assert(show(0));mem[1].pa=mem[0].pa;
 assert(!device.present(&boot,&mem[1],&mem[1],FrameRow,mem[1].view.length,Bgra,59,true));
 assert(stats.wireStep.get()==6);back();
 reset();through(4);assert(show(0));stall=P+0x14;assert(!show(1));back();
 reset();through(4);stall=P+0x24;assert(!show(0));back();
 reset();through(4);assert(show(0));r[M+0x14]=1<<26;device.tick(&boot,true);back();
 reset();through(4);assert(show(0));step(0);back();
 char msg[2048];int n=pong_dpu_format(msg,sizeof(msg));
 assert(n>0 && n<2048);printf("SIMULATED %s\n",msg);
 puts("PASS explicit off/rearm, other CTL, duplicate backing, partial flip, underrun");
 reset();through(4);assert(show(0));stuck=true;assert(!show(1));
 assert(device.failed && mem[0].wired && mem[1].wired && stats.restore.get()==2 && r[C]==Enable);
 assert(pong_dpu_request(1)==EBUSY);
 puts("PASS rejected routes, clock gates, formats, SEA, lost edge, no DSI transfer, failed store, snapshot, WB, capacity, USB loss, bank fault, quarantine");
 assert(!pong_dpu_request(9) && early());
 return 0;
}

#endif
