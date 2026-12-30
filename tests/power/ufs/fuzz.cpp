// Host test of the batched reads and writes and of the queries about WriteBooster: the production gate, builder, splitting, polling, sysctl
// and disk code against a model of the controller, the CPU cache and the flash. Only MMIO, clock, locks and cache instructions are replaced.
//   fuzz gate            every edge of the partition gate
//   fuzz query           every form of a query request, and each fault at each place of a reading or a switch, in short
//   fuzz query I N       part I of N of the same faults with every state of the flags and more kinds of chip (ALL=1 ./run.sh)
//   fuzz rest            the switch that lets the link sleep, and each way its preparation can fail
//   fuzz run N SEED      N random requests with random faults, everything compared with a reference disk
//   fuzz turn            who gets the flash next (PongTurn.h) and which commands (PongSlots.h)
//   fuzz threads SECS    several clients at once (build with -fsanitize=thread)
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <strings.h>
#include <thread>
#include <vector>
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"FAIL %s:%d %s (request %llu)\n",__FILE__,__LINE__,#x,(unsigned long long)serial); abort(); } } while (0)
static std::atomic<uint64_t> serial;

// ---- the partition, written down a second time from the notes and not taken from PmosGate.h
static constexpr uint64_t DATA_FIRST=24983552, DATA_END=60864512, SDA14_FIRST=18692096, SDA14_END=60884987;

#define PONG_LAYOUT_IS_MINE   // a test on a computer: no phone, no flash
#include "PmosData.h"
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
static_assert(pmos::dataFirst==DATA_FIRST && pmos::dataEnd==DATA_END && pmos::first==SDA14_FIRST && pmos::end==SDA14_END);

// ---- kernel interfaces
using IOReturn=int;
enum { kIOReturnSuccess,kIOReturnNotReady,kIOReturnBadArgument,kIOReturnBusy,kIOReturnIOError,kIOReturnTimeout,kIOReturnError,
       kMicrosecondScale,kIODirectionIn,kIODirectionOut };
struct Thread;
static Thread *current_thread();
struct IOLock { std::mutex m; std::atomic<bool> held{false}; std::atomic<Thread *> by{nullptr}; };
static IOLock gate;
static void IOLockLock(IOLock *l) { l->m.lock(); l->held=true; l->by=current_thread(); }
static void IOLockUnlock(IOLock *l) { l->held=false; l->by=nullptr; l->m.unlock(); }
static IOLock *IOLockAlloc() { return new IOLock; }
static IOLock *IOLockGetMachLock(IOLock *l) { return l; }
// ---- sleeping on an event, with the thread that the sleepers lend their priority to
struct Thread { std::condition_variable_any wake; const void *event=nullptr; int refs=0; uint64_t until=0; };
using thread_t=Thread *;
enum { LCK_SLEEP_DEFAULT,LCK_WAKE_DEFAULT,THREAD_UNINT,THREAD_AWAKENED,THREAD_TIMED_OUT,THREAD_WAITING,THREAD_CONTINUE_NULL };
using event_t=const void *;
static thread_t current_thread() { static thread_local Thread self; return &self; }
static std::mutex bed; static std::vector<thread_t> sleepers; static std::map<const void *,thread_t> lent;
static void lck_mtx_sleep_with_inheritor(IOLock *l,int,const void *event,thread_t to,int,uint64_t) {
  std::unique_lock<std::mutex> b(bed);
  const thread_t me=current_thread();
  if (to==me || !to) { fprintf(stderr,"FAIL a thread waits for itself or for nobody\n"); abort(); }
  me->event=event; sleepers.push_back(me); lent[event]=to;
  IOLockUnlock(l);
  while (me->event) me->wake.wait(b);
  b.unlock();
  IOLockLock(l);
}
static void wakeup_one_with_inheritor(const void *event,int,int,thread_t *woken) {
  std::lock_guard<std::mutex> b(bed);
  for (auto i=sleepers.begin();i!=sleepers.end();++i) if ((*i)->event==event) {
    *woken=*i; sleepers.erase(i); lent[event]=*woken; ++(*woken)->refs; (*woken)->event=nullptr; (*woken)->wake.notify_all();
    return;
  }
}
static void change_sleep_inheritor(const void *event,thread_t to) { std::lock_guard<std::mutex> b(bed); lent[event]=to; }
static void wakeAll(const void *event) {
  std::lock_guard<std::mutex> b(bed);
  for (size_t i=0;i<sleepers.size();) if (sleepers[i]->event==event) {
    sleepers[i]->event=nullptr; sleepers[i]->wake.notify_all(); sleepers.erase(sleepers.begin()+i);
  } else ++i;
}
static void wakeup_all_with_inheritor(const void *event,int) { wakeAll(event); }
static void IOLockSleep(IOLock *l,const void *event,int) {
  std::unique_lock<std::mutex> b(bed);
  const thread_t me=current_thread();
  me->event=event; sleepers.push_back(me);
  IOLockUnlock(l);
  while (me->event) me->wake.wait(b);
  b.unlock();
  IOLockLock(l);
}
static void IOLockWakeup(IOLock *l,const void *event,bool) { if (l->by!=current_thread()) abort(); wakeAll(event); }
static void thread_deallocate(thread_t t) { std::lock_guard<std::mutex> b(bed); if (--t->refs<0) abort(); }
#include "PongSlots.h"
static bool quiet=true;
static void IOLog(const char *f,...) { if (!quiet) { va_list a; va_start(a,f); vprintf(f,a); va_end(a); } }
static void *IOMallocZero(size_t n) { return calloc(1,n); }
static void IOFree(void *p,size_t) { free(p); }
static const char *PE_boot_args() { return "pong-data-ufs=1 pong-ufs-depth=32 debug=0"; }
extern "C" { volatile int native_owner_root_accepted=1; }
static std::atomic<uint64_t> ticks;
static std::atomic<unsigned> hurry{1}; // speeds the clock up while a command hangs
static bool frozen;      // a clock that stands still, for the bound on the number of polls
static uint64_t mach_absolute_time() { return frozen ? ticks.load() : ++ticks; }
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n) { *n=t*52; }
static void nanoseconds_to_absolutetime(uint64_t n,uint64_t *t) { *t=n/52; }
static thread_local uint64_t allowed;
static void clock_interval_to_deadline(unsigned n,unsigned,uint64_t *d) { allowed=n; *d=ticks+uint64_t(n)*19; }
static void IODelay(unsigned n) { if (!frozen) ticks+=uint64_t(n)*19*hurry; }
struct Denied { const char *where; };
// ---- sleeping until the interrupt. The sleeper itself lets the controller go on, and time pass.
static std::recursive_mutex wire; // the controller and the device: one access at a time
static unsigned slow; // testThreads: how often it does nothing, so that others can come with their requests
static void device();
enum { NSEC_PER_USEC=1000 };
static void assert_wait_timeout(event_t event,int,unsigned n,unsigned scale) {
  std::lock_guard<std::mutex> b(bed);
  const thread_t me=current_thread();
  if (me->event) abort();
  me->event=event; me->until=ticks+uint64_t(n)*scale/52; sleepers.push_back(me);
}
static void leaveBed(thread_t me) { me->event=nullptr; sleepers.erase(std::remove(sleepers.begin(),sleepers.end(),me),sleepers.end()); }
static void clear_wait(thread_t t,int) { std::lock_guard<std::mutex> b(bed); leaveBed(t); }
static void thread_wakeup(event_t event) { wakeAll(event); }
extern "C" { uint64_t pong_disk_wait[8]; }
static thread_local int cpuNow=0;
extern "C" int cpu_number() { return cpuNow; }
static int thread_block(int) {
  const thread_t me=current_thread();
  for (;;) {
    { std::lock_guard<std::recursive_mutex> l(wire); device(); }
    IODelay(20);
    if (slow) std::this_thread::yield();
    std::lock_guard<std::mutex> b(bed);
    if (!me->event) return THREAD_AWAKENED;
    if (frozen || ticks>=me->until) { leaveBed(me); return THREAD_TIMED_OUT; }
  }
}
// ---- the memory service (PongMemVote.c). It only notes the call. Every doorbell needs one in the same request, from the same thread.
static thread_local bool voted, comparing; // comparing: the read comparison (boot, sysctl) and calls below the request, which do not ask
static std::atomic<uint64_t> votes, unasked;
static thread_local int fast; // requests of this thread between the call and its _done
extern "C" bool pong_memvote_disk(void) { voted=true; ++fast; return ++votes&1; } // the answer must not matter
extern "C" void pong_memvote_ufs_done(void) { if (--fast<0) abort(); }
[[noreturn]] static void panic(const char *f,...) { throw Denied{f}; }
[[noreturn]] static void denyPacket(const char *where,const uint8_t *) { throw Denied{where}; }

// ---- memory. `view` is what the CPU sees through its cache, `dram` what the controller sees, `clean` the lines at their last meeting.
alignas(4096) static uint8_t view[kDmaBytes], dram[kDmaBytes], clean[kDmaBytes];
struct UfsHost {
  uintptr_t hc=1, smmu=2, cb=3;
  uint8_t *virt=view;
  uint64_t phys=0x084ffff000ULL, blocks=pmos::capacity;
  PongSlots slots;
  PongFlag ready{true}, poisoned;
  uint64_t writeLba=0;
};
static UfsHost gHost;
static UfsRootDiagnostics gRootDiagnostic;
static constexpr uint32_t kSmmuFsrFault=0xc00001feU;
static uint32_t doorbell, status, listLow, listHigh, foreign, enabled;
#define UNSEEN __attribute__((no_sanitize("thread"))) // looks at the owners without the lock: its own entries cannot change meanwhile
UNSEEN static bool mine(unsigned pair) { // the caller has this pair of commands, or everything
  const PongSlots &s=gHost.slots;
  return s.owner[pair]==current_thread() || s.solo.holder==current_thread();
}
static thread_local bool inInterrupt;
UNSEEN static bool allowedHere() { // registers: whoever has commands, or the statistics with their lock
  if (inInterrupt || gHost.slots.lock->by==current_thread() || gHost.slots.solo.holder==current_thread()) return true;
  for (thread_t t : gHost.slots.owner) if (t==current_thread()) return true;
  return false;
}
static bool dirty(size_t line) { return memcmp(view+line,clean+line,64); }
static int corrupt=-1, corruptSkip; static uint8_t corruptMask; // flips one byte of the descriptors between the two validations, after so many cleans
static void cacheCivac(const void *p,size_t n) {
  size_t at=(const uint8_t *)p-view, end=at+n;
  REQUIRE(end<=kDmaBytes);
  if (at<1024) { // the list: no command in these lines may be on its way, and none belongs to anybody else
    std::lock_guard<std::recursive_mutex> l(wire);
    REQUIRE(end<=1024 || !doorbell);
    for (size_t k=at/64;k*64<end && k<PongSlots::Pairs;++k) REQUIRE(!(doorbell>>2*k&3) && mine(unsigned(k)));
  }
  if (corrupt>=0 && !corruptSkip--) { view[corrupt]^=corruptMask; corrupt=-1; corruptSkip=0; }
  for (at&=~size_t(63);at<end;at+=64) {
    if (dirty(at)) memcpy(dram+at,view+at,64);
    memcpy(view+at,dram+at,64);
    memcpy(clean+at,dram+at,64);
  }
}
static void cacheInvalidate(const void *p,size_t n) {
  size_t at=(const uint8_t *)p-view, end=at+n;
  REQUIRE(end<=kDmaBytes && !(at&63));
  for (;at<end;at+=64) {
    REQUIRE(!dirty(at)); // would throw away or write back CPU data
    memcpy(view+at,dram+at,64);
    memcpy(clean+at,dram+at,64);
  }
}

