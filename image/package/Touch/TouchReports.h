// SPDX-License-Identifier: BSD-2-Clause-Patent
// Device and report sender share a single thread. Only advance contact
// history on a successful IOHIDDevice::handleReport.
#pragma once
extern "C" bool pong_hid_start(void);
extern "C" bool pong_hid_ready(void);
extern "C" int pong_hid_submit(const uint8_t *, unsigned);

static void pong_panel_contact();
extern "C" void pong_ltpo_touch(void); // PongLtpo.h, never waits
extern "C" uint64_t pong_gpu_touch_at; // PongGpuFreq.inc
extern "C" void pong_cpufreq_touch(void); // PongCpuFreq.c, never waits
static bool pong_panel_blank();
static void pong_panel_dark_contact();
// WindowServer spends about 7 ms of its main thread on every direct-touch
// report, so 120 Hz moves starve drawing. Pace repeated moves only. kern.pong_touch_hz, 30 to 120. Polling stays at 120 Hz.
// 1000 to 1085: report once per panel refresh, that many tenths of a
// millisecond after it. A move then never misses or doubles up in a frame.
// Reading the sensor takes 2 to 4 ms, so a round with a finger starts that
// much earlier (pong_touch_lead, measured, in absolute time).
extern "C" {
__attribute__((used)) unsigned pong_touch_hz = 1040;
__attribute__((used)) uint64_t pong_touch_lead = 0;
// Test only: 1 = injected gestures read the sensor in every round, so that
// they cost and time the same as a finger. No finger is needed.
__attribute__((used)) unsigned pong_touch_mimic = 0;
// When the last finger left the screen, in absolute time; 1 while one is on it, 0 before the first. kern.pong_touch_lifted.
__attribute__((used)) uint64_t pong_touch_lifted_at = 0;
// The first finger for the fingerprint service, in one word: x | y << 16, panel pixels, | 1 << 32 while it is down. kern.pong_finger_touch.
__attribute__((used)) uint64_t pong_touch_finger = 0;
bool pong_display_edge(uint64_t now, uint64_t *next, uint64_t *period);
}
static bool pong_touch_synced(uint64_t now, uint64_t lead, uint64_t &wake) {
  unsigned hz = __atomic_load_n(&pong_touch_hz, __ATOMIC_RELAXED);
  uint64_t edge, period, phase;
  if (hz < 1000 || hz > 1085 || !pong_display_edge(now, &edge, &period)) return false;
  nanoseconds_to_absolutetime((hz-1000)*100000ull, &phase);
  if (phase >= period) phase = period-1;
  wake = edge-period+phase;
  // At least half a period from this round's report, so a late round cannot run twice.
  while (wake < now+lead+period/2) wake += period;
  wake -= lead;
  return true;
}
extern "C" {
// pong-frames: trace points in the kernel's own trace buffer, class 20 subclass 80. Silent unless kdebug is recording.
extern unsigned int kdebug_enable;
extern void kernel_debug(uint32_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
}
static inline void pongTouchPoint(unsigned code, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0) {
    if (__builtin_expect(kdebug_enable != 0, 0)) kernel_debug(0x14500000u | code << 2, a, b, c, d, 0);
}
namespace PongTouch {
struct Sender {
  Berlin::Frame previous = {};
  unsigned sent = 0, errors = 0, downs = 0, lifts = 0;
  bool quiet = false;
  Berlin::Frame waiting = {}; // Latest unsent positions of the same contacts
  uint64_t sentAt = 0;
  static bool sameContacts(const Berlin::Frame &a, const Berlin::Frame &b) {
    unsigned x = 0, y = 0;
    for (unsigned i = 0; i < a.count; ++i) x |= 1u << a.point[i].id;
    for (unsigned i = 0; i < b.count; ++i) y |= 1u << b.point[i].id;
    return a.count == b.count && x == y;
  }
  static uint64_t clockMs() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns/1000000;
  }
  bool due(uint64_t now) const {
    unsigned hz = __atomic_load_n(&pong_touch_hz, __ATOMIC_RELAXED);
    if (hz >= 1000) return true; // the poll loop keeps the pace
    if (hz < 30 || hz > 120) hz = 60;
    return now-sentAt >= 1000/hz-2; // 8 or 9 ms polls: 2 ms of slack
  }
  // On a dark panel a new contact is only counted, or wakes it (Panel::touchWakes).
  // macOS sees nothing until every finger has lifted, so no tap in the dark lands on the UI.
  bool ignoring = false;
  unsigned ignored = 0; // IDs in the last ignored frame
  bool active() const { return previous.count || ignoring; }
  static unsigned ids(const Berlin::Frame &f) {
    unsigned mask = 0;
    for (unsigned i = 0; i < f.count; ++i) mask |= 1u << f.point[i].id;
    return mask;
  }
  bool submit(const Berlin::Frame &current) {
    if (!ignoring && pong_panel_blank()) {
      ignored = ids(previous); // a finger that stays down is not a new contact
      if (previous.count && !paced({})) return false;
      ignoring = true;
    }
    if (!ignoring) {
      if (current.count) {
        pong_ltpo_touch(); // the panel is back at 120 Hz before macOS has drawn
        __atomic_store_n(&pong_gpu_touch_at, mach_absolute_time(), __ATOMIC_RELAXED);
        pong_cpufreq_touch(); // reads the time just stored
      }
      return paced(current);
    }
    unsigned now = ids(current);
    if (now & ~ignored) pong_panel_dark_contact();
    ignored = now;
    ignoring = now != 0;
    return true;
  }
  // Downs, lifts and any change of contacts go out at once.
  bool paced(const Berlin::Frame &current) {
    if (current.count && sameContacts(current,previous) && !due(clockMs())) {
      waiting = current;
      return true;
    }
    // A lift reports the last position seen, not the last one sent.
    if (waiting.count && !sameContacts(current,previous)) previous = waiting;
    waiting = {};
    return deliver(current);
  }
  // The finger may stop between two sends. Then no further event comes.
  bool flush() {
    if (!waiting.count || !due(clockMs())) return true;
    Berlin::Frame last = waiting;
    waiting = {};
    return deliver(last);
  }
  static void append(uint8_t *report, const Berlin::Point &p, bool down) {
    uint8_t *slot = report + 1 + 6 * report[61]++;
    unsigned x = p.x, y = p.y;
    slot[0] = down ? 3 : 2;
    slot[1] = uint8_t(p.id+1); // Reserve 0 for unused slots.
    slot[2] = uint8_t(x);
    slot[3] = uint8_t(x >> 8);
    slot[4] = uint8_t(y);
    slot[5] = uint8_t(y >> 8);
  }
  bool deliver(const Berlin::Frame &current) {
    uint8_t report[62] = {3};
    // Up entries and current fingers have disjoint subsets of IDs 0..9.
    unsigned active = 0, continuing = 0;
    for (unsigned i = 0; i < current.count; ++i) active |= 1u << current.point[i].id;
    for (unsigned i = 0; i < previous.count; ++i) {
      auto &p = previous.point[i];
      if (!(active & (1u << p.id))) append(report, p, false);
      else ++continuing;
    }
    for (unsigned i = 0; i < current.count; ++i) append(report, current.point[i], true);
    // A valid zero-contact frame is still an input report.
    pongTouchPoint(2, sent + 1, current.count, current.count ? current.point[0].x : 0, current.count ? current.point[0].y : 0);
    int rc = pong_hid_submit(report, sizeof report);
    pongTouchPoint(3, sent + 1, unsigned(rc));
    if (rc) {
      if (!errors++) IOLog("pong-touch: HID submit error=%x\n", unsigned(rc));
      return false;
    }
    if (current.count>continuing) pong_panel_contact(); // after successful handleReport only
    downs += current.count-continuing;
    lifts += previous.count-continuing;
    if (current.count)
      __atomic_store_n(&pong_touch_finger, 1ull << 32 | uint64_t(uint16_t(current.point[0].y)) << 16 | uint16_t(current.point[0].x), __ATOMIC_RELEASE);
    else __atomic_and_fetch(&pong_touch_finger, 0xffffffffull, __ATOMIC_RELEASE);
    if (current.count) __atomic_store_n(&pong_touch_lifted_at, 1, __ATOMIC_RELEASE);
    else if (previous.count) __atomic_store_n(&pong_touch_lifted_at, mach_absolute_time(), __ATOMIC_RELEASE);
    previous = current;
    sentAt = clockMs();
    ++sent;
    if (!quiet) IOLog("pong-touch: HID report=%u contacts=%u entries=%u\n", sent, current.count, report[61]);
    return true;
  }
  bool release() {
    ignoring = false;
    for (unsigned i = 0; i < 3 && previous.count; ++i) {
      if (paced({})) return true;
      IOSleep(10);
    }
    return !previous.count;
  }
};
} // namespace PongTouch

// Synthetic panel TL, TR, BR, BL in that order, with IDs 1..4.
// The caller supplies a zeroed report. Never sample the user's contacts.
extern "C" void pong_touch_corner_fixture(uint8_t (&report)[62]) {
  constexpr unsigned right = Berlin::Width-1, bottom = Berlin::Height-1;
  report[0] = 3;
  PongTouch::Sender::append(report, {0, 0, 0}, true);
  PongTouch::Sender::append(report, {1, right, 0}, true);
  PongTouch::Sender::append(report, {2, right, bottom}, true);
  PongTouch::Sender::append(report, {3, 0, bottom}, true);
}
