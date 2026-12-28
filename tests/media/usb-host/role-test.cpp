// SPDX-License-Identifier: BSD-2-Clause-Patent
// hostRole() of package/Usb/Host/PongHostRole.h, cut out by ../run.sh ("ucsi"), with made-up hardware: when does the port become a host, what
// happens when a step fails, and does it always become a device again.
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "PongUsbUcsi.h"

static uint64_t clockMs = 1000;
static std::string steps;               // what was done, in order
static std::string failing;             // the step that fails
static PongUsbRole connector = PongUsbRole::Detached;
static bool from_phone = true, wantHost, rootAwake = true, guarded, reportedHost;
static unsigned changes;
static std::string reported;
static void IOLog(const char *, ...) {}
static uint64_t nowMs() { return clockMs; }
static bool step(const char *name) { steps += std::string(name) + " "; return failing != name; }

bool pong_usb_ucsi_start() { return true; }
void pong_usb_ucsi_set_host_attached(bool attached) { guarded = attached; }
PongUsbRole pong_usb_ucsi_poll(uint64_t, PongUsbPowerStatus *power) { power->source = from_phone; power->operatingMode = 3; return connector; }
static bool pong_usb_host_wanted(unsigned *n) { *n = changes; return wantHost; }
static void pong_usb_host_report(unsigned, bool, unsigned, bool hosting, const char *last, uint32_t, uint32_t, uint32_t, uint32_t) { reportedHost = hosting; reported = last; }
static bool pong_usb_host_root_awake() { return rootAwake; }
static void pong_usb_host_poll_diagnostics() {}
static bool pong_usb_host_start(bool) { return step("start"); }

struct HostStatus { uint32_t ports[4], smmuFault, irqCount; };
static HostStatus hardware;
static void sampleHost(HostStatus &s) { s = hardware; }
static struct { bool installed; unsigned count; } identity;
static struct { uint32_t r(unsigned) { return 0x20; } } core;
constexpr uint32_t kSmmuFsrFault = 0x1fe, DWC3_GCTL = 0xc110, DWC3_DSTS = 0xc70c, DWC3_GCTL_PRTCAP_HOST = 1;
#define DWC3_GUSB2PHYCFG(n) (0xc200 + 4 * (n))
static bool wait(unsigned, uint32_t, uint32_t, unsigned) { return true; }
static bool configured = true;
static uint64_t resetAt;
static bool mapMemory() { if (!step("map")) return false; identity.count = 1; return true; }
static bool hostPhyPowered() { return step("power"); }
static bool stopDevice() { configured = false; return step("stop"); }
static bool installIdentity() { if (!step("identity")) return false; identity.installed = true; return true; }
static bool reinitializeHostPhy() { return step("phy"); }
static bool resetRepeaterForRoleChange() { return step("repeater"); }
static bool setCoreRole(uint32_t) { return step("role"); }
static bool returnToDevice(HostStatus &) { return step("return"); }
static bool deviceAgain() { configured = true; return step("device"); }
static bool hostArmed;
#include "role.inc"

static int wrong;
static bool host;                       // what hostRole() said last
static void run(unsigned ms) { for (unsigned i = 0; i < ms; i += 5) { clockMs += 5; host = hostRole(clockMs); } }
static void expect(const char *what, bool hosting, const char *done) {
  if (host != hosting || reportedHost != hosting || steps != done || guarded != (!hosting && configured)) {
    printf("WRONG: %s: host=%d reported=%d guard=%d steps=\"%s\", expected host=%d \"%s\"\n", what, host, reportedHost, guarded, steps.c_str(), hosting, done);
    ++wrong;
  }
  steps.clear();
}
static void plug(PongUsbRole r) { connector = r; hardware = {}; if (r == PongUsbRole::Host) hardware.ports[0] = 1; }

int main() {
  const std::string up = "power stop phy repeater role start ", back = "return device ";
  wantHost = true;
  plug(PongUsbRole::Host);
  clockMs += 1000;
  if (hostRole(clockMs) || !steps.empty()) { printf("WRONG: without the boot argument\n"); ++wrong; }
  hostArmed = true;
  wantHost = false;
  run(5000); expect("a stick, switch off", false, "");
  plug(PongUsbRole::Device); wantHost = true; ++changes;
  run(5000); expect("a computer, switch on", false, "");
  plug(PongUsbRole::Unknown);
  run(5000); expect("the firmware says nothing", false, "");
  plug(PongUsbRole::Host);
  run(100); expect("not settled yet", false, "");
  for (unsigned i = 0; i < 20; ++i) { plug(i & 1 ? PongUsbRole::Host : PongUsbRole::Detached); run(60); }
  expect("a loose plug", false, "");
  rootAwake = false;
  run(3000); expect("root power domain asleep", false, "");
  rootAwake = true;
  run(200); expect("a stick", true, ("map power stop identity phy repeater role start "));
  run(100000); expect("a stick stays", true, "");
  hardware = {};
  run(100000); expect("a hub without devices, used before", true, "");
  plug(PongUsbRole::Detached);
  run(100); expect("unplugged", false, back.c_str());
  plug(PongUsbRole::Host);
  run(500); expect("plugged in again", true, up.c_str());
  plug(PongUsbRole::Device);
  run(100); expect("a computer instead", false, back.c_str());
  plug(PongUsbRole::Host);
  run(500); expect("a stick again", true, up.c_str());
  wantHost = false; ++changes;
  run(100); expect("switched off", false, back.c_str());
  run(5000); expect("stays off", false, "");
  wantHost = true; ++changes; hardware = {};
  run(20000); expect("switched on, nothing answers", true, up.c_str());
  run(15000); expect("nobody there for 30 seconds", false, back.c_str());
  run(60000); expect("no second try by itself", false, "");
  ++changes; hardware.ports[0] = 1;
  run(500); expect("asked again", true, up.c_str());
  hardware.smmuFault = 2;
  run(100); expect("SMMU fault", false, back.c_str());
  hardware.smmuFault = 0;
  run(60000); expect("no second try after a fault", false, "");
  const char *const early[] = {"power"}, *const late[] = {"stop", "phy", "repeater", "role", "start"};
  for (const char *name : early) {
    failing = name; ++changes;
    run(60000); expect(name, false, "power ");
  }
  for (const char *name : late) {
    failing = name; ++changes;
    run(60000); expect(name, false, (up.substr(0, up.find(name)) + name + " " + back).c_str());
  }
  failing.clear(); ++changes;
  run(500); expect("works after all", true, up.c_str());
  failing = "return"; plug(PongUsbRole::Detached);
  run(2500);
  if (!host || steps != "return return return ") { printf("WRONG: the controller does not halt: \"%s\"\n", steps.c_str()); ++wrong; }
  steps.clear(); failing.clear();
  run(1500); expect("it halts later", false, back.c_str());
  if (!wrong) printf("the port changes its role when it should, and comes back from every fault\n");
  return wrong != 0;
}