// ---- flash. Three windows are kept in full, everything else is a fixed pattern that nobody may write.
static uint64_t mix(uint64_t x) { x^=x>>31; x*=0x7fb5d329728ea185ULL; x^=x>>27; x*=0x81dadef4bc2dd44dULL; return x^x>>33; }
using Sector=std::array<uint8_t,4096>;
static void pattern(uint64_t lba,uint8_t *out) { for (unsigned i=0;i<512;++i) { uint64_t v=mix(lba*512+i); memcpy(out+8*i,&v,8); } }
static constexpr unsigned WINDOW=2304; // sectors, more than two of the largest request
static const uint64_t windows[]={DATA_FIRST,DATA_END-WINDOW,DATA_FIRST+17000000,DATA_FIRST+9000001};
struct Disk {
  std::vector<Sector> s{4*WINDOW};
  Sector *at(uint64_t lba) {
    for (unsigned w=0;w<4;++w) if (lba>=windows[w] && lba<windows[w]+WINDOW) return &s[w*WINDOW+lba-windows[w]];
    return nullptr;
  }
  void reset() { for (unsigned w=0;w<4;++w) for (unsigned i=0;i<WINDOW;++i) pattern(windows[w]+i,s[w*WINDOW+i].data()); }
};
static Disk medium, model;

// ---- controller and device
struct Command { uint8_t slot,tag; bool out, single; uint64_t lba; uint32_t blocks; std::vector<std::pair<uint32_t,uint32_t>> parts; uint64_t due;
                 bool query=false; uint8_t opcode=0, idn=0; };
static std::vector<Command> pending;
static uint32_t gfsr, fsr;
static std::atomic<uint64_t> beside, bells, commands, writesSeen, sectorsWritten; static unsigned mostAtOnce, mostBlocks;
static std::mt19937_64 rng;
static uint64_t pick(uint64_t n) { return rng()%n; }
enum Fault { None,Ocs,Status,Type,Tag,Lun,Flags,Sense,Ehs,Residual,Reply,Hang,Lost,FatalEarly,FatalLate,Smmu,Context,Foreign,Torn,Slow,ShortCopy,FaultCount,
  // only for queries. After the first group the disk must go on, after the second the host must stop, like after the faults above
  QRefused=FaultCount,QRefusedBlank,QFlagBits,QStatus,QValue,QShort,QType,QSilent,QGone,QWorn,QCode,QEcho,QLength,QueryFaultEnd };
static Fault fault; static unsigned faultAfter; static bool faulted, sticky; // which command of the run gets it, or all from there on
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v,p,4); return v; }
static uint32_t beat(const uint8_t *p) { return uint32_t(p[0])<<24|uint32_t(p[1])<<16|uint32_t(p[2])<<8|p[3]; }

// ---- the chip's side of WriteBooster. Offsets and numbers written down again from Linux (include/ufs/ufs.h), not taken from the driver.
static const unsigned FLAG_EN=0, FLAG_FLUSH=1, FLAG_ASLEEP=2; // idn 0x0e, 0x0f, 0x10
struct Chip {
  uint8_t device[255], unit[255], geometry[255];
  bool flag[3], knows; // knows: it has the flags and attributes at all
  uint32_t available, current, life, currentOn, lifeOn; // the last two once the buffer is on
};
static Chip chip;
static std::vector<std::pair<uint8_t,uint8_t>> asked; // every query of the run, in order
static std::pair<uint8_t,uint8_t> hitQuery; static size_t hitAt; static unsigned hits; // where the fault went
static std::atomic<uint64_t> queriesSeen, flagsMoved, amidWrites;
static std::atomic<int> insideIo;
static thread_local bool mayAsk, maySwitch;
static uint32_t chipUnits() { return chip.device[0x54]==1 ? beat(chip.device+0x55) : chip.device[0x54]==0 ? beat(chip.unit+0x29) : 0; }
static void goodChip() {
  chip=Chip{};
  chip.device[0]=0x59; chip.device[0x10]=4; chip.device[0x51]=1; chip.device[0x53]=1; chip.device[0x54]=1; chip.device[0x57]=0x18; // 0x400, bit 8, shared, 0x1800 units
  chip.unit[0]=0x2d; chip.unit[1]=2;
  chip.geometry[0]=0x57; chip.geometry[1]=7; chip.geometry[0x0f]=0x20; chip.geometry[0x11]=1; chip.geometry[0x51]=0x30; chip.geometry[0x53]=1; chip.geometry[0x54]=3; // 4 MiB a unit
  chip.knows=true; chip.available=10; chip.current=0x1800; chip.currentOn=0x1800; chip.life=1; chip.lifeOn=1;
}
static bool refused(const Command &c,Fault f) { return f==QRefused || f==QRefusedBlank || (!chip.knows && c.opcode!=1); }
static void executeQuery(const Command &c) {
  if (c.opcode!=6 && c.opcode!=7) return;
  REQUIRE(c.idn>=0x0e && c.idn<=0x10);
  chip.flag[c.idn-0x0e]=c.opcode==6;
  ++flagsMoved;
}
static void answerQuery(const Command &c,Fault f) {
  uint8_t *w=dram+32*c.slot, *r=dram+6144+512;
  memset(r,0,512);
  r[0]=0x36; r[3]=c.tag; r[5]=c.opcode>5 ? 0x81 : 1; r[9]=uint8_t(pick(2)); r[12]=c.opcode; r[13]=c.idn;
  uint32_t value=0, ocs=0, size=0;
  if (refused(c,f)) {
    r[6]=chip.knows || c.opcode==1 ? 0xf6+pick(10) : 0xfd;
    if (f==QRefusedBlank) memset(r+12,0,4);
  } else if (c.opcode==1) {
    const uint8_t *d=c.idn==0 ? chip.device : c.idn==2 ? chip.unit : chip.geometry;
    size=d[0];
    memset(r+32,1,255); // behind a shorter descriptor a chip may leave anything: bytes that would look like a good buffer
    memcpy(r+32,d,size);
  } else if (c.opcode==3) {
    value=c.idn==0x1d ? chip.available : c.idn==0x1e ? (chip.flag[FLAG_EN] ? chip.lifeOn : chip.life) : chip.flag[FLAG_EN] ? chip.currentOn : chip.current;
    if (f==QWorn && c.idn==0x1e) value=11;
    if (f==QGone && c.idn==0x1f) value=0;
  } else value=chip.flag[c.idn-0x0e];
  switch (f) {
  case Ocs: ocs=1+pick(14); break;
  case Type: r[0]=(const uint8_t[]){0x16,0x20,0x21,0x26,0x37,0}[pick(6)]; break;
  case Tag: r[3]=(const uint8_t[]){0,2,3,255}[pick(4)]; break;
  case Lun: r[2]=1+pick(255); break;
  case Ehs: r[8]=1+pick(255); break;
  case QCode: r[6]=1+pick(0xf5); break;
  case QEcho: r[12+pick(4)]^=1+pick(255); break;
  case QLength: size=c.opcode==1 ? 256+pick(600) : 1+pick(400); break;
  case QFlagBits: r[1]=1<<pick(8); break;
  case QStatus: r[7]=1+pick(255); break;
  case QValue: if (c.opcode==5) value=2+pick(1U<<31); if (c.opcode==3 && c.idn!=0x1f) value=12+pick(1U<<31); break;
  case QShort: if (c.opcode==1) { if (pick(2)) size=pick(size); else r[32]=uint8_t(pick(2)); } break;
  case QType: if (c.opcode==1) r[33]^=1+pick(255); break;
  default: break;
  }
  r[10]=size>>8; r[11]=size; r[18]=size>>8; r[19]=size;
  r[20]=value>>24; r[21]=value>>16; r[22]=value>>8; r[23]=value;
  if (f!=Lost) memcpy(w+8,&ocs,4);
}

