// SPDX-License-Identifier: BSD-2-Clause-Patent
// One worker after platform takeover. A manual first step takes over
// the pending desktop wait. No hardware operations run on a sysctl thread.
#pragma once
#include "../PongMode.h"
#include "Berlin.h"
#include "TouchReports.h"
#include "Inject.h"
static_assert(Berlin::Width==PongMode::PanelW && Berlin::Height==PongMode::PanelH);

extern "C" volatile uint32_t native_legacy_stage, pong_display_copies, pong_display_transfers;
extern "C" int pong_metal_pid;
extern "C" int get_system_inshutdown(void);
extern "C" void pong_smp_line(const char *);
namespace PongTouch {
using PongUsb::nowMs;
enum Step : unsigned {
  Inspect=1, Cancelling=16, Survey=65, EventProof=193, RouteCheck=194,
  Prepare=201, CheckLive=202, PlanPayload=204, MapPayload=205, DmaVersion=206, HidInput=207,
  Continuous=208, DesktopWait=210, AwaitCheck=211, AwaitPlan=212, Retiring=213, AwaitMap=214, AwaitPost=215, StartingInput=216, WaitingHid=217, FirstRead=218
};
enum Stage : unsigned { Fresh, Inspected, Idle, Planned, Finished };
static Stage stage;
static unsigned state;
static bool halted, unwindable, rejected;
static bool automatic, resetting;
static bool inputReady;
// A deadline and its step are published together. USB only observes,
// even if a single synchronous MMIO or IOKit call never returns. It
// cannot stop, replace or release the thread that owns the hardware.
// Bits 63:16 are uptime ms, bit 15 is the log latch and the low
// 15 bits name the step. lastResult survives release of the raw state.
static uint64_t deadline;
static unsigned lastResult;
static unsigned phase;
static bool preflight, retryable, timedOut;
static unsigned rawState() { return __atomic_load_n(&state,__ATOMIC_ACQUIRE); }
static void armDeadline(unsigned step, unsigned ms) {
  phase=step;
  uint64_t token=ms ? ((nowMs()+ms)<<16)|step : 0;
  __atomic_store_n(&deadline,token,__ATOMIC_RELEASE);
}
static bool overdue(uint64_t token,uint64_t now) {
  return token && now >= (token>>16);
}
static void checkDeadline(uint64_t now) {
  uint64_t token=__atomic_load_n(&deadline,__ATOMIC_ACQUIRE);
  if (overdue(token,now) && !(token&0x8000) &&
      __atomic_compare_exchange_n(&deadline,&token,token|0x8000,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
    IOLog("pong-touch: timeout step=%u owner still active, no takeover\n",unsigned(token&0x7fff));
}
// Only the owner decides whether to stop. No USB reads of driver
// state except the atomic deadline, even during teardown.
static bool expired() {
  uint64_t token=__atomic_load_n(&deadline,__ATOMIC_ACQUIRE);
  if (token && overdue(token,nowMs())) {
    checkDeadline(nowMs());
    timedOut=true;
  }
  return timedOut;
}
static bool shuttingDown() {
  return __atomic_load_n(&resetting,__ATOMIC_ACQUIRE) || get_system_inshutdown();
}
static bool cancelled() {
  return rawState()==Cancelling || shuttingDown() || (automatic && !preflight && expired());
}
static bool continuous() {
  return __atomic_load_n(&state,__ATOMIC_ACQUIRE)==Continuous;
}
static bool advance(unsigned from, unsigned to) {
  return __atomic_compare_exchange_n(&state,&from,to,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}
// vc-text=0 routes console_write_unbuffered straight to pong_ramlog_puts.
// The PNG2 replicas are Device mappings. DSB SY completes the writes to
// the ring and its cursors without waiting for a console drain or USB.
// One worker. Only discovery and the one-shot worker pay the cost of these breadcrumbs.
extern "C" void console_write_unbuffered(char);
static bool tracing, polling;
static unsigned column;
static void syncText(const char *s) {
  while (*s) console_write_unbuffered(*s++);
  __builtin_arm_dsb(15);
}
static void note(const char *fmt, ...) __attribute__((format(printf,1,2)));
static void note(const char *fmt, ...) {
  char line[196];
  va_list args;
  va_start(args,fmt);
  vsnprintf(line,sizeof line,fmt,args);
  va_end(args);
  if (!tracing && !automatic) { IOLog("%s",line); return; }
  if (column) { syncText("\n"); column = 0; }
  syncText(line);
}
// Lowercase = read, uppercase = store. A single digit marks each
// fixed GCC guard read. Keep poll traces compact and line bounded.
static void before(char unit, unsigned off, uint64_t value = 0) {
  if (!tracing || polling) return;
  if (column >= 80) { syncText("\n"); column = 0; }
  char buf[32];
  if (unit=='Q')
    column += unsigned(snprintf(buf,sizeof buf,"!Q%x=%016llx ",off,(unsigned long long)value));
  else if (unit >= 'A' && unit <= 'Z')
    column += unsigned(snprintf(buf,sizeof buf,"!%c%x=%08x ",unit,off,unsigned(value)));
  else
    column += unsigned(snprintf(buf,sizeof buf,"!%c%x ",unit,off));
  syncText(buf);
}
static bool fault(const char *why) {
  if (!halted) note("pong-touch: interlock %s, no more MMIO this boot\n",why);
  halted = true;
  return false;
}
// Only the one-shot worker has an unwind scope. A comparison failure
// ends forward progress. A hardware fault also forbids cleanup MMIO.
static bool block(const char *why) {
  if (!unwindable || halted) return fault(why);
  note("pong-touch: interlock %s, release required\n",why);
  rejected = true;
  return false;
}
// Only transient resource shortages before claim() can take this
// path. Ownership, identity, clock and bus faults stay terminal.
static bool unavailable(const char *why) {
  if (!preflight || halted) return block(why);
  note("pong-touch: preflight unavailable %s\n",why);
  retryable=true;
  return false;
}
// Keep one worker and one unwind scope. Session confirmation only
// advances an already published wait state. Timeout and cancel race
// with the same CAS. Never hold a sysctl lock while waiting for input.
static bool confirmed(unsigned value, unsigned request) {
  return value==request || (request==DmaVersion && (value==HidInput || value==Continuous));
}
static bool waitFor(unsigned current, unsigned waiting, unsigned request) {
  // Only the manual path publishes a writable pause. Auto must pass
  // the identical readbacks, in order, before every transition.
  if (automatic) {
    unsigned next=waiting==AwaitPost ? Continuous : request;
    if (cancelled() || !advance(current,next)) return false;
    armDeadline(next,10000);
    note("pong-touch: auto check=%u next=%u\n",waiting,next);
    return true;
  }
  if (!advance(current,waiting)) return false;
  if (waiting==AwaitPost) note("pong-touch: choose 206 diagnostic or 207 HID for 60s or 208 continuous\n");
  note("pong-touch: paused state=%u next=%u timeout=60s, 0 cancels\n",waiting,request);
  uint64_t start=nowMs();
  for (unsigned i=0; i<3000 && nowMs()-start<60000; ++i) {
    unsigned v=__atomic_load_n(&state,__ATOMIC_ACQUIRE);
    if (v!=waiting) return confirmed(v,request);
    if (shuttingDown()) return false;
    IOSleep(20);
  }
  if (!__atomic_compare_exchange_n(&state,&waiting,unsigned(Cancelling),false,
                                   __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return confirmed(waiting,request);
  note("pong-touch: confirmation timed out, releasing\n");
  return false;
}
#include "TouchPower.h"
#include "Spi4.h"

static void printable(char *to, const uint8_t *from, unsigned size) {
  for (unsigned i = 0; i < size; ++i)
    to[i] = from[i] >= 32 && from[i] < 127 ? char(from[i]) : '.';
  to[size] = 0;
}

static void showVersion(const uint8_t *v) {
  char rom[7], patch[9];
  printable(rom, v, 6);
  printable(patch, v + 10, 8);
  note("pong-touch: Berlin ROM=%s patch=%s fw=%02x.%02x.%02x.%02x sensor=%u checksum=%04x OK\n",
        rom, patch, v[18], v[19], v[20], v[21], v[23], Berlin::le16(v+26));
}

static bool allowed(unsigned step) {
  switch (step) {
    case Inspect: return stage==Fresh;
    case Survey: return stage==Inspected;
    case RouteCheck:
    case EventProof: return stage==Idle;
    case Prepare: return stage==Planned;
    default: return false;
  }
}
static Stage run(unsigned step) {
  if (cancelled() || !Spi4::acquire()) return Finished;
  auto mode = Spi4::inspect();
  if (halted || cancelled()) return Finished;
  if (mode!=Spi4::GpiOnly) { block("GPI-only handoff required"); return Finished; }
  if (step==Inspect) {
    Spi4::initial=mode;
    note("pong-touch: touch16 handoff GPI only, next survey 65\n");
    return Inspected;
  }
  if (step==Survey) {
    if (!Spi4::Gpi::survey(true) || !Spi4::Gpi::survey(false)) return Finished;
    note("pong-touch: AP survey OK, no commands or SMMU, next=194\n");
    return Idle;
  }
  if (step==EventProof) { Spi4::Gpi::prove(); return Finished; }
  if (step==RouteCheck) return Spi4::Gpi::plan() ? Planned : Finished;
  if (step==Prepare) {
    uint8_t version[28] = {};
    if (Spi4::Gpi::once(version)) {
      if (Berlin::versionValid(version)) showVersion(version);
      else note("pong-touch: DMA version invalid first=%08x sum=%04x stored=%04x, end\n",
                Berlin::le32(version),Berlin::sum16(version,26),Berlin::le16(version+26));
    }
  }
  return Finished;
}

// Read the existing display counters and XNU WindowServer exec/exit
// observer. One second for a WindowServer that quits at once or for a
// manual run; a change of PID or loss of readiness starts it again.
static unsigned desktop() {
  int pid=0;
  uint64_t since=0;
  if (rawState()!=DesktopWait) return rawState();
  for (unsigned i=0; i<480 && !expired(); ++i) {
    unsigned step=rawState();
    if (step!=DesktopWait || shuttingDown()) return step;
    int current=__atomic_load_n(&pong_metal_pid,__ATOMIC_ACQUIRE);
    if (current<=0 || __atomic_load_n(&native_legacy_stage,__ATOMIC_ACQUIRE)!=10 ||
        !__atomic_load_n(&pong_display_copies,__ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&pong_display_transfers,__ATOMIC_ACQUIRE)) {
      pid=0;
    } else if (pid!=current) {
      pid=current;
      since=nowMs();
      note("pong-touch: NativeLegacyDisplay ready WindowServer=%d, auto in 1s, 1 manual or 0 hold\n",pid);
    } else if (nowMs()-since>=1000 && advance(DesktopWait,Inspect)) {
      automatic=true;
      note("pong-touch: auto start WindowServer=%d step=1\n",pid);
      return Inspect;
    }
    IOSleep(250);
  }
  // A manual claimant at the deadline owns the transition if it won.
  if (!advance(DesktopWait,Cancelling)) return rawState();
  note("pong-touch: desktop timeout step=210, manual only\n");
  __atomic_store_n(&lastResult,2000u+DesktopWait,__ATOMIC_RELEASE);
  return Cancelling;
}

static void worker(void *, wait_result_t) {
  __atomic_store_n(&lastResult,0u,__ATOMIC_RELEASE);
  for (unsigned attempt=1; attempt<=2; ++attempt) {
    automatic=preflight=retryable=timedOut=false;
    unsigned step=desktop();
    armDeadline(0,0);
    timedOut=false;
    // The same worker re-enters desktop() for one clean retry. No
    // outstanding claim, pending command, S1 store or DMA is replayed.
    while (!cancelled() && allowed(step)) {
      tracing = step==RouteCheck || step==Prepare;
      preflight=automatic;
      if (automatic) armDeadline(step,10000);
      Stage next=run(step);
      if (!halted) Spi4::release();
      if (preflight && expired()) retryable=true;
      stage = halted || cancelled() ? Finished : next;
      if (!automatic || retryable || stage==Finished) break;
      unsigned following=stage==Inspected ? Survey : stage==Idle ? RouteCheck : Prepare;
      if (!advance(step,following)) break;
      step=following;
    }
    if (!automatic) break;
    tracing=false;
    if (preflight && retryable && !halted && !Spi4::raised && !Spi4::admitted &&
        !Spi4::Gpi::exclusive && !Spi4::Gpi::owner && !unwindable) {
      stage=Fresh;
      Spi4::initial=Spi4::Unknown;
      if (attempt==1 && !shuttingDown() && advance(step,DesktopWait)) {
        unsigned failedStep=phase;
        armDeadline(DesktopWait,120000);
        note("pong-touch: retry step=%u timeout=%u, recheck desktop\n",failedStep,unsigned(timedOut));
        continue;
      }
    }
    if (rawState()!=Cancelling && !shuttingDown()) {
      expired();
      unsigned result=(timedOut ? 2000u : 1000u)+phase;
      __atomic_store_n(&lastResult,result,__ATOMIC_RELEASE);
      IOLog("pong-touch: auto failed step=%u attempt=%u timeout=%u halted=%u status=%u\n",
            phase,attempt,unsigned(timedOut),unsigned(halted),result);
    }
    break;
  }
  armDeadline(0,0);
  automatic=preflight=false;
  note("pong-touch: worker finished cancel=%u blocked=%u\n",unsigned(cancelled()),unsigned(halted));
  tracing = false;
  __atomic_store_n(&state,0u,__ATOMIC_RELEASE);
  thread_terminate(current_thread());
}
// Called once after USB owns its permanent mappings and before it
// accepts commands. Failure leaves the manual entry point available.
static void bootWorker() {
  if (shuttingDown() || !advance(0,DesktopWait)) return;
  thread_t thread=nullptr;
  armDeadline(DesktopWait,120000);
  if (kernel_thread_start(worker,nullptr,&thread)==KERN_SUCCESS) thread_deallocate(thread);
  else {
    armDeadline(0,0);
    __atomic_store_n(&lastResult,1000u+DesktopWait,__ATOMIC_RELEASE);
    __atomic_store_n(&state,0u,__ATOMIC_RELEASE);
    IOLog("pong-touch: auto worker unavailable, manual only\n");
  }
}

// USB reset goes straight to PSCI without BSD shutdown. Give the worker
// time to lift and retire, without making an emergency reset unbounded.
static void beforeReset() {
  __atomic_store_n(&resetting,true,__ATOMIC_RELEASE);
  for (unsigned i=0; i<150 && __atomic_load_n(&state,__ATOMIC_ACQUIRE); ++i) IOSleep(10);
}
} // namespace PongTouch

extern "C" void pong_touch_before_reset(void) {PongTouch::beforeReset();}   // Sleep/PongPower.c
extern "C" unsigned pong_touch_state(void) {
  using namespace PongTouch;
  unsigned v=rawState();
  if (!v) return __atomic_load_n(&lastResult,__ATOMIC_ACQUIRE);
  if (v==Cancelling) return v;
  uint64_t token=__atomic_load_n(&deadline,__ATOMIC_ACQUIRE);
  if (token && overdue(token,nowMs())) return 2000u+unsigned(token&0x7fff);
  // Internally 208 authorizes power-up. Externally defer 208 until a
  // registered HID service and a real, valid event-window read.
  if (v==Continuous && !__atomic_load_n(&inputReady,__ATOMIC_ACQUIRE)) return StartingInput;
  return v;
}
extern "C" bool pong_touch_input_ready(void) {
  return __atomic_load_n(&PongTouch::inputReady,__ATOMIC_ACQUIRE) &&
         PongTouch::continuous() && !PongTouch::shuttingDown();
}
extern "C" int pong_touch_request(unsigned step) {
  using namespace PongTouch;
  unsigned previous = rawState();
  if (!step) {
    for (unsigned i=0; i<32; ++i) {
      if (!previous || previous==Cancelling ||
          __atomic_compare_exchange_n(&state,&previous,unsigned(Cancelling),false,
                                      __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return 0;
    }
    return EBUSY;
  }
  if (shuttingDown()) return EBUSY;
  if (step==Inspect && previous==DesktopWait)
    return advance(DesktopWait,Inspect) ? 0 : EBUSY;
  if (step==CheckLive || step==PlanPayload || step==MapPayload || step==DmaVersion || step==HidInput || step==Continuous) {
    unsigned expected=step==CheckLive ? AwaitCheck : step==PlanPayload ? AwaitPlan :
                      step==MapPayload ? AwaitMap : AwaitPost;
    if (previous!=expected) return previous ? EBUSY : halted ? EIO : EINVAL;
    return __atomic_compare_exchange_n(&state,&expected,step,false,
                                        __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) ? 0 : EBUSY;
  }
  // A caller cannot synthesize the worker's waiting or cancel states.
  if ((step>=DesktopWait && step<=FirstRead) || step==Cancelling) return EINVAL;
  if (step>=1000) return EINVAL; // read-only failure codes
  if (previous || !__atomic_compare_exchange_n(&state,&previous,step,false,
                                               __ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return EBUSY;
  thread_t thread = nullptr;
  int error = 0;
  if (halted) error = EIO;
  else if (!allowed(step)) error = EINVAL;
  else if (kernel_thread_start(worker,nullptr,&thread) != KERN_SUCCESS) error = EAGAIN;
  if (error) {
    __atomic_store_n(&state,0u,__ATOMIC_RELEASE);
    return error;
  }
  thread_deallocate(thread);
  return 0;
}
