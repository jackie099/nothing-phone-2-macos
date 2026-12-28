// swaps.py builds swaps.cpp around these three parts.
#if PART==1
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>
#include "NativeScanReturn.h"
#define NATIVE_LEGACY_MACOS 1
struct OriginalLegacySwapRequest {unsigned gpu;unsigned char rest[2044];};
struct OSObject {void retain() const {}};
static uint64_t us=1000000;
static uint64_t mach_absolute_time() {return us;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) {*ns=t*1000;}
static bool ml_at_interrupt_context() {return false;}
static bool ml_get_interrupts_enabled() {return true;}
static void IOLog(const char *,...) {}
#include "PongVsync.h"
int pong_rest;unsigned kdebug_enable,pong_display_blit_us;
unsigned pong_display_now_ms() {return unsigned(us/1000);}
void pong_smp_line(const char *) {}
extern "C" void kernel_debug(uint32_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t) {}
extern "C" __attribute__((weak)) void native_adreno_disarm_display_watch() {}
static uint64_t native_legacy_swap_timeouts,native_legacy_e1_stats[16];
namespace PongDpu {static struct {
 unsigned stops,late;const native_display::ScanReturn *scan;
 bool live() {return true;}
 void stop(int) {++stops;late+=!scan->lastShown();}      // late: the flip has lost its front, a fault
} device;}
#elif PART==2
 bool primary=true,transferred=false,kicking=false,pongStopping=false,vsyncArmed=true;
 int bootMapping=0,pendingSlot=-1,stagedSlot=-1;
 unsigned stagedStride=0;
 bool phase1=false,latchCoarseWake=false,hasBackendLayout=false,traceGpuComplete=false,gpuRetired=false,fenceWatchArmed=false,timedKickDeferred=false;
 uint64_t vsyncPllAnchor=0,measuredPeriod=0,lastConfirmedLatchAbs=0,pendingSwapTime=0;
 const OriginalLegacySwapRequest *latchRequest=nullptr,*gpuRequest=nullptr;
 struct E1Snapshot {int n;} pendingE1={},stagedE1={};
 struct Phase1Write {Phase1Write() {}};
 void obsInc(unsigned) {}
 struct {void reset() {}} periodEst;
 struct {void cancelPendingWork() {}bool hasDeferredRetire() {return false;}} snapshotPin;
 native_display::ScanReturn scanReturn;
 struct Timer {bool set=false;void cancelTimeout() {set=false;}} fence,latch;
 Timer *fenceTimer=&fence,*latchTimer=&latch;
 void advanceStagedFence() {}
 Driver() {memset(validatedAt,0,sizeof validatedAt);memset(validatedAtMach,0,sizeof validatedAtMach);memset(traceRequestIds,0,sizeof traceRequestIds);memset(takenSwaps,0,sizeof takenSwaps);}

 // What matters of validateSwap(), kickOnce() and gpuWrote(): eight places, only the head, only from the list, only after its own fence.
 unsigned gpuDone=0,frames=0,torn=0;
 bool submit(OriginalLegacySwapRequest *r,unsigned gpu) {
  r->gpu=gpu;
  if(!isValidated(r) && validatedCount()>=8)return false;
  addValidated(r);queue.push_back(r);kickSwapQueue();return true;
 }
 void kickSwapQueue() {if(!kicking)kickOnce();}
 void kickOnce() {
  const auto *q=pendingSwapRequest();
  if(!q || transferred || !isValidated(q))return;
  OriginalLegacySwapRequest *r=queue.front();
  if(fenceFor!=q){fenceFor=q;fenceTarget=0;fenceSince=0;fenceCaptured=false;fenceSlow=false;}
  if(!fenceCaptured){fenceTarget=r->gpu;fenceCaptured=true;}
  if(int32_t(gpuDone-fenceTarget)<0){fenceSince=us;transferred=true;fence.set=true;return;}
  fenceFor=nullptr;
  if(gpuDone<r->gpu)++torn;
  const uint64_t seq=take(q);
  scanReturn.taken(seq,r);scanReturn.retired(seq);untake(q);
  removeValidated(q);drop(r);++frames;
 }
 void pass(uint64_t time) {
  for(const uint64_t end=us+time;us<end;) {
   us+=time<=1000000?200:100000;
   if(fence.set){fence.set=false;fenceTick();}
   if(!transferred)kickSwapQueue();     // the display clock
  }
 }