static int garble=-1; // testCompare: this command of a batch brings a wrong byte
static void execute(const Command &c,bool torn) {
  uint32_t n=0;
  for (auto [at,len] : c.parts) for (uint32_t k=0;k<len;k+=4096,++n) {
    if (c.out) {
      // The payload must be what the driver cleaned, and the CPU must have left it alone since.
      REQUIRE(!memcmp(view+at+k,dram+at+k,4096));
      if (torn && pick(2)) continue;
      Sector *s=medium.at(c.lba+n);
      REQUIRE(s);
      memcpy(s->data(),dram+at+k,4096);
      ++sectorsWritten;
    } else {
      Sector *s=medium.at(c.lba+n);
      if (s) memcpy(dram+at+k,s->data(),4096); else pattern(c.lba+n,dram+at+k);
    }
  }
  REQUIRE(n==c.blocks);
  if (!c.out && !c.single && c.slot==garble) dram[c.parts[0].first+pick(c.blocks*4096)]^=1<<pick(8);
}
static void answer(const Command &c,Fault f) {
  uint8_t *w=dram+32*c.slot, *r=dram+((uint64_t(rd32(w+20))<<32|rd32(w+16))-gHost.phys+kRspOffset);
  REQUIRE(!(f==Hang));
  memset(r,0,32);
  r[0]=0x21; r[3]=c.tag; r[9]=uint8_t(pick(2)); // device information, may be set at any time
  uint32_t ocs=0;
  switch (f) {
  case Ocs: ocs=1+pick(14); break;
  case Status: r[7]=(const uint8_t[]){2,8,0x18,0x28,0x40}[pick(5)]; break;
  case Type: r[0]=(const uint8_t[]){0x20,0x26,0x31,0x3f,0}[pick(5)]; break;
  case Tag: r[3]^=1+pick(31); break;
  case Lun: r[2]=1+pick(255); break;
  case Flags: r[1]=1<<(4+pick(4)); break;
  case Sense: r[11]=20; r[33]=18; r[34]=0x70; r[36]=3; break;
  case Ehs: r[8]=1; break;
  case Residual: r[12+pick(4)]=1+pick(255); break;
  case Reply: r[6]=1; break;
  case Torn: r[7]=2; r[11]=20; r[33]=18; r[34]=0x70; r[36]=3; break;
  default: break;
  }
  if (f!=Lost) memcpy(w+8,&ocs,4);
}
// The unchanged one-sector path accepts some odd answers (sense or spare flags beside GOOD on a read) and does not look at the SMMU
// or at foreign slots after each command. Only faults that it is meant to see go there.
static bool applies(const Command &c) {
  if (c.query) return fault>=QRefused || fault==Ocs || fault==Type || fault==Tag || fault==Lun || fault==Ehs || (fault>=Hang && fault<=Foreign) || fault==Slow;
  if (fault>=QRefused) return false;
  if (fault==Foreign) return false; // testStray
  if (!c.single) return true;
  switch (fault) {
  case Smmu: case Context: return false;
  case Flags: case Sense: case Torn: return c.out;
  default: return true;
  }
}
static void finish(size_t k) {
  Command c=pending[k];
  Fault f=None;
  if (fault && fault!=ShortCopy && !faulted && applies(c)) { if (!faultAfter) { f=fault; faulted=!sticky; hitQuery={c.opcode,c.idn}; hitAt=asked.size(); ++hits; } else --faultAfter; }
  if (f==Hang) { faultAfter=0; faulted=false; return; } // stays outstanding
  if (f==Slow) { ticks=std::max<uint64_t>(ticks,c.due-19*100); f=None; } // just inside the time limit
  if (f==FatalEarly) { status|=(const uint32_t[]){4,0x80,0x800,0x1000,0x10000,0x20000,0x40000}[pick(7)]; return; }
  if (c.query) {
    // Whatever goes wrong with the answer, the flag may have moved. Only a refusal says that it has not.
    if (!refused(c,f) && f!=QSilent && (f==None || f>=QFlagBits || pick(2))) executeQuery(c);
    pending.erase(pending.begin()+k);
    answerQuery(c,f);
  } else {
  // A command that reports an error may or may not have reached the flash.
  if (f==None || f>=Smmu || f==FatalLate) execute(c,f==Torn);
  else if (pick(2)) execute(c,true);
  pending.erase(pending.begin()+k);
  answer(c,f);
  }
  if (f==FatalLate) status|=4;
  if (f==Smmu) gfsr=2;
  if (f==Context) fsr=2;
  if (f==Foreign) foreign=1U<<(8+pick(24));
  doorbell&=~(1U<<c.slot);
  status|=1;
}
static bool noInterrupt; static std::atomic<uint64_t> interruptsSeen, missed;
static void (*handler)(void *);
// ---- the host's own side of the link: one attribute, and the timer after which the link sleeps
enum LinkFault { LinkGood,LinkRefusesRead,LinkRefusesSet,LinkSilent,LinkSilentSet,LinkForgets,LinkZero,LinkHuge,LinkBreaks,LinkFaults };
static LinkFault linkFault; static uint32_t restTimer, uic[4], wakeTime, uicSent, restWrites; static bool timerDead;
static IOReturn armcpu_spi_attach(uint32_t line,bool edge,void (*f)(void *),void *,uint32_t *,uint64_t *) {
  REQUIRE(line==297 && !edge);
  if (noInterrupt) return kIOReturnError;
  handler=f;
  return kIOReturnSuccess;
}
static void device() { // with `wire`
  if (inInterrupt || (pending.empty() && !(status&enabled&1)) || (slow && pick(slow))) return;
  // Any order, any number at a time, sometimes nothing for a while.
  while (!pending.empty() && pick(3)) {
    size_t before=pending.size();
    finish(pick(before));
    if (pending.size()==before) break;
  }
  if (!(status&1) || !(enabled&1)) return;
  if (!pick(50)) { status&=~1U; ++missed; return; } // lost: the sleeper has to look by itself
  if (!pick(4)) return;                             // late, it stays pending
  inInterrupt=true; ++interruptsSeen;
  handler(nullptr);
  inInterrupt=false;
}
static uint32_t read32(uintptr_t base,unsigned reg) {
  REQUIRE(allowedHere());
  if (!frozen) ++ticks;
  std::lock_guard<std::recursive_mutex> l(wire);
  if (base==2) { REQUIRE(reg==0x48); return gfsr; }
  if (base==3) { REQUIRE(reg==0x58); return fsr; }
  REQUIRE(base==1);
  switch (reg) {
  case 0x58: device(); return doorbell|foreign;
  case 0x20: return status;
  case 0x50: return listLow;
  case 0x54: return listHigh;
  case 0x60: return 1;
  case 0x78: return 0;
  case 0x18: return restTimer;
  case 0x98: return uic[2];
  case 0x9c: return uic[3];
  case 0x2700: case 0x270c: return 7;
  }
  REQUIRE(!"known register");
  return 0;
}
static unsigned countBits(uint32_t v) { return unsigned(__builtin_popcount(v)); }
static void ringQuery() { // slot 0, the query's own table: exactly one of the 15 requests, nothing else in it, every byte
  static const uint8_t may[15][2]={{1,0},{1,2},{1,7},{3,0x1d},{3,0x1e},{3,0x1f},{5,0x0e},{5,0x0f},{5,0x10},{6,0x0e},{6,0x0f},{6,0x10},{7,0x0e},{7,0x0f},{7,0x10}};
  const uint32_t *w=reinterpret_cast<const uint32_t *>(dram), want[8]={0x11000000,0,15,0,uint32_t(gHost.phys+6144),uint32_t((gHost.phys+6144)>>32),128|128<<16,256<<16};
  REQUIRE(!memcmp(w,want,32) && !memcmp(view,dram,32));
  const uint8_t *u=dram+6144;
  REQUIRE(!memcmp(view+6144,u,1024));
  for (unsigned k=0;k<1024;k+=64) REQUIRE(!dirty(6144+k));
  uint8_t request[32]={0x16,0,0,1};
  const uint8_t *q=nullptr;
  for (auto &m : may) if (m[0]==u[12] && m[1]==u[13]) q=m;
  REQUIRE(q && mayAsk && (q[0]<6 || maySwitch));
  REQUIRE(fast>0); // a query's frames cross the same link
  request[5]=q[0]>5 ? 0x81 : 1; request[12]=q[0]; request[13]=q[1]; request[19]=q[0]==1 ? 255 : 0;
  REQUIRE(!memcmp(u,request,32) && pmos::zeros(u+32,992));
  REQUIRE(allowed==4500000 && !(status&~1U) && gHost.slots.solo.holder==current_thread());
  Command c{0,1,false,false,0,0,{},ticks+allowed*19};
  c.query=true; c.opcode=q[0]; c.idn=q[1];
  pending.push_back(c);
  asked.push_back({q[0],q[1]});
  ++queriesSeen;
  amidWrites+=insideIo>0;
  ++bells;
  hurry=fault==Hang || fault==Lost ? 2000 : 1;
  doorbell=1;
}
static void ring(uint32_t bits) {
  REQUIRE(bits && !(doorbell&bits));
  if (bits==1 && rd32(dram+16)==uint32_t(gHost.phys+6144)) { REQUIRE(!doorbell && pending.empty()); ringQuery(); return; }
  const size_t others=pending.size();
  REQUIRE(fast>0 || comparing); // the memory is still held fast
  unasked+=!voted;
  ++bells;
  for (unsigned slot=0;slot<32;++slot) if (bits>>slot&1) {
    const uint8_t *w=dram+32*slot;
    REQUIRE(mine(slot/2));
    REQUIRE(!memcmp(view+32*slot,w,32)); // cleaned
    const uint64_t table=(uint64_t(rd32(w+20))<<32|rd32(w+16))-gHost.phys;
    REQUIRE(table==kUcdOffset || table==kTables+slot*kTableStride);
    const uint32_t dd=rd32(w)>>25&3;
    const bool original=table==kUcdOffset; // alone, and without an interrupt
    REQUIRE(!original || (bits==1 && !doorbell && gHost.slots.solo.holder==current_thread()));
    REQUIRE((rd32(w)&~(3U<<25))==(original ? 0x10000000U : 0x11000000U) && (dd==1 || dd==2) && !rd32(w+4) && rd32(w+8)==15 && !rd32(w+12));
    REQUIRE((rd32(w+24)>>16)*4==kRspOffset && (rd32(w+24)&65535)*4==512 && (rd32(w+28)>>16)*4==kPrdtOffset);
    const uint8_t *u=dram+table;
    const unsigned entries=rd32(w+28)&65535;
    REQUIRE(entries==1 && !memcmp(view+table,u,32) && !memcmp(view+table+kPrdtOffset,u+kPrdtOffset,16*entries));
    for (unsigned k=0;k<512;k+=64) REQUIRE(!dirty(table+kRspOffset+k)); // the CPU must not write a line back over the answer
    REQUIRE(u[0]==1 && !u[2] && (table==kUcdOffset ? !u[3] : u[3]==slot));
    Command c{uint8_t(slot),u[3],dd==1,table==kUcdOffset,beat(u+18),uint32_t(u[23])<<8|u[24],{},0};
    REQUIRE(c.blocks && beat(u+12)==c.blocks*4096 && !u[22] && !u[25]);
    if (c.out) {
      REQUIRE(u[1]==0x20 && u[16]==0x2a && u[17]==8); // FUA, always
      // THE rule: no write leaves the Data range.
      REQUIRE(c.lba>=DATA_FIRST && c.lba<DATA_END && c.lba+c.blocks<=DATA_END);
      ++writesSeen;
      mostBlocks=std::max(mostBlocks,c.blocks);
    } else {
      REQUIRE(u[1]==0x40 && u[16]==0x28 && !u[17] && c.lba>=SDA14_FIRST && c.lba+c.blocks<=SDA14_END);
    }
    uint32_t total=0;
    for (unsigned j=0;j<entries;++j) {
      const uint8_t *p=u+kPrdtOffset+16*j;
      const uint64_t at=(uint64_t(rd32(p+4))<<32|rd32(p))-gHost.phys;
      const uint32_t len=rd32(p+12)+1;
      REQUIRE(!rd32(p+8) && len<=262144 && !(len&4095) && !(at&4095));
      const uint64_t lo=original ? kDataOffset : c.out ? kWritePayload : kPayload+slot*65536ULL;
      REQUIRE(at>=lo && at+len<=lo+(original ? kLegacyMax : c.out ? kDataMax : 65536U) && (c.out || at==lo));
      for (uint32_t k=0;k<len;k+=64) REQUIRE(!dirty(at+k));
      if (c.out) REQUIRE(!memcmp(view+at,dram+at,len));
      c.parts.push_back({uint32_t(at),len});
      total+=len;
    }
    REQUIRE(total==c.blocks*4096);
    // Whatever is on its way ends in any order, so no two commands may touch the same memory, nor the same sector unless both read.
    for (auto &o : pending) {
      REQUIRE((!o.out && !c.out && size_t(&o-pending.data())<others) || o.lba+o.blocks<=c.lba || c.lba+c.blocks<=o.lba);
      for (auto &a : o.parts) for (auto &b : c.parts) REQUIRE(a.first+a.second<=b.first || b.first+b.second<=a.first);
    }
    pending.push_back(c);
    ++commands;
  }
  REQUIRE(allowed==(bits==1 && rd32(dram+16)==uint32_t(gHost.phys+kUcdOffset) ? 1000000U : 5000000U));
  for (size_t k=others;k<pending.size();++k) pending[k].due=ticks+allowed*19;
  hurry=fault==Hang || fault==Lost ? 2000 : 1;
  doorbell|=bits;
  mostAtOnce=std::max(mostAtOnce,countBits(doorbell));
  if (others) ++beside;
}
static void hostWrite(unsigned reg,uint32_t v) {
  REQUIRE(allowedHere());
  std::lock_guard<std::recursive_mutex> l(wire);
  if (reg==0x20) { REQUIRE(v==1 || (v==0x400 && gHost.slots.solo.holder==current_thread())); status&=~v; return; }
  if (reg==0x18) {
    REQUIRE(gHost.slots.solo.holder==current_thread() && !doorbell && pending.empty() && fast>0 && (!v || (v>>10==3 && v&1023 && (v&1023)<=1000)));
    ++restWrites; if (!timerDead) restTimer=v;
    return;
  }
  if (reg==0x94 || reg==0x98 || reg==0x9c) { uic[(reg-0x90)/4]=v; return; }
  if (reg==0x90) {
    REQUIRE(gHost.slots.solo.holder==current_thread() && !doorbell && pending.empty() && fast>0 && !restTimer && !(status&0x400) && !uic[2]);
    REQUIRE(uic[1]==0x15a70000U && (v==1 ? !uic[3] : v==2 && uic[3]==wakeTime+1)); // the one attribute, one step up
    ++uicSent;
    if (linkFault==LinkBreaks) { status|=4; return; }
    if (linkFault==LinkSilent || (linkFault==LinkSilentSet && v==2)) return;
    status|=0x400;
    if ((linkFault==LinkRefusesRead && v==1) || (linkFault==LinkRefusesSet && v==2)) { uic[2]=1+pick(255); return; }
    if (v==1) uic[3]=wakeTime; else if (linkFault!=LinkForgets) wakeTime=uic[3];
    return;
  }
  if (reg==0x24) { REQUIRE(v==1 && handler && gHost.slots.solo.holder==current_thread()); enabled=v; return; }
  REQUIRE(reg==0x58);
  ring(v);
}
static IOReturn recordTransport(IOReturn r,uint32_t) { return r; }
static bool hostWaitRegister(unsigned reg,uint32_t mask,uint32_t value) { return reg!=0x20 || (read32(1,reg)&mask)==value; }

struct IOMemoryDescriptor {
  std::vector<uint8_t> bytes; int direction=kIODirectionOut; int64_t limit=-1;
  int getDirection() { return direction; }
  uint64_t getLength() { return bytes.size(); }
  uint64_t readBytes(uint64_t at,void *p,uint64_t n) {
    REQUIRE(gate.held && direction==kIODirectionOut && at+n<=bytes.size() && at+n>=at);
    if (limit>=0 && at+n>uint64_t(limit)) n=uint64_t(limit)>at ? uint64_t(limit)-at : 0;
    memcpy(p,bytes.data()+at,n);
    return n;
  }
  uint64_t writeBytes(uint64_t at,const void *p,uint64_t n) {
    REQUIRE((gate.held || allowedHere()) && direction==kIODirectionIn && at+n<=bytes.size() && at+n>=at);
    memcpy(bytes.data()+at,p,n);
    return n;
  }
};
// ---- the driver
#include "UfsTiming.h"
#include "PongCommands.h"
#include "PongDataIO.inc"
extern "C" unsigned pong_ufs_depth(void);
static volatile uint32_t native_ufs_integrity_failures; static volatile uint64_t native_ufs_block_failures, native_ufs_verify_ticks;
namespace {
#include "ReadBatch.h"
}
#include "PongWriteIO.inc"
#include "PerfIO.inc"
#include "PongQuery.inc"
#include "PongRest.inc"
#include "PongDisk.h"

