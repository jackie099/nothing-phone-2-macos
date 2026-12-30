// SPDX-License-Identifier: BSD-2-Clause-Patent
// The USB port at rest. Included by PongUsb.cpp inside namespace PongUsb, one thread: pollDevice().
//
// Without a cable nobody needs the port, but the controller, its clocks (200 MHz) and the transceiver would run on for ever. As Linux does
// (dwc3_gadget_suspend, dwc3_qcom_suspend), the controller stops, the transceiver may suspend, and then the clocks go off. The power domain
// stays on, so the registers keep what they hold. While the clocks are off no register of the controller may be read: only this
// thread does that, and the interrupt is closed.
//
// kern.pong_usb_rest and kern.pong_usb_rest_status, see Adsp/PongUsbRole.c.
namespace Rest {
enum : unsigned { Works, Stopped, NoClock };
constexpr unsigned kClocks[] = {kGccMaster, kGccCfgNocAxi, kGccAggreAxi, kGccSleep, kGccUtmi}; // on in this order, off from the end
static unsigned depth;    // what is off now
static unsigned count;
static uint64_t began, total;
static unsigned answer, gone; // the charger firmware's last answer that was counted; how many in a row have said: no cable
static bool lost;         // a clock did not come back: nothing may be touched any more

static bool clocks(bool on) {
  const unsigned n = sizeof kClocks / sizeof kClocks[0];
  for (unsigned i = 0; i < n; ++i) {
    const unsigned reg = kClocks[on ? i : n - 1 - i];
    gcc.w(reg, on ? gcc.r(reg) | 1u : gcc.r(reg) & ~1u);
    if (!on) { IODelay(10); continue; }
    unsigned tries = 0;
    while (!(reg == kGccCfgNocAxi || reg == kGccAggreAxi ? votedOn(gcc.r(reg)) : cbcrOn(gcc.r(reg)))) {
      if (++tries > 200) { IOLog("PongUSB: clock %x does not start: %x\n", reg, gcc.r(reg)); return false; }
      IODelay(10);
    }
  }
  return true;
}
static bool enter(unsigned how) {
  pong_usbirq_close();
  if (!stopDevice()) return false;
  // Nobody holds the bus: the transceiver goes to its low-power state by itself.
  core.w(DWC3_GUSB2PHYCFG(0), core.r(DWC3_GUSB2PHYCFG(0)) | DWC3_GUSB2PHYCFG_SUSPHY);
  IOSleep(10);
  IOLog("PongUSB: rest %u, dsts=%x phycfg=%x power-events=%x\n", how, core.r(DWC3_DSTS), core.r(DWC3_GUSB2PHYCFG(0)), qscratch.r(kQs + 0x58));
  if (how >= NoClock) clocks(false);
  depth = how;
  ++count;
  began = nowMs();
  return true;
}
static bool leave() {
  const unsigned was = depth;
  if (was >= NoClock && !clocks(true)) { lost = true; return false; }
  depth = Works;
  total += nowMs() - began;
  IOLog("PongUSB: rest %u over after %llu ms\n", was, (unsigned long long)(nowMs() - began));
  if (!deviceAgain()) return false;
  pong_usbirq_again();
  return true;
}
// The firmware is asked every 5 s. Two answers without a cable, and nobody on the bus: only then. No answer counts as a cable.
static unsigned wanted() {
  bool automatic = false;
  const unsigned test = pong_usb_rest_asked(&automatic);
  unsigned number = 0;
  const int cable = pong_usb_cable_seen(&number);
  if (cable) gone = 0;
  else if (number != answer && gone < 2) ++gone;
  answer = number;
  if (test) return test;
  if (!automatic || gone < 2) return Works;
  return depth || (core.r(DWC3_DSTS) >> 18 & 15) != 0 ? NoClock : Works;
}
// One round. True while the port rests.
static bool round() {
  if (lost) return true;
  const unsigned want = wanted();
  pong_usb_rest_report(depth, count, total + (depth ? nowMs() - began : 0));
  if (!depth) {
    if (!want || hostArmed || resetAt || failed) return false;
    if (enter(want)) return true;
    IOLog("PongUSB: the port does not stop, no rest\n");
    (void)fail("no rest");
    return false;
  }
  if (want) return true;
  if (!leave() && !lost) (void)fail("restart after a rest");
  return lost;
}
} // namespace Rest
