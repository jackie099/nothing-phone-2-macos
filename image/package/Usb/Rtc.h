/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Rtc.h: the right date from the first second. Inside namespace PongUsb, after PongSpmi.
 *
 * The PMK8350 clock (SID 0, peripheral 0x61, Linux rtc-pm8xxx.c "qcom,pmk8350-rtc": seconds in 0x6148..0x614b, enable bit 7 of
 * 0x6146) counts on battery power, through resets and with the phone off, but not from 1970: nobody ever sets it. The difference is
 * a constant of this phone, measured once against network time (kEpoch). Read only, through the observer channel.
 * Without this the calendar started at the kernel's build date and jumped by days when timed got the network time after about
 * a minute; locationd died on that jump (PAC failure in libdispatch).
 * A battery that ran flat restarts the count: then the sum lies before the build date and the calendar stays as it is.
 */
extern "C" void clock_set_calendar_microtime(unsigned long secs, unsigned int microsecs);
extern "C" void armdt_platform_clock_register(int (*read)(uint64_t *), void (*set)(uint64_t)); // ArmDTPlatform.cpp
namespace PongRtc {
constexpr uint64_t kEpoch = PONG_RTC_EPOCH; // 0: not measured yet, log only
static PongSpmi::Window observer;
static bool ready;
static bool raw(uint32_t &seconds) {
  uint8_t b[4], again = 0;
  for (unsigned tries = 0; tries < 3; ++tries) {
    for (unsigned i = 0; i < 4; ++i) if (!PongSpmi::read(observer, 0x48 + i, b[i])) return false;
    if (!PongSpmi::read(observer, 0x48, again)) return false;
    if (again >= b[0]) { // no carry between the bytes
      seconds = uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
      return true;
    }
  }
  return false;
}
static bool open() {
  PongSpmi::Window core, config;
  int apid = -1;
  unsigned owner = 8;
  uint8_t control = 0;
  return PongSpmi::lookup(core, config, 0x061, apid, owner) && observer.open(PongSpmi::kObsrvr + 0x20 * unsigned(apid)) &&
         PongSpmi::read(observer, 0x46, control) && (control & 0x80);
}
// macOS hands every new network time to the platform clock. Nothing is written: the line shows what kEpoch should be.
static void learned(uint64_t utc) {
  uint32_t count = 0;
  if (raw(count)) IOLog("pong-rtc: network time %llu count=%u epoch=%lld used=%llu\n", utc, count, (long long)utc - count, kEpoch);
}
static void start() {
  ready = open();
  uint32_t count = 0;
  clock_sec_t now = 0;
  clock_usec_t us = 0;
  clock_get_calendar_microtime(&now, &us);
  if (!ready || !raw(count)) { IOLog("pong-rtc: no clock, calendar stays at %lu\n", (unsigned long)now); return; }
  const uint64_t utc = kEpoch + count;
  // Later than the build date and less than ten years after it.
  const bool good = kEpoch && utc > now && utc - now < 315576000ull;
  if (good) clock_set_calendar_microtime((unsigned long)utc, 500000);
  armdt_platform_clock_register(nullptr, learned);
  IOLog("pong-rtc: count=%u calendar %lu -> %llu%s\n", count, (unsigned long)now, good ? utc : (uint64_t)now, good ? "" : " (kept)");
}
} // namespace PongRtc