static PongDisk disk;
static void boot() { // a fresh start on the medium as it is
  static IOLock turns[3];
  gHost=UfsHost{}; gHost.slots.lock=&turns[0]; gHost.slots.solo.lock=&turns[2];
  for (IOLock &l : turns) if (l.held) IOLockUnlock(&l);
  pending.clear();
  { std::lock_guard<std::mutex> b(bed); REQUIRE(sleepers.empty()); }
  handler=nullptr; interruptOn=writing=false; asleep=0;
  doorbell=foreign=gfsr=fsr=0; status=enabled=0; fault=None; faulted=false; hurry=1; frozen=false;
  listLow=uint32_t(gHost.phys); listHigh=uint32_t(gHost.phys>>32);
  memset(view,0,sizeof view); memset(dram,0,sizeof dram); memset(clean,0,sizeof clean);
  gRootDiagnostic=UfsRootDiagnostics{}; gRootDiagnostic.cap=0x1587031f; // the value read on the phone
  ioTime=UfsTiming{}; writeTime=UfsWriteTiming{};
  pongDataSelected=surveyReady=true; pongDataArmed=pongDataFailed=bootDepthTried=false;
  survey.valid=255; survey.samples=1; readDepth=0; writeSlots=0;
  flagSwitching=false; boosterSet=-1; boosterReason=kNever; asked.clear();
  if (disk.scratch) disk.release();
  disk=PongDisk{}; disk.turn.lock=&turns[1];
  disk.scratch=(uint8_t *)IOMallocZero(4096);
  comparing=true;
  REQUIRE(disk.select());
  comparing=false;
  REQUIRE(garble>=0 ? !pong_ufs_depth() && !pong_ufs_write() && !interruptOn : pong_ufs_depth()==32 && pong_ufs_write()==8 && interruptOn==!noInterrupt);
}
static uint64_t io(IOMemoryDescriptor &b,uint64_t pos,unsigned priority=63) { // NativeRamBlock::pongReadWrite
  voted=false;
  ++insideIo;
  uint64_t gated=0;
  const uint64_t done=disk.request(&gate,&b,pos,b.bytes.size(),priority,&gated);
  REQUIRE(!fast && gated);
  --insideIo;
  voted=false;
  return done;
}
static IOReturn rootRead(uint64_t lba,uint32_t blocks,void *out,unsigned urgency=PongTurn::Urgent) { // NativeUfsBlock's window
  voted=false;
  const IOReturn rc=windowRead(lba,blocks,out,urgency);
  REQUIRE(!fast);
  voted=false;
  return rc;
}

static void testGate() {
  using u128=unsigned __int128;
  auto truth=[](uint64_t lba,uint64_t n) { return n>=1 && n<=256 && lba>=DATA_FIRST && u128(lba)+n<=DATA_END; };
  uint64_t checks=0, accepted=0;
  const uint64_t edges[]={0,SDA14_FIRST,DATA_FIRST,DATA_END,SDA14_END,60884992,1ULL<<31,1ULL<<32,(1ULL<<32)+DATA_FIRST,1ULL<<63,UINT64_MAX};
  for (uint64_t e : edges) for (int64_t d=-600;d<=600;++d) {
    const uint64_t lba=e+uint64_t(d);
    for (uint64_t n=0;n<=600;++n,++checks) { const bool ok=pmos::writeExtent(0,lba,n); REQUIRE(ok==truth(lba,n)); accepted+=ok; }
    for (uint64_t n : std::initializer_list<uint64_t>{65535,65536,1ULL<<31,(1ULL<<32)+1,1ULL<<63,~0ULL,~0ULL-lba,0-lba}) { REQUIRE(pmos::writeExtent(0,lba,n)==truth(lba,n)); ++checks; }
  }
  for (unsigned lun=1;lun<256;++lun) REQUIRE(!pmos::writeExtent(lun,DATA_FIRST+5000,1));
  // Every address a WRITE(10) can hold with the smallest and the largest count, and every count at both ends.
  for (uint64_t lba=0;lba<=UINT32_MAX;++lba) {
    if (pmos::writeExtent(0,lba,1)!=(lba>=DATA_FIRST && lba<DATA_END) || pmos::writeExtent(0,lba,256)!=(lba>=DATA_FIRST && lba+256<=DATA_END))
      REQUIRE(!"address");
  }
  for (uint64_t n=0;n<=65535;++n) for (int64_t d=-2;d<=2;++d) {
    REQUIRE(pmos::writeExtent(0,DATA_FIRST+uint64_t(d),n)==truth(DATA_FIRST+uint64_t(d),n));
    REQUIRE(pmos::writeExtent(0,DATA_END-n+uint64_t(d),n)==truth(DATA_END-n+uint64_t(d),n));
  }
  printf("PASS gate: %llu edge ranges (%llu accepted), all 4294967296 addresses with 1 and 256 sectors, all 65536 counts at both ends\n",
         (unsigned long long)checks,(unsigned long long)accepted);
  // The packet check: a correct request passes, one changed bit never does, and whatever passes lies inside the range.
  uint64_t flips=0, noise=0;
  for (unsigned round=0;round<20000;++round) {
    const uint32_t n=1+pick(256), lba=uint32_t(round&1 ? DATA_END-n : DATA_FIRST+pick(DATA_END-DATA_FIRST-n+1)), tag=pick(32);
    uint8_t u[32]={1,0x20,0,uint8_t(tag),0,0,0,0,0,0,0,0,uint8_t(n*4096>>24),uint8_t(n*4096>>16),uint8_t(n*4096>>8),0,
                   0x2a,8,uint8_t(lba>>24),uint8_t(lba>>16),uint8_t(lba>>8),uint8_t(lba),0,uint8_t(n>>8),uint8_t(n)};
    REQUIRE(pmos::batchWriteOK(u,tag,lba,n));
    for (unsigned b=0;b<256;++b,++flips) {
      u[b/8]^=1<<b%8;
      REQUIRE(!pmos::batchWriteOK(u,tag,lba,n));
      u[b/8]^=1<<b%8;
    }
    for (unsigned k=0;k<200;++k,++noise) { // any claimed run, any bytes in the address and length
      const uint64_t claim=pick(2) ? pick(1ULL<<33) : lba+pick(600)-300; const uint64_t count=pick(2) ? pick(400) : n;
      uint8_t v[32]; memcpy(v,u,32);
      const uint32_t l=uint32_t(claim); v[18]=l>>24; v[19]=l>>16; v[20]=l>>8; v[21]=l;
      v[23]=count>>8; v[24]=count; const uint32_t bytes=uint32_t(count*4096); v[12]=bytes>>24; v[13]=bytes>>16; v[14]=bytes>>8; v[15]=bytes;
      if (pmos::batchWriteOK(v,tag,claim,count)) REQUIRE(truth(beat(v+18),uint32_t(v[23])<<8|v[24]) && beat(v+18)==claim);
      else REQUIRE(!truth(claim,count));
    }
    REQUIRE(!pmos::batchWriteOK(u,tag^1,lba,n) && !pmos::batchWriteOK(u,tag,lba+1,n) && !pmos::batchWriteOK(nullptr,tag,lba,n) && !pmos::batchWriteOK(u,tag+32,lba,n));
  }
  printf("PASS packet: %llu single changed bits refused, %llu requests with arbitrary address and count, accepted only inside\n",(unsigned long long)flips,(unsigned long long)noise);
  // The split: parts in order, none empty, no gap, no overlap, the end exactly the end of the run, payload places the same way.
  for (uint32_t blocks=1;blocks<=256;++blocks) for (uint32_t slots=1;slots<=8;++slots) for (uint32_t at=0;at+slots<=32;at+=2) for (bool out : {true,false}) {
    if (blocks>slots*(out ? 32 : 16)) continue;
    const ReadExtent e={uint32_t(DATA_END-blocks),blocks,out ? writeStep(blocks,slots) : 16,at};
    REQUIRE(e.slots()>=1 && e.slots()<=slots && e.mask()==uint32_t(((1ULL<<e.slots())-1)<<at));
    uint32_t next=0;
    for (unsigned i=0;i<e.slots();++i) {
      REQUIRE(e.start(i)==next && e.count(i) && e.count(i)<=(out ? 32U : 16U) && e.slot(i)==at+i);
      REQUIRE(out ? writePayload(e,i)==gHost.phys+kWritePayload+next*4096ULL : e.payload(i)==gHost.phys+kPayload+(at+i)*65536ULL);
      next+=e.count(i);
    }
    REQUIRE(next==blocks);
  }
  puts("PASS split: all lengths 1..256 with 1..8 commands at every place");
}

static void testDescriptors() {
  // A byte that changes in the descriptors after the first validation never reaches the doorbell.
  uint64_t caught=0;
  for (unsigned slots : {1U,2U,8U}) for (unsigned i=0;i<slots;++i) {
    boot();
    const PongSlots::Grant g=gHost.slots.take((slots+1)/2,0); gHost.slots.give(g,0); // the same commands as the request below will get
    const ReadExtent e={uint32_t(DATA_FIRST),slots*32,writeStep(slots*32,slots),2*g.first};
    const unsigned n=64+16;
    for (unsigned j=0;j<n;++j) for (unsigned bit=0;bit<8;++bit) {
      boot();
      REQUIRE(!pong_ufs_write_select(slots));
      const uint64_t before=bells;
      corrupt=j<32 ? e.entry(i)+j : j<64 ? e.table(i)+j-32 : e.table(i)+kPrdtOffset+j-64;
      corruptMask=1<<bit;
      IOMemoryDescriptor b; b.bytes.resize(1<<20);
      bool denied=false;
      try { io(b,0); } catch (const Denied &) { denied=true; }
      REQUIRE(denied && bells==before);
      gate.held=false; gate.m.unlock();
      ++caught;
    }
  }
  printf("PASS descriptors: %llu changed bits between the two validations, none reached the doorbell\n",(unsigned long long)caught);
}

static void compareAll();
static std::string readBooster() {
  char text[2048];
  mayAsk=true;
  const int n=pong_ufs_wb_format(text,sizeof text);
  mayAsk=false;
  REQUIRE(n>0 && n<int(sizeof text));
  return text;
}
static int switchBooster(int next) {
  mayAsk=maySwitch=true;
  const int rc=pong_ufs_wb_set(next);
  mayAsk=maySwitch=false;
  REQUIRE(!flagSwitching);
  return rc;
}
static bool has(const std::string &text,const char *part) { return text.find(part)!=std::string::npos; }
static void unlockAfterDenial() { gHost.slots.solo.holder=nullptr; gHost.slots.draining=false; gHost.slots.whole=nullptr; mayAsk=maySwitch=flagSwitching=false; corrupt=-1; corruptSkip=0; }

// Chips of different kinds, with what the switch has to answer when nothing goes wrong. By hand, not computed.
static constexpr unsigned KINDS=15;
static int kind(unsigned k) {
  goodChip();
  auto shared=[](uint32_t n) { chip.device[0x55]=n>>24; chip.device[0x56]=n>>16; chip.device[0x57]=n>>8; chip.device[0x58]=n; };
  switch (k) {
  case 1: chip.device[0x54]=0; shared(0); chip.unit[0x2b]=4; return 0; // LUN 0 has a buffer of its own
  case 2: chip.device[0x54]=0; return ENOTSUP;                        // that is another LUN's
  case 3: shared(0); return ENOTSUP;
  case 4: chip.device[0x51]=0; return ENOTSUP;
  case 5: chip.device[0x10]=3; return ENOTSUP;
  case 6: chip.device[0x10]=2; chip.device[0x11]=0x20; return 0;
  case 7: chip.device[0]=0x40; return ENOTSUP;
  case 8: chip.device[0x51]=0; shared(0); chip.knows=false; return ENOTSUP;
  case 9: chip.life=chip.lifeOn=11; return EDQUOT;
  case 10: chip.life=0; return 0;
  case 11: chip.lifeOn=11; return EDQUOT;
  case 12: chip.currentOn=0; return ENOTSUP;
  case 13: chip.device[0x54]=2; return ENOTSUP;
  case 14: chip.available=chip.current=0; chip.device[0x53]=0; return 0;
  }
  return 0;
}
static void diskWorks() {
  IOMemoryDescriptor b; b.bytes.resize(4096*(1+pick(256)));
  for (auto &x : b.bytes) x=uint8_t(rng());
  const uint64_t pos=4096*pick(WINDOW-256);
  REQUIRE(io(b,pos)==b.bytes.size());
  for (uint64_t k=0;k<b.bytes.size();k+=4096) memcpy(model.at(DATA_FIRST+(pos+k)/4096)->data(),b.bytes.data()+k,4096);
  IOMemoryDescriptor r; r.bytes.resize(b.bytes.size()); r.direction=kIODirectionIn;
  REQUIRE(io(r,pos)==r.bytes.size() && r.bytes==b.bytes && !gHost.poisoned && pending.empty());
}
static void diskStopped() { // and stays stopped, whatever is asked
  const uint64_t before=bells;
  IOMemoryDescriptor b; b.bytes.resize(8192);
  REQUIRE(gHost.poisoned && !gHost.ready && !io(b,0));
  REQUIRE(switchBooster(1)==EIO && switchBooster(0)==EIO && has(readBooster(),"now=\"host not ready\" ") && pong_ufs_write_select(1)==EIO);
  std::vector<uint8_t> page(4096);
  REQUIRE(rootRead(SDA14_FIRST,1,page.data()) && bells==before);
  fault=None; faulted=false;
  gHost.slots.takeAll();
  { std::lock_guard<std::recursive_mutex> l(wire); while (!pending.empty()) finish(0); } // much later, into its own table
  gHost.slots.giveAll();
}
static bool stops(Fault f) { return (f<FaultCount && f!=Slow) || f>=QCode; }

