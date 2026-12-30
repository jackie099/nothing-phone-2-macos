// SPDX-License-Identifier: BSD-2-Clause-Patent
// package/Usb/PongUsbRest.h with made-up hardware: when does the port rest, does it always come back, and does nobody touch the controller
// while its clocks are off. On the phone that would stop everything.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
static uint64_t clockMs = 1000;
static int wrong;
static std::string now_testing, steps, failing;
static void bad(const char *what) { printf("WRONG: %s: %s (%s)\n", now_testing.c_str(), what, steps.c_str()); ++wrong; }
static void IOLog(const char *, ...) {}
static uint64_t nowMs() { return clockMs; }
static void IOSleep(unsigned ms) { clockMs += ms; }
static unsigned waited;
static void IODelay(unsigned us) { waited += us; }
constexpr unsigned kGccMaster = 0x49018, kGccSleep = 0x49020, kGccUtmi = 0x49024, kGccCfgNocAxi = 0x49084, kGccAggreAxi = 0x49088, kQs = 0;
#define DWC3_GUSB2PHYCFG(n) 0xc200u
#define DWC3_GUSB2PHYCFG_SUSPHY 0x40u
constexpr unsigned DWC3_DSTS = 0xc70c;
static unsigned stuck; // a clock that never starts
static struct Gcc {
  bool on[5] = {true, true, true, true, true};
  unsigned since[5] = {};
  static unsigned at(unsigned o) {
    const unsigned all[] = {kGccMaster, kGccCfgNocAxi, kGccAggreAxi, kGccSleep, kGccUtmi};
    for (unsigned i = 0; i < 5; ++i) if (all[i] == o) return i;
    printf("WRONG: other clock %x\n", o); exit(1);
  }
  uint32_t r(unsigned o) { // running 30 us after it was switched on
    const unsigned i = at(o);
    return 0x20000000u | on[i] | (!on[i] || o == stuck || waited - since[i] < 30 ? 0x80000000u : 0);
  }
  void w(unsigned o, uint32_t v) {
    const unsigned i = at(o);
    if ((v & 0x20000000u) == 0 || (v & 0x5ffffffeu & ~0x20000000u)) bad("other bits of a clock changed");
    if ((v & 1) && !on[i]) since[i] = waited;
    on[i] = v & 1;
  }
  bool all() { for (bool x : on) if (!x) return false; return true; }
  bool none() { for (bool x : on) if (x) return false; return true; }
} gcc;
static bool cbcrOn(uint32_t v) { return (v & 1) && !(v & 0x80000000u); }
static bool votedOn(uint32_t v) { return cbcrOn(v); }
static unsigned link = 3;
static uint32_t phy = 0x102400;
struct Block {
  uint32_t r(unsigned o) { touch(); return o == DWC3_DSTS ? link << 18 : o == 0xc200 ? phy : 0; }
  void w(unsigned o, uint32_t v) { touch(); if (o == 0xc200) phy = v; else bad("another register written"); }
  static void touch() { if (!gcc.all()) { bad("the controller touched without a clock: the phone hangs"); exit(1); } }
} core, qscratch;
static bool hostArmed, failed, irq = true, running = true;
static uint64_t resetAt;
static bool fail(const char *) { failed = true; return false; }
static bool step(const char *name) { steps += std::string(name) + " "; return failing != name; }
static bool stopDevice() { Block::touch(); if (irq) bad("the interrupt is still open"); if (!step("stop")) return false; running = false; return true; }
static bool deviceAgain() { Block::touch(); if (!step("device")) return false; phy &= ~0x40u; running = true; return true; }
static void pong_usbirq_close() { irq = false; }
static void pong_usbirq_again() { if (!running) bad("interrupt before the controller"); irq = true; }
static int cable = 1;
static unsigned answers = ~0u - 3, test; // the count passes zero in between
static bool automatic = true;
static int pong_usb_cable_seen(unsigned *n) { *n = answers; return cable; }
static unsigned pong_usb_rest_asked(bool *a) { *a = automatic; return test; }
static unsigned told, times;
static uint64_t ms;
static void pong_usb_rest_report(unsigned d, unsigned n, uint64_t t) { told = d; times = n; ms = t; }
#include "PongUsbRest.h"

static bool rests;
static void run(unsigned rounds) { for (unsigned i = 0; i < rounds; ++i) { clockMs += 50; rests = Rest::round(); } }
static void answer(int c, unsigned n = 1) { while (n--) { cable = c; ++answers; run(100); } }
static void expect(const char *what, unsigned depth, const char *done) {
  now_testing = what;
  if (rests != (depth != 0) || told != depth || steps != done) bad("not as expected");
  if (depth == 2 ? !gcc.none() : !gcc.all()) bad("clocks");
  if (irq != !depth || running != !depth) bad("interrupt or controller");
  if (failed) bad("failed");
  steps.clear();
}
int main() {
  answer(1, 5); expect("a cable", 0, "");
  answer(0); expect("one answer without", 0, "");
  run(5000); expect("the same answer for long", 0, "");
  answer(1); answer(0); answer(1); answer(0); expect("a loose plug", 0, "");
  link = 0; answer(0, 5); expect("no cable, but somebody talks", 0, "");
  link = 3; run(1); run(1); expect("now nobody does", 2, "stop ");
  if (!(phy & 0x40)) bad("the transceiver may not suspend");
  run(100000); expect("it goes on", 2, "");
  if (ms < 4900000 || times != 1) bad("time or count");
  answer(1); expect("plugged in", 0, "device ");
  if (phy & 0x40) bad("the transceiver may still suspend");
  answer(0, 2); expect("pulled out again", 2, "stop ");
  answer(-1); expect("the charger firmware is gone", 0, "device ");
  answer(-1, 5); answer(0); expect("and back", 0, "");
  answer(0); expect("without a cable", 2, "stop ");
  automatic = false; run(2); expect("switched off", 0, "device ");
  answer(0, 9); expect("stays off", 0, "");
  answer(1); test = 1; run(2); expect("test 1 with a cable", 1, "stop ");
  test = 0; run(2); expect("test 1 is over", 0, "device ");
  test = 2; run(2); expect("test 2 with a cable", 2, "stop ");
  automatic = true; test = 0; run(2); expect("test 2 is over", 0, "device ");
  hostArmed = true; answer(0, 5); expect("the port may be a host", 0, ""); hostArmed = false; answer(1);
  resetAt = 5; answer(0, 5); expect("a restart is under way", 0, ""); resetAt = 0; answer(1); steps.clear();
  now_testing = "the controller does not stop"; failing = "stop"; answer(0, 2);
  if (!failed || rests || Rest::depth || !gcc.all()) bad("not as expected");
  failed = false; running = true; irq = true; failing.clear(); steps.clear(); answer(1); answer(0, 2);
  now_testing = "the device does not start again"; failing = "device"; answer(1);
  if (!failed || rests || Rest::depth || !gcc.all()) bad("not as expected");
  failed = false; running = true; irq = true; failing.clear(); steps.clear(); answer(1); answer(0, 2);
  now_testing = "a clock does not start"; stuck = kGccCfgNocAxi; answer(1); answer(1, 50);
  if (failed || !rests || running) bad("not as expected");
  if (!wrong) printf("the port rests only without a cable, comes back, and nobody touches it without a clock\n");
  return wrong != 0;
}