#elif PART==3
static int bad;
static void check(bool ok,const char *what) {if(!ok){printf("FAIL %s\n",what);bad=1;}}
struct Case {
 Driver d;Family &family=d;OriginalLegacySwapRequest r[9]={};
 Case() {memset(&PongVsync::counts,0,sizeof PongVsync::counts);d.scanReturn.reset();PongDpu::device={0,0,&d.scanReturn};}
 unsigned timeouts() {return PongVsync::counts.timeouts.get();}
 void gaveUp() {(void)family.Question();family.ClearUp();}      // swap_wait_gated after its 5 s, or interrupted
 bool shows() {                                                  // a new frame, as if nothing had happened
  const unsigned n=d.frames;
  const bool ok=d.submit(&r[8],d.gpuDone+1);
  ++d.gpuDone;d.pass(1000);
  return ok && d.frames==n+1 && d.queue.empty() && !d.validatedCount();
 }
};
int main() {
 {Case c;
  c.d.submit(&c.r[0],1);
  check(!c.family.Question(),"the question about timings is answered with no");
  check(c.d.validatedCount()==1 && c.d.fenceFor && c.d.fence.set && !c.timeouts() && !PongDpu::device.stops,"a question leaves the frame in flight alone");
  c.d.gpuDone=1;c.d.pass(1000);
  check(c.d.frames==1 && c.shows(),"the frame in flight is shown after the question");}
 {Case c;
  c.shows();c.d.submit(&c.r[0],9);c.d.submit(&c.r[1],9);c.d.pass(5000000);c.gaveUp();
  check(c.timeouts()==1 && PongDpu::device.stops==1,"5 s with a waiting frame are one time-out and end direct flips");
  check(!c.d.validatedCount() && c.d.queue.empty() && !c.d.transferred && !c.d.scanReturn.lastShown() && c.shows(),"after a time-out the next frame is shown");}
 {Case c;
  c.shows();c.d.submit(&c.r[0],9);c.d.submit(&c.r[1],9);c.d.pass(30000);c.family.ClearUp();
  check(!c.timeouts(),"a client woken three times is no time-out");
  check(PongDpu::device.stops==1 && !PongDpu::device.late,"direct flips end in order, before their front is forgotten");
  check(!c.d.validatedCount() && c.d.queue.empty() && c.shows(),"its dropped frames leave no trace");}
 {Case c;
  c.d.submit(&c.r[0],9);c.d.pass(10000);c.gaveUp();
  check(!c.timeouts(),"an interrupted wait is no time-out");
  c.gaveUp();
  check(!c.timeouts() && c.shows(),"nor is one with nothing in the queue");}
 {Case c;bool all=true;
  for(unsigned i=0;i<20;i++) {
   all=all && c.d.submit(&c.r[i%8],100+i);c.family.Abort(&c.r[i%8],nullptr,8);c.d.pass(400);
  }
  check(all && !c.d.validatedCount() && c.shows(),"20 frames of clients that left take none of the eight places");}
 {Case c;
  c.d.submit(&c.r[0],5);c.family.Abort(&c.r[0],nullptr,6);
  c.d.gpuDone=5;c.d.pass(400);
  c.d.submit(&c.r[0],9);c.d.pass(400);
  check(!c.d.frames && !c.d.torn,"a new frame at the address of a dropped one waits for its own fence");
  c.d.gpuDone=9;c.d.pass(400);check(c.d.frames==1,"and is shown after it");}
 {Case c;std::mt19937 rng(1);unsigned gpu=0,want=0,dropped=0;
  for(unsigned i=0;i<200000 && !bad;i++) {
   OriginalLegacySwapRequest *r=&c.r[rng()%8];
   bool queued=false;for(auto *q:c.d.queue)queued=queued || q==r;
   switch(rng()%8) {
   case 0: case 1: if(!queued)check(c.d.submit(r,++gpu),"random: a place for every frame");break;
   case 2: case 3: if(c.d.gpuDone<gpu)++c.d.gpuDone;break;
   case 4: if(queued){c.family.Abort(r,nullptr,8);++dropped;}break;
   case 5: check(!c.family.Question(),"random: question");break;
   case 6: if(!(rng()%50))c.family.ClearUp();break;
   case 7: if(!(rng()%50) && !c.d.queue.empty() && c.d.gpuDone<c.d.queue.front()->gpu){c.d.pass(5000000);c.gaveUp();++want;}break;
   }
   c.d.pass(rng()%2*200);
   check(c.d.validatedCount()==c.d.queue.size() && !c.d.torn && c.timeouts()==want,"random: list, fences and time-outs");
  }
  check(want>100 && dropped>1000 && c.d.frames>1000,"random: every case was met");}
 {Case c;char line[768];
  c.d.submit(&c.r[0],1);c.family.ClearUp();c.d.submit(&c.r[1],1);c.family.Abort(&c.r[1],nullptr,8);
  check(pong_vsync_format(line,sizeof line)>0 && strstr(line," timeouts=0 ") && strstr(line," cleared=1 aborted=1"),"kern.pong_vsync_stats tells the three apart");}
 if(!bad)puts("PASS a question changes nothing, only 5 s without a picture are a time-out, dropped frames leave no place or fence behind");
 return bad;
}
#endif