static void testQueryFaults(unsigned part,unsigned parts);
static void testQuery() {
  // The gate alone: which requests exist, and that every neighbour of one is refused.
  static const uint8_t may[15][2]={{1,0},{1,2},{1,7},{3,0x1d},{3,0x1e},{3,0x1f},{5,0x0e},{5,0x0f},{5,0x10},{6,0x0e},{6,0x0f},{6,0x10},{7,0x0e},{7,0x0f},{7,0x10}};
  auto listed=[](unsigned op,unsigned idn) { for (auto &m : may) if (m[0]==op && m[1]==idn) return true; return false; };
  for (unsigned op=0;op<256;++op) for (unsigned idn=0;idn<256;++idn) REQUIRE(pmos::queryKnown({uint8_t(op),uint8_t(idn)})==listed(op,idn));
  uint64_t bits=0, bytes=0, places=0, others=0;
  boot();
  for (auto &m : may) {
    const pmos::Query q={m[0],m[1]};
    const bool change=q.opcode>5;
    buildQuery(q);
    uint8_t u[32]; memcpy(u,view+6144,32);
    REQUIRE(pmos::queryOK(u,q,true) && pmos::queryOK(u,q,false)!=change && !pmos::queryOK(nullptr,q,true));
    for (unsigned at=0;at<32;++at) for (unsigned x=1;x<256;++x) {
      u[at]^=x;
      REQUIRE(!pmos::queryOK(u,q,true) && !pmos::queryOK(u,q,false));
      u[at]^=x;
      ++bytes; bits+=!(x&(x-1));
    }
    for (unsigned index=0;index<256;++index) for (unsigned selector=0;selector<256;++selector,++places) {
      u[14]=index; u[15]=selector;
      REQUIRE(pmos::queryOK(u,q,true)==(!index && !selector));
    }
    u[14]=u[15]=0;
    for (unsigned op=0;op<256;++op) for (unsigned idn=0;idn<256;++idn,++others) { // meant q, built another one, and the other way round
      u[12]=op; u[13]=idn;
      const bool same=op==q.opcode && idn==q.idn;
      REQUIRE(pmos::queryOK(u,q,true)==same);
      u[12]=q.opcode; u[13]=q.idn;
      REQUIRE(pmos::queryOK(u,{uint8_t(op),uint8_t(idn)},true)==same);
    }
    for (unsigned op=0;op<256;++op) for (unsigned fn=0;fn<256;++fn) { u[12]=op; u[5]=fn; REQUIRE(pmos::queryOK(u,q,true)==(op==q.opcode && fn==(change ? 0x81U : 1U))); }
  }
  printf("PASS query gate: 15 of 65536 opcode/idn pairs exist; %llu changed bits, %llu changed bytes, %llu index/selector pairs, %llu other opcode/idn pairs refused\n",
         (unsigned long long)bits,(unsigned long long)bytes,(unsigned long long)places-15,(unsigned long long)2*others-30);
  // No way to a doorbell for a change outside of the switch, and for any request that does not exist.
  medium.reset(); model.reset();
  for (auto &m : may) if (m[0]>5) {
    boot(); goodChip();
    gHost.slots.takeAll();
    bool denied=false; QueryAnswer a;
    const uint64_t before=bells;
    try { sendQuery({m[0],m[1]},a); } catch (const Denied &) { denied=true; }
    REQUIRE(denied && bells==before);
    unlockAfterDenial();
  }
  boot(); goodChip();
  gHost.slots.takeAll();
  for (unsigned op=0;op<256;++op) for (unsigned idn=0;idn<256;++idn) if (!listed(op,idn)) {
    QueryAnswer a; const uint64_t before=bells;
    flagSwitching=true;
    REQUIRE(sendQuery({uint8_t(op),uint8_t(idn)},a)==kIOReturnNotReady && a.code==kQueryNotAsked && bells==before);
    flagSwitching=false;
  }
  gHost.slots.giveAll();
  // One changed bit in the request or in the list entry between the two checks, for every request of a switch on and a switch off.
  uint64_t caught=0;
  for (int next : {1,0}) for (unsigned nth=0;nth<(next ? 17U : 15U);++nth) for (unsigned at=0;at<64;++at) for (unsigned bit=0;bit<8;++bit) {
    boot(); goodChip();
    for (bool &f : chip.flag) f=!next;
    corrupt=at<32 ? at : 6144+at-32; corruptMask=1<<bit; corruptSkip=2*nth;
    const uint64_t before=bells;
    bool denied=false;
    try { switchBooster(next); } catch (const Denied &) { denied=true; fast=0; } // the real one is a panic, nothing runs after it
    REQUIRE(denied && bells==before+nth);
    unlockAfterDenial();
    ++caught;
  }
  printf("PASS query descriptors: %llu changed bits between the two checks, none reached the doorbell; changes outside of the switch denied\n",(unsigned long long)caught);

  // Every kind of chip from every state of the flags, nothing goes wrong. The orders are those of ufshcd_configure_wb and ufshcd_wb_force_disable.
  using List=std::vector<std::pair<uint8_t,uint8_t>>;
  const List reading={{1,0},{1,2},{1,7},{5,0x0e},{5,0x0f},{5,0x10},{3,0x1d},{3,0x1f},{3,0x1e}};
  for (unsigned k=0;k<KINDS;++k) for (unsigned flags=0;flags<8;++flags) for (int next : {1,0}) {
    boot();
    const int want=next ? kind(k) : (kind(k),k==8 ? EIO : 0);
    for (unsigned f=0;f<3;++f) chip.flag[f]=flags>>f&1;
    readBooster();
    REQUIRE(asked==reading && pong_ufs_wb()==-1);
    asked.clear();
    REQUIRE(switchBooster(next)==want && !gHost.poisoned && !ioTime.errors);
    for (unsigned f=0;f<3;++f) REQUIRE(chip.flag[f]==(want ? bool(flags>>f&1) : bool(next)));
    REQUIRE(pong_ufs_wb()==(want ? -1 : next));
    List expect=reading;
    if (!want) {
      for (uint8_t idn : next ? std::array<uint8_t,3>{0x0e,0x10,0x0f} : std::array<uint8_t,3>{0x0f,0x10,0x0e})
        if ((flags>>(idn-0x0e)&1)!=unsigned(next)) { expect.push_back({uint8_t(next ? 6 : 7),idn}); expect.push_back({5,idn}); }
      if (next) { expect.push_back({3,0x1f}); expect.push_back({3,0x1e}); }
      REQUIRE(asked==expect);
    }
    diskWorks();
  }
  REQUIRE(pong_ufs_wb_set(2)==EINVAL && pong_ufs_wb_set(-1)==EINVAL);
  printf("PASS query kinds: %u kinds of chip, 8 states of the flags, on and off: answers, order and flags as Linux\n",KINDS);

  testQueryFaults(0,0);

  // A switch on needs all that the fast writes need, a switch off only a host that answers. Before the survey nothing is locked or asked.
  boot(); goodChip(); ioTime.errors=1; REQUIRE(switchBooster(1)==EIO && asked.empty() && !switchBooster(0));
  boot(); pongDataArmed=false; REQUIRE(switchBooster(1)==EIO && asked.empty() && !switchBooster(0));
  boot(); native_owner_root_accepted=0; REQUIRE(switchBooster(1)==EIO && asked.empty() && !switchBooster(0)); native_owner_root_accepted=1;
  boot(); native_ufs_integrity_failures=1; REQUIRE(switchBooster(1)==EIO && asked.empty()); native_ufs_integrity_failures=0;
  boot(); survey.valid=127; REQUIRE(switchBooster(1)==EIO && asked.empty());
  boot(); surveyReady=false; REQUIRE(switchBooster(1)==EBUSY && readBooster()=="ready=0" && asked.empty());
  boot(); pongDataFailed=true; REQUIRE(switchBooster(1)==EIO && switchBooster(0)==EIO && has(readBooster(),"ready=0 ") && asked.empty() && !gHost.poisoned);
  boot(); doorbell=2; REQUIRE(switchBooster(1)==EIO && gHost.poisoned && asked.empty()); doorbell=0;
  boot(); status=4; REQUIRE(has(readBooster(),"now=\"host not ready\" ") && gHost.poisoned && asked.empty());
  // The text: the values of the good chip, and the largest one.
  boot(); goodChip(); REQUIRE(!switchBooster(1));
  const std::string good=readBooster();
  REQUIRE(has(good,"ready=1 rc=0 set=1 last=\"none\" now=\"none\" spec=400 ext=100 ") && has(good," wb=1 type=1 preserve=1 sharedUnits=6144 lunUnits=0 unitKiB=4096 bufferMiB=24576 ") &&
          has(good," en=1 flush=1 flushAsleep=1 avail=10/10 cur=6144 curMiB=24576 life=1 ") && has(good," codes=0/0/0/0/0/0/0/0/0 "));
  printf("     %s\n",good.c_str());
  memset(chip.device+2,255,253); memset(chip.unit+2,255,253); memset(chip.geometry+2,255,253); chip.device[0]=chip.unit[0]=chip.geometry[0]=255; chip.device[0x54]=1;
  chip.available=chip.current=chip.currentOn=chip.life=chip.lifeOn=~0U; ioTime.errors=~0U; boosterReason=kNotUndone;
  const size_t longest=readBooster().size();
  REQUIRE(longest<1400);
  // A query that hangs under a clock that stands still ends by the number of polls.
  boot(); goodChip(); fault=Hang; faultAfter=4; faulted=false; frozen=true; hurry=1;
  REQUIRE(switchBooster(1)==EIO && gRootDiagnostic.polls==1000000 && gHost.poisoned);
  boot(); medium.reset(); model.reset();
  printf("PASS query switch: refused without health, trust or survey; text at most %zu bytes\n",longest);
}

static void testQueryFaults(unsigned part,unsigned parts) { // parts 0: the short form
  // One fault at every place of a reading, a switch on and a switch off, then the same fault at every place from there on.
  uint64_t turn=0, runs=0, stopped=0, wentOn=0, undone=0, stayed=0;
  for (unsigned f=1;f<QueryFaultEnd;++f) for (unsigned at=0;at<24;++at) for (int what : {2,1,0}) for (unsigned flags=0;flags<8;++flags) for (bool all : {false,true})
    for (unsigned k : {0U,1U,8U,11U,12U}) for (unsigned round=0;round<4;++round) {
    if (parts ? turn++%parts!=part : (k && (k!=11 || what!=1 || f<QRefused)) || round || (flags && flags!=7 && flags!=6)) continue;
    fault=Fault(f);
    if (!applies(Command{0,1,false,false,0,0,{},0,true,5,0x0e}) || (all && stops(fault))) { fault=None; continue; }
    fault=None; boot(); REQUIRE(!pong_ufs_write_select(1));
    const int clean=kind(k);
    bool was[3]; for (unsigned i=0;i<3;++i) was[i]=chip.flag[i]=flags>>i&1;
    fault=Fault(f); faultAfter=at; faulted=false; sticky=all; hits=0;
    const uint64_t moved=flagsMoved;
    const std::string text=what==2 ? readBooster() : "";
    const int rc=what==2 ? 0 : switchBooster(what);
    const bool hit=hits || !pending.empty();
    const Fault f0=fault;
    REQUIRE(asked.size()<=9+6+2+6);
    ++runs;
    if (what==2) REQUIRE(flagsMoved==moved && !memcmp(chip.flag,was,3));
    if (hit && stops(f0)) { // unclear: the host is stopped, as after a failed read or write
      REQUIRE(what==2 ? has(text,"ready=0 ") && has(text,"now=\"host not ready\" ") : rc==EIO);
      sticky=false;
      diskStopped();
      ++stopped;
      continue;
    }
    fault=None; faulted=sticky=false;
    REQUIRE(!gHost.poisoned && pending.empty() && !ioTime.errors);
    if (hit) ++wentOn;
    const uint8_t op=hitQuery.first, idn=hitQuery.second;
    const bool matters=hit && (f0==QValue ? op==5 || (op==3 && idn!=0x1f) : f0==QShort || f0==QType ? op==1 : f0==QSilent ? op>5 :
                               f0==QWorn ? op==3 && idn==0x1e : f0==QGone ? op==3 && idn==0x1f && hitAt>9 : f0!=Slow);
    if (what==1) {
      if (!all) {
        REQUIRE(!(rc==0 && (clean || matters)) && (rc==0 || clean || matters));
        // No half state: all three on, or as before.
        // Only if the way back is refused too, some flags stay. Then the answer has to say so, and a switch off clears them.
        bool stay=false;
        for (unsigned i=0;i<3;++i) stay|=chip.flag[i]!=(rc ? was[i] : true);
        if (stay) {
          REQUIRE(rc==EIO && clean && hit && op==7 && has(readBooster()," last=\"not undone, see flags\" "));
          REQUIRE(!switchBooster(0) && !chip.flag[0] && !chip.flag[1] && !chip.flag[2]);
          ++stayed;
        }
        undone+=rc && flagsMoved!=moved;
      } else if (!rc) for (bool x : chip.flag) REQUIRE(x);
      else REQUIRE(clean || hit);
      if (rc && rc!=EIO) REQUIRE(!memcmp(chip.flag,was,3)); // "no buffer" and "used up" promise that
    }
    if (what==0) {
      const bool wants=op==5 || op>5;
      if (!all && k!=8) REQUIRE((rc!=0)==(matters && wants));
      if (!rc) for (bool x : chip.flag) REQUIRE(!x);
      if (!all && hit && rc && hitAt>9 && f0!=QSilent && f0!=QRefused && f0!=QRefusedBlank) for (bool x : chip.flag) REQUIRE(!x); // the others were still tried
      if (hit && hitAt<=9 && rc) REQUIRE(flagsMoved==moved);
    }
    diskWorks();
    if (!all && k==0 && !pick(4)) REQUIRE(!switchBooster(1) && !switchBooster(0)); // nothing is left behind
  }
  compareAll();
  printf("PASS query faults: %llu runs, %llu stopped the host for good, %llu went on with a working disk, %llu switches undone, %llu could not be undone and said so\n",
         (unsigned long long)runs,(unsigned long long)stopped,(unsigned long long)wentOn,(unsigned long long)undone,(unsigned long long)stayed);
}

static void compareAll() { REQUIRE(!memcmp(medium.s.data(),model.s.data(),model.s.size()*sizeof(Sector))); }
static void testRandom(uint64_t count,uint64_t seed) {
  rng.seed(seed);
  medium.reset(); model.reset();
  boot();
  uint64_t good=0, failed=0, late=0, unaligned=0, queryCalls=0, queryStops=0, perFault[FaultCount]={};
  goodChip();
  for (serial=0;serial<count;++serial) {
    if (!pick(40)) {
      const unsigned want=pick(12);
      const int rc=pong_ufs_write_select(want);
      REQUIRE(rc==(want>8 ? EINVAL : want>pong_ufs_depth() && want ? EINVAL : 0));
      if (!rc) REQUIRE(pong_ufs_write()==want);
    }
    if (!pick(400)) { const unsigned d[]={0,1,8,32}; comparing=true; pong_ufs_select(d[pick(4)]); comparing=false; }
    if (!pick(30)) { // WriteBooster read or switched between Data requests, sometimes with a fault
      if (!pick(5)) { const bool f[]={chip.flag[0],chip.flag[1],chip.flag[2]}; kind(pick(KINDS)); memcpy(chip.flag,f,3); }
      const bool bad=!pick(5);
      if (bad) { do fault=Fault(1+pick(QueryFaultEnd-1)); while (!applies(Command{0,1,false,false,0,0,{},0,true,5,0x0e})); faultAfter=pick(20); faulted=false; hits=0; sticky=fault>=FaultCount && fault<QCode && !pick(3); }
      const Fault f=fault;
      asked.clear();
      if (pick(3)) readBooster(); else switchBooster(int(pick(2)));
      sticky=false;
      if (bad && stops(f) && (hits || !pending.empty())) { diskStopped(); const unsigned w=pong_ufs_write(); boot(); REQUIRE(!pong_ufs_write_select(w)); ++queryStops; }
      REQUIRE(!gHost.poisoned && pending.empty());
      fault=None; faulted=false;
      ++queryCalls;
      if (pick(2)) continue;
    }
    if (!pick(20)) { // the verified root reads between Data requests
      std::vector<uint8_t> out(pick(256)*4096+4096), want(4096);
      const uint64_t lba=SDA14_FIRST+pick(4000000);
      const uint64_t asked=votes;
      REQUIRE(!rootRead(lba,uint32_t(out.size()/4096),out.data()) && votes==asked+1);
      const uint64_t k=pick(out.size()/4096);
      pattern(lba+k,want.data());
      REQUIRE(!memcmp(out.data()+k*4096,want.data(),4096));
    }
    // Position and length in 512-byte blocks, mostly whole sectors, often at the ends of the partition.
    const uint64_t base=(windows[pick(4)]-DATA_FIRST)*4096, room=uint64_t(WINDOW)*4096;
    uint64_t len, off;
    switch (pick(6)) {
    case 0: len=512*(1+pick(24)); break;
    case 1: len=4096; break;
    case 2: len=4096*(1+pick(32)); break;
    case 3: len=4096*(1+pick(256)); break;
    case 4: len=512*(1+pick(4096)); break;
    default: len=pick(8) ? 1<<20 : 4<<20; break;
    }
    off=pick(3) ? pick((room-len)/4096+1)*4096 : pick(2) ? room-len : pick((room-len)/512+1)*512;
    const uint64_t pos=base+off;
    if ((pos|len)&4095) ++unaligned;
    if (!pick(50)) { // a request that is not inside the disk: refused before anything is sent
      IOMemoryDescriptor b; b.bytes.resize(len);
      const uint64_t before=bells, bad[]={DATA_END*4096-DATA_FIRST*4096-len+512,DATA_END*4096-DATA_FIRST*4096,~0ULL-len+1,~0ULL-511,1ULL<<63};
      const bool out=pick(2); b.direction=out ? kIODirectionOut : kIODirectionIn;
      REQUIRE(!io(b,bad[pick(5)]) && bells==before && disk.failed);
      const unsigned w=pong_ufs_write(); boot(); REQUIRE(!pong_ufs_write_select(w));
      continue;
    }
    IOMemoryDescriptor b; b.bytes.resize(len);
    if (pick(3)==0) {
      b.direction=kIODirectionIn;
      const uint64_t asked=votes;
      REQUIRE(io(b,pos)==len && votes==asked+1);
      for (uint64_t k=0;k<len;) { const uint64_t p=pos+k, n=std::min<uint64_t>(4096-p%4096,len-k); REQUIRE(!memcmp(b.bytes.data()+k,model.at(DATA_FIRST+p/4096)->data()+p%4096,n)); k+=n; }
      ++good;
      continue;
    }
    for (uint64_t k=0;k+8<=len;k+=8) { const uint64_t v=rng(); memcpy(b.bytes.data()+k,&v,8); }
    std::vector<Sector> old;
    const uint64_t first=pos/4096, last=(pos+len-1)/4096;
    for (uint64_t s=first;s<=last;++s) old.push_back(*model.at(DATA_FIRST+s));
    std::vector<Sector> now=old;
    memcpy(now[0].data()+pos%4096,b.bytes.data(),len);
    if (!pick(25)) {
      fault=Fault(1+pick(FaultCount-1)); faultAfter=pick(1+pick(12)); faulted=false;
      if (fault==ShortCopy) b.limit=int64_t(pick(len));
    }
    const Fault f=fault;
    const uint64_t asked=votes;
    const uint64_t done=io(b,pos);
    REQUIRE(votes==asked+1);
    const bool hit=f && (faulted || f==ShortCopy || !pending.empty());
    auto settle=[&](bool all) { // the range holds old or new sectors, all of them new after a success, and nothing else moved
      for (uint64_t s=first;s<=last;++s) {
        const Sector &m=*medium.at(DATA_FIRST+s);
        REQUIRE(m==now[s-first] || (!all && m==old[s-first]));
        *model.at(DATA_FIRST+s)=m;
      }
      if (!pick(64) || f) compareAll();
    };
    if (!hit || f==Slow) {
      if (done!=len) printf("fault %d after %u faulted %d done %llu of %llu\n",f,faultAfter,faulted,(unsigned long long)done,(unsigned long long)len);
      REQUIRE(done==len && !disk.failed && pending.empty());
      settle(true);
      ++good;
      fault=None;
      continue;
    }
    ++perFault[f];
    ++failed;
    // A client buffer that ends early in the sector path stops the disk object alone, before anything is sent, as it always has.
    const bool host=f!=ShortCopy || pongDataFailed;
    REQUIRE(done<len && disk.failed && !disk.armed && pongDataFailed>=host);
    REQUIRE(gHost.poisoned || f==ShortCopy || f==Ocs || f==Status || f==Reply); // the sector path halts Data alone after a clean refusal
    // Sectors reported as done are on the medium.
    for (uint64_t s=first;s<=last;++s) if ((s+1)*4096<=pos+done) REQUIRE(*medium.at(DATA_FIRST+s)==now[s-first]);
    settle(false);
    // Halted: nothing is sent any more, not even after the switch, and the memory of commands that are still out stays as it was.
    const uint64_t before=bells, silent=votes;
    static uint8_t kept[kDmaBytes]; memcpy(kept,view,kDmaBytes);
    IOMemoryDescriptor again; again.bytes.resize(8192);
    REQUIRE(!io(again,pos&~4095ULL) && (pong_ufs_write_select(1) || !host) && !pong_ufs_write_select(0) && !io(again,pos&~4095ULL));
    again.direction=kIODirectionIn; REQUIRE(!io(again,0));
    uint8_t *page=again.bytes.data();
    again.direction=kIODirectionOut;
    if (host) { IOLockLock(&gate); REQUIRE(!pong_data_sector(true,first,page) && !pong_data_extent(&again,0,first,2,2,0)); IOLockUnlock(&gate); }
    REQUIRE(bells==before && votes==silent && !memcmp(kept,view,kDmaBytes));
    // The controller may finish them much later. They still write their own data to their own sectors.
    fault=None; faulted=false;
    gHost.slots.takeAll();
    late+=pending.size();
    { std::lock_guard<std::recursive_mutex> l(wire); while (!pending.empty()) finish(pick(pending.size())); }
    gHost.slots.giveAll();
    settle(false);
    const unsigned w=pong_ufs_write(); (void)w;
    boot();
    pong_ufs_write_select(pick(9));
  }
  compareAll();
  char text[2048];
  REQUIRE(pong_ufs_format(text,sizeof text)<int(sizeof text));
  printf("PASS random seed %llu: %llu requests, %llu good, %llu with a fault, %llu unaligned, %llu commands (%llu writes, %llu sectors) in %llu doorbells, "
         "up to %u at once, up to %u sectors each, %llu finished after a timeout\n",(unsigned long long)seed,(unsigned long long)count,(unsigned long long)good,
         (unsigned long long)failed,(unsigned long long)unaligned,(unsigned long long)commands,(unsigned long long)writesSeen,(unsigned long long)sectorsWritten,
         (unsigned long long)bells,mostAtOnce,mostBlocks,(unsigned long long)late);
  printf("     WriteBooster: %llu readings and switches, %llu queries, %llu changes of a flag, %llu hosts stopped by a bad answer\n",
         (unsigned long long)queryCalls,(unsigned long long)queriesSeen,(unsigned long long)flagsMoved,(unsigned long long)queryStops);
  printf("     votes: %llu, one for each request; %llu doorbells of the read comparison without one\n",(unsigned long long)votes,(unsigned long long)unasked);
  printf("     faults hit:"); for (unsigned k=1;k<FaultCount;++k) printf(" %llu",(unsigned long long)perFault[k]); puts("");
  for (unsigned k=1;k<FaultCount;++k) if (count>=100000 && k!=Slow) REQUIRE(perFault[k]);
}

static void testBounds() {
  // A hung command with a clock that stands still ends by the number of polls. Largest text of the statistics fits.
  medium.reset(); model.reset(); boot();
  REQUIRE(!pong_ufs_write_select(8));
  fault=Hang; faultAfter=3; faulted=false; hurry=1; frozen=true;
  IOMemoryDescriptor b; b.bytes.resize(1<<20);
  REQUIRE(!io(b,0) && gHost.poisoned && pending.size()>=1);
  const uint32_t polls=gRootDiagnostic.polls;
  REQUIRE(polls==1000000);
  boot();
  memset(&ioTime,0x7f,sizeof ioTime); memset(&writeTime,0x7f,sizeof writeTime); memset(&survey,0x7f,sizeof survey);
  gRootDiagnostic.cap=~0U; status=gfsr=fsr=~0U;
  char text[2048];
  const int n=pong_ufs_format(text,sizeof text);
  REQUIRE(n>0 && n<int(sizeof text));
  survey.valid=255;
  boot();
  REQUIRE(!pong_ufs_write_select(8)); IOMemoryDescriptor c; c.bytes.resize(3<<20); REQUIRE(io(c,4096)==3<<20);
  pong_ufs_format(text,sizeof text);
  REQUIRE(strstr(text,"writeSlots=8 rtt=4 writeBatches=3 writeBytes=3145728 ") && strstr(text," writes=24 "));
  printf("PASS bounds: poll limit ends a wait without a clock, statistics at most %d bytes\n",n);
  // The switch needs a proven read depth, a healthy host and enough slots.
  boot();
  REQUIRE(pong_ufs_write_select(9)==EINVAL && pong_ufs_write_select(~0U)==EINVAL);
  comparing=true;
  REQUIRE(!pong_ufs_select(1) && pong_ufs_write_select(2)==EINVAL && !pong_ufs_write_select(1));
  REQUIRE(!pong_ufs_select(0) && pong_ufs_write_select(1)==EINVAL && !pong_ufs_write_select(0));
  comparing=false;
  boot(); ioTime.errors=1; REQUIRE(pong_ufs_write_select(1)==EIO && !pong_ufs_write_select(0));
  boot(); pongDataArmed=false; REQUIRE(pong_ufs_write_select(1)==EIO);
  boot(); native_owner_root_accepted=0; REQUIRE(pong_ufs_write_select(1)==EIO); native_owner_root_accepted=1;
  boot(); surveyReady=false; REQUIRE(pong_ufs_write_select(1)==EBUSY);
  boot(); gRootDiagnostic.cap=3; REQUIRE(pong_ufs_write_select(8)==EIO && !pong_ufs_write_select(4));
  boot(); REQUIRE(!pong_ufs_write_select(8)); native_owner_root_accepted=0; IOMemoryDescriptor d; d.bytes.resize(8192); const uint64_t before=bells;
  REQUIRE(!io(d,0) && bells==before); native_owner_root_accepted=1;
  puts("PASS switch: on after the read comparison, refused without health, root trust, survey, slots or read depth");
}

// A bit in the doorbell that belongs to nobody: whoever gets that command finds it before anything is sent, and the host stops. Requests with
// other commands go on, because a bit there is what a request of somebody else looks like.
static void testStray() {
  for (unsigned slot=0;slot<32;++slot) for (bool out : {false,true}) {
    medium.reset(); model.reset(); boot();
    REQUIRE(!pong_ufs_write_select(8));
    foreign=1U<<slot;
    const PongSlots::Grant g=gHost.slots.take(4,0); gHost.slots.give(g,0);
    IOMemoryDescriptor b; b.bytes.resize(8*65536); b.direction=out ? kIODirectionOut : kIODirectionIn;
    const uint64_t before=bells;
    const bool hit=g.mask()>>slot&1;
    REQUIRE((io(b,0)==b.bytes.size())==!hit && gHost.poisoned==hit && bells==before+!hit);
    REQUIRE(pong_ufs_wb_set(1)==EIO && gHost.poisoned && bells==before+!hit); // needs everything
  }
  puts("PASS stray: a command that is still out stops whoever would use it, before the doorbell");
}
// One wrong byte from any of the 32 commands in the comparison at the start: no batches at all, and the disk works as it did before them.
static void testCompare() {
  medium.reset(); model.reset();
  for (garble=0;garble<32;++garble) {
    boot();
    REQUIRE(ioTime.errors==1 && pong_ufs_write_select(1)==EIO);
    const uint64_t before=beside, slept=waitTime.sleeps;
    for (unsigned k=0;k<5;++k) diskWorks();
    REQUIRE(beside==before && waitTime.sleeps==slept && !pong_ufs_depth());
  }
  for (garble=0;garble<8;++garble) { // the same later, when the depth is changed
    const int bad=garble; garble=-1; boot(); garble=bad;
    comparing=true; REQUIRE(pong_ufs_select(8)==EIO); comparing=false;
    REQUIRE(!pong_ufs_depth() && !pong_ufs_write() && ioTime.errors==1);
    const uint64_t before=commands-bells;
    for (unsigned k=0;k<5;++k) diskWorks();
    REQUIRE(commands-bells==before); // one command for each doorbell
  }
  garble=-1;
  puts("PASS comparison: a wrong byte from any command, at the start or later, leaves the one-command path, which works");
}
// Interrupts that come late, never, or cannot be had at all: slower, but the same answers.
static void testInterrupts() {
  for (bool none : {false,true}) for (unsigned spin : {0U,20U,1000U}) {
    noInterrupt=none; medium.reset(); model.reset(); boot();
    REQUIRE(!pong_ufs_spin_select(spin) && pong_ufs_spin()==spin && pong_ufs_spin_select(1001)==EINVAL);
    const uint64_t slept=waitTime.sleeps, seen=interruptsSeen, late=waitTime.late, lost=missed;
    for (unsigned k=0;k<300;++k) diskWorks();
    REQUIRE(waitTime.late-late<=missed-lost); // only what the model has lost ends by the limit, everything else by the wakeup
    REQUIRE(none ? waitTime.sleeps==slept && interruptsSeen==seen : spin || (waitTime.sleeps>slept && interruptsSeen>seen));
  }
  noInterrupt=false; pong_ufs_spin_select(0);
  // Only what an urgent read sleeps counts as load, for the CPU that goes on with it.
  medium.reset(); model.reset(); boot();
  std::vector<uint8_t> out(64*4096);
  for (unsigned c=0;c<PongTurn::Classes;++c) for (cpuNow=0;cpuNow<8;++cpuNow) {
    uint64_t before[8], counted=0; memcpy(before,pong_disk_wait,sizeof before);
    const uint64_t slept=waitTime.sleeps, since=mach_absolute_time();
    for (unsigned k=0;k<20;++k) REQUIRE(!rootRead(SDA14_FIRST+k*64,64,out.data(),c));
    const uint64_t all=mach_absolute_time()-since;
    REQUIRE(waitTime.sleeps>slept);
    for (int k=0;k<8;++k) { counted+=pong_disk_wait[k]-before[k]; REQUIRE(k==cpuNow || pong_disk_wait[k]==before[k]); }
    REQUIRE(c==PongTurn::Urgent ? counted>all/4 && counted<=all : !counted);
    IOMemoryDescriptor b; b.bytes.resize(1<<16); b.direction=kIODirectionOut;
    REQUIRE(io(b,0,0)==b.bytes.size() && pong_disk_wait[cpuNow]==before[cpuNow]+counted);
  }
  cpuNow=0;
  char text[2048]; pong_ufs_format(text,sizeof text);
  printf("PASS interrupts: %llu sleeps, %llu interrupts, %llu lost, %llu ends found by the 1 ms limit\n",(unsigned long long)waitTime.sleeps,
         (unsigned long long)interruptsSeen,(unsigned long long)missed,(unsigned long long)waitTime.late);
}

static void testRest() {
  auto fresh=[&](LinkFault f,uint32_t time,uint32_t timer) {
    medium.reset(); model.reset(); boot();
    linkFault=f; wakeTime=time; restTimer=timer; uicSent=restWrites=0; timerDead=false; restMs=-1; wakeTuned=wakeTried=false;
  };
  auto works=[] { for (unsigned k=0;k<60;++k) diskWorks(); };
  fresh(LinkGood,3,0);
  gRootDiagnostic.cap&=~kAutoHibern8;
  REQUIRE(pong_ufs_rest_set(5)==ENOTSUP && !uicSent && !restWrites);
  gRootDiagnostic.cap|=kAutoHibern8;
  REQUIRE(pong_ufs_rest_set(-1)==EINVAL && pong_ufs_rest_set(1001)==EINVAL && pong_ufs_rest()==-1 && !restWrites);
  REQUIRE(!pong_ufs_rest_set(5) && restTimer==0xc05 && wakeTime==4 && uicSent==3 && pong_ufs_rest()==5);
  works();
  REQUIRE(!pong_ufs_rest_set(150) && restTimer==0xc96 && !pong_ufs_rest_set(1000) && restTimer==0xfe8 && wakeTime==4 && uicSent==3); // never twice
  works();
  REQUIRE(!pong_ufs_rest_set(0) && !restTimer && !pong_ufs_rest() && !pong_ufs_rest_set(5) && uicSent==3);
  char text[256]; REQUIRE(pong_ufs_rest_format(text,sizeof text)>0 && !strcmp(text,"after_ms=5 word=c05 slept=7 woke=7 tuned=1 is=0 fault=0"));
  fresh(LinkGood,3,0); REQUIRE(!pong_ufs_rest_set(0) && !uicSent && wakeTime==3); // off needs no preparation
  fresh(LinkGood,3,0xc96); REQUIRE(pong_ufs_rest_set(5)==EIO && !uicSent && restTimer==0xc96); works(); // the link may be asleep: no command to it
  for (unsigned f=LinkRefusesRead;f<LinkFaults;++f) {
    fresh(LinkFault(f),f==LinkZero ? 0 : f==LinkHuge ? 100 : 3,0);
    REQUIRE(pong_ufs_rest_set(5)==EIO && !restTimer && !restWrites && pong_ufs_rest()==-1);
    const uint32_t sent=uicSent;
    REQUIRE(sent<=3 && pong_ufs_rest_set(5)==EIO && uicSent==sent && !restWrites); // and never tried again
    if (f!=LinkBreaks) works(); // the disk goes on
  }
  fresh(LinkGood,3,0); timerDead=true;
  REQUIRE(pong_ufs_rest_set(5)==EIO && pong_ufs_rest()==-1); works();
  fresh(LinkGood,3,0); gHost.poisoned=true;
  REQUIRE(pong_ufs_rest_set(5)==EIO && !uicSent && !restWrites);
  fresh(LinkGood,3,0);
  printf("PASS rest: the switch, and %u ways its preparation fails\n",unsigned(LinkFaults)-1);
}

static void testThreads(unsigned seconds,bool switching) {
  medium.reset(); model.reset(); boot(); goodChip();
  REQUIRE(!pong_ufs_write_select(8));
  beside=0; mostAtOnce=0; slow=20;
  std::atomic<bool> stop{false}; std::atomic<uint64_t> n{0};
  std::vector<std::thread> all;
  for (unsigned t=0;t<4;++t) all.emplace_back([&,t] { // each its own part of the disk
    std::mt19937_64 r(t+1);
    std::vector<uint8_t> mine(uint64_t(WINDOW)*4096);
    for (unsigned i=0;i<WINDOW;++i) pattern(windows[t]+i,mine.data()+i*4096ULL);
    while (!stop) {
      const uint64_t len=512*(1+r()%(r()%2 ? 64 : 4096)), off=r()%((mine.size()-len)/512+1)*512;
      IOMemoryDescriptor b; b.bytes.resize(len); b.direction=r()%2 ? kIODirectionOut : kIODirectionIn;
      if (b.direction==kIODirectionOut) { for (auto &x : b.bytes) x=uint8_t(r()); memcpy(mine.data()+off,b.bytes.data(),len); }
      REQUIRE(io(b,(windows[t]-DATA_FIRST)*4096+off,r()%256)==len);
      if (b.direction==kIODirectionIn) REQUIRE(!memcmp(mine.data()+off,b.bytes.data(),len));
      ++n;
    }
  });
  for (unsigned t=0;t<4;++t) all.emplace_back([&,t] {
    std::mt19937_64 r(99+t); std::vector<uint8_t> out(1<<20), want(4096); char text[2048];
    while (!stop) {
      const uint64_t lba=SDA14_FIRST+r()%4000000, blocks=1+r()%(r()%2 ? 256 : 16), k=r()%blocks;
      REQUIRE(!rootRead(lba,uint32_t(blocks),out.data(),r()%PongTurn::Classes));
      pattern(lba+k,want.data());
      REQUIRE(!memcmp(out.data()+k*4096,want.data(),4096));
      const unsigned s[]={0,1,2,8}; if (switching && !t) REQUIRE(!pong_ufs_write_select(s[r()%4]));
      if (!(r()%16)) REQUIRE(!pong_ufs_spin_select(r()%50));
      REQUIRE(pong_ufs_format(text,sizeof text)>0);
    }
  });
  std::atomic<uint64_t> switches{0};
  if (switching) all.emplace_back([&] { // the switch in the middle of the load
    std::mt19937_64 r(77);
    while (!stop) {
      const int next=r()%2;
      REQUIRE(!switchBooster(next) && pong_ufs_wb()==next);
      const std::string text=readBooster();
      REQUIRE(has(text,next ? " en=1 flush=1 flushAsleep=1 " : " en=0 flush=0 flushAsleep=0 "));
      ++switches;
    }
  });
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  stop=true;
  for (auto &t : all) t.join();
  REQUIRE(!gHost.slots.busy && !gHost.slots.draining && !gHost.slots.solo.holder && !asleep && sleepers.empty() && pending.empty());
    printf("PASS threads: %llu requests of 4 clients beside 4 readers of the OS, up to %u commands at once, %llu doorbells beside others; %llu switches of WriteBooster, "
         "%llu of %llu queries while a request was under way\n",(unsigned long long)n,mostAtOnce,(unsigned long long)beside,(unsigned long long)switches,
         (unsigned long long)amidWrites,(unsigned long long)queriesSeen);
  if (switching) REQUIRE(switches>100 && amidWrites>1000); else REQUIRE(mostAtOnce>=24 && beside>n/2);
}

// The turns alone.
static void testTurn() {
  REQUIRE(PongTurn::of(0)==0 && PongTurn::of(63)==0 && PongTurn::of(127)==0 && PongTurn::of(128)==1 && PongTurn::of(191)==1 && PongTurn::of(192)==2 && PongTurn::of(255)==2);
  // Everybody waits, then the turn goes round: the most urgent first, and no class is passed over more than Patience times and once for the other.
  PongTurn t; REQUIRE(t.make());
  t.take(PongTurn::Background);
  const unsigned crowd[]={40,6,6}; std::vector<unsigned> order; std::vector<std::thread> all;
  for (unsigned c=0;c<PongTurn::Classes;++c) for (unsigned i=0;i<crowd[c];++i) all.emplace_back([&,c] { t.take(c); order.push_back(c); t.give(); });
  auto waiting=[&](unsigned c) { IOLockLock(t.lock); const unsigned n=t.waiting[c]; IOLockUnlock(t.lock); return n; };
  for (unsigned c=0;c<PongTurn::Classes;++c) while (waiting(c)!=crowd[c]) std::this_thread::yield();
  { std::lock_guard<std::mutex> b(bed); for (unsigned c=0;c<PongTurn::Classes;++c) REQUIRE(lent[&t.waiting[c]]==current_thread()); }
  t.give();
  for (auto &a : all) a.join();
  REQUIRE(order.size()==52 && !t.holder && sleepers.empty());
  for (unsigned i=0;i<PongTurn::Patience;++i) REQUIRE(order[i]==PongTurn::Urgent);
  unsigned gap[PongTurn::Classes]={}, left[]={crowd[0],crowd[1],crowd[2]}, worst=0;
  for (unsigned c : order) { --left[c]; for (unsigned k=0;k<PongTurn::Classes;++k) { gap[k]=k==c || !left[k] ? 0 : gap[k]+1; worst=std::max(worst,gap[k]); } }
  REQUIRE(worst<=PongTurn::Patience+1);
  // Many at once: one holder at a time, nobody is left asleep, and whoever sleeps lends to the holder.
  uint64_t count=0; all.clear();
  for (unsigned i=0;i<12;++i) all.emplace_back([&,i] {
    std::mt19937 r(i);
    for (unsigned n=0;n<4000;++n) {
      t.take(r()%PongTurn::Classes);
      ++count;
      if (!(r()%8)) {
        IOLockLock(t.lock);
        { std::lock_guard<std::mutex> b(bed); for (unsigned c=0;c<PongTurn::Classes;++c) if (t.waiting[c]) REQUIRE(lent[&t.waiting[c]]==current_thread()); }
        IOLockUnlock(t.lock);
      }
      t.give();
    }
  });
  for (auto &a : all) a.join();
  REQUIRE(count==48000 && !t.holder && sleepers.empty());
  for (unsigned c=0;c<PongTurn::Classes;++c) REQUIRE(!t.waiting[c]);
  printf("PASS turns: urgent first, nobody passed over more than %u times, 48000 turns of 12 threads\n",worst);
}

// The commands alone.
static void testSlots() {
  // Alone, everybody gets what they ask for up to their limit, at every depth. Small ones come from the end.
  for (unsigned depth : {1U,2U,3U,8U,31U,32U}) for (unsigned c=0;c<3;++c) for (unsigned want=1;want<=16;++want) {
    PongSlots s; REQUIRE(s.make()); s.deepen(depth);
    const unsigned pairs=(depth+1)/2, half=std::max(1U,pairs/2), most=!c ? pairs : c==1 ? half : pairs>3 ? pairs/4 : half;
    const PongSlots::Grant g=s.take(want,c);
    REQUIRE(g.pairs==std::min(want,most) && g.slots==std::min(2*g.pairs,depth) && (g.pairs>1 || g.first==0 || g.first==pairs-1));
    s.give(g,c); REQUIRE(!s.busy && !s.used[c]);
  }
  { PongSlots s; REQUIRE(s.make()); REQUIRE(!s.take(5,0).pairs && !s.waits); } // depth 0: nothing, without a wait
  // Work that is not urgent never leaves the urgent without a command, however much there is of it.
  PongSlots s; REQUIRE(s.make()); s.deepen(32);
  std::vector<PongSlots::Grant> low, back;
  for (unsigned k=0;k<2;++k) back.push_back(s.take(2,2));
  for (unsigned k=0;k<2;++k) low.push_back(s.take(2,1));
  REQUIRE(s.used[1]==4 && s.used[2]==4);
  std::atomic<unsigned> in{0}; std::vector<std::thread> all;
  for (unsigned c=1;c<3;++c) for (unsigned k=0;k<5;++k) all.emplace_back([&,c] { const auto g=s.take(2,c); REQUIRE(g.pairs); ++in; s.give(g,c); });
  auto count=[&] { IOLockLock(s.lock); unsigned n=0; for (auto *h : s.head) for (;h;h=h->next) ++n; IOLockUnlock(s.lock); return n; };
  while (count()!=10) std::this_thread::yield();
  for (unsigned want : {1U,4U,8U,16U}) { const auto g=s.take(want,0); REQUIRE(g.pairs==std::min(want,8U) && !in); s.give(g,0); }
  { // A waiter lends to the least urgent owner. That one is this thread here.
    IOLockLock(s.lock); std::lock_guard<std::mutex> b(bed);
    for (auto *h : s.head) for (;h;h=h->next) REQUIRE(lent[h]==current_thread() && h->to==current_thread());
    s.lock->held=false; s.lock->by=nullptr; s.lock->m.unlock(); }
  for (auto &g : low) s.give(g,1);
  for (auto &g : back) s.give(g,2);
  for (auto &a : all) a.join();
  REQUIRE(in==10 && !s.busy); all.clear();
  // Everything at once: no pair has two owners, the limits hold, everything means everything, nobody is forgotten, and whoever waits for
  // everything lends to an owner.
  std::array<std::atomic<int>,16> has{}; std::atomic<int> whole{0}, held[3]={}; std::atomic<uint64_t> grants{0};
  for (unsigned t=0;t<16;++t) all.emplace_back([&,t] {
    std::mt19937 r(t);
    for (unsigned n=0;n<4000;++n) {
      const unsigned c=r()%3;
      if (!(r()%40)) { s.takeAll(c); REQUIRE(++whole==1); for (auto &h : has) REQUIRE(!h); if (!(r()%4)) s.deepen((const unsigned[]){1,8,32}[r()%3]); --whole; s.giveAll(); continue; }
      const auto g=s.take(1+r()%16,c);
      REQUIRE(g.pairs && !whole && g.first+g.pairs<=16 && g.slots && g.slots<=2*g.pairs);
      held[c]+=g.pairs; REQUIRE(held[1]+held[2]<=8 && held[2]<=4);
      for (unsigned p=0;p<g.pairs;++p) REQUIRE(++has[g.first+p]==1);
      if (r()%2) std::this_thread::yield();
      { // whoever sleeps lends to somebody who has something, or to the one who takes everything
        IOLockLock(s.lock);
        { std::lock_guard<std::mutex> b(bed);
          auto owns=[&](thread_t o) { for (unsigned p=0;p<16;++p) if (s.busy>>p&1 && s.owner[p]==o) return true; return false; };
          for (thread_t x : sleepers) if (x->event==&s.draining) REQUIRE(owns(lent[&s.draining]));
          for (auto *h : s.head) for (;h;h=h->next) REQUIRE(lent[h]==h->to && (h->to==s.whole || owns(h->to)) && (!s.draining || h->to==s.whole)); }
        IOLockUnlock(s.lock);
      }
      for (unsigned p=0;p<g.pairs;++p) --has[g.first+p];
      held[c]-=g.pairs;
      s.give(g,c); ++grants;
    }
  });
  for (auto &a : all) a.join();
  REQUIRE(!s.busy && !s.draining && !s.solo.holder && sleepers.empty() && !count());
  for (unsigned c=0;c<3;++c) REQUIRE(!s.used[c] && !s.head[c] && !s.tail[c]);
  printf("PASS commands: %llu grants to 16 threads, %llu of them after a wait, no pair twice, urgent ones always found some\n",(unsigned long long)grants,(unsigned long long)s.waits);
}

int main(int argc,char **argv) {
  setvbuf(stdout,nullptr,_IOLBF,0);
  const std::string what=argc>1 ? argv[1] : "";
  if (what=="turn") { testTurn(); testSlots(); return 0; }
  if (what=="gate") { testGate(); medium.reset(); model.reset(); testDescriptors(); testBounds(); testStray(); testCompare(); testInterrupts(); }
  else if (what=="rest") testRest();
  else if (what=="query" && argc==2) testQuery();
  else if (what=="query" && argc==4) { rng.seed(atoi(argv[2])); medium.reset(); model.reset(); testQueryFaults(unsigned(atoi(argv[2])),unsigned(atoi(argv[3]))); }
  else if (what=="run" && argc==4) testRandom(strtoull(argv[2],nullptr,10),strtoull(argv[3],nullptr,10));
  else if (what=="threads" && argc==3) { testThreads(unsigned(atoi(argv[2])),false); testThreads(unsigned(atoi(argv[2])),true); }
  else return 2;
  return 0;
}
