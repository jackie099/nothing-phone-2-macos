// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongSleep.cpp against a made-up PMIC arbiter and power manager. sleep.py prepares the file: registers go through the functions here.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <map>
#include <string>
#include <vector>

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

// ---- the kernel ----
typedef int IOReturn; typedef unsigned natural_t; typedef unsigned long vm_size_t;
enum {kIOReturnSuccess = 0, kIOMessageSystemWillSleep = 1, kIOMessageSystemWillNotSleep, kIOMessageSystemHasPoweredOn, kIOMessageSystemCapabilityChange,
      kIOPMSystemCapabilityWillChange = 1, kIOPMSystemCapabilityDidChange = 2, kIOPMSystemCapabilityCPU = 1};
struct IOPMSystemCapabilityChangeParameters {uint32_t notifyRef, maxWaitForReply, changeFlags, reserved, fromCapabilities, toCapabilities;};
static std::vector<std::string> said;
template <class... A> static void IOLog(const char *f, A... a) {
    char line[300];
    if constexpr (sizeof...(a) == 0) snprintf(line, sizeof line, "%s", f); else snprintf(line, sizeof line, f, a...);
    said.push_back(line);
}
struct OSObject {virtual ~OSObject() {}};
struct OSNumber : OSObject {uint32_t n; OSNumber(uint32_t v) : n(v) {} uint32_t unsigned32BitValue() const {return n;}};
struct IOPMCalendarStruct {uint32_t year; uint8_t month, day, hour, minute, second, selector;};
struct OSData : OSObject {
    std::vector<uint8_t> b; OSData(const void *p, size_t n) : b((const uint8_t *)p, (const uint8_t *)p + n) {}
    unsigned getLength() const {return unsigned(b.size());} const void *getBytesNoCopy() const {return b.data();}
};
struct OSSymbol : OSObject {std::string s; static const OSSymbol *withCString(const char *c) {auto *o = new OSSymbol; o->s = c; return o;}};
#define OSDynamicCast(T, o) dynamic_cast<const T *>(o)
#define kIOPMSettingAutoWakeCalendarKey "WakeByCalendarDate"
#define kIOPMSettingDebugWakeRelativeKey "WakeRelativeToSleep"
#define kIOPMSettingMaintenanceWakeCalendarKey "MaintenanceWakeCalendarDate"
#define kIOPMSettingSleepServiceWakeCalendarKey "SleepServiceWakeCalendarKey"
enum {kIOPMWakeEventSource = 1};
typedef unsigned long clock_sec_t; typedef int clock_usec_t;
static clock_sec_t today = 1798600000;
static void clock_get_calendar_microtime(clock_sec_t *s, clock_usec_t *u) {*s = today; *u = 0;}
typedef IOReturn (*Setting)(OSObject *, const OSSymbol *, OSObject *, uintptr_t);
struct IOPMrootDomain {
    unsigned active = 0, claimed = 0; std::string why;
    std::map<std::string, std::pair<Setting, uintptr_t>> settings;
    void requestUserActive(IOPMrootDomain *, const char *) {++active;}
    void claimSystemWakeEvent(IOPMrootDomain *, unsigned flags, const char *reason) {CHECK(flags == 1); ++claimed; why = reason;}
    IOReturn registerPMSettingController(const OSSymbol *list[], Setting f, OSObject *, uintptr_t which, OSObject **handle) {
        CHECK(handle && list[0] && !list[1]); settings[list[0]->s] = {f, which}; return 0;
    }
    void set(const char *name, OSObject *value) {const auto &s = settings.at(name); CHECK(!s.first(nullptr, nullptr, value, s.second));}
};
static IOPMrootDomain power;
struct IOService {static IOPMrootDomain *getPMRootDomain() {return &power;}};
struct IONotifier {};
typedef IOReturn (*Interest)(void *, void *, natural_t, IOService *, void *, vm_size_t);
static Interest interest;
static IONotifier notifier;
static IONotifier *registerPrioritySleepWakeInterest(Interest f, void *, void *) {interest = f; return &notifier;}

// ---- the arbiter: channel 7 is the key's, 5 and 9 carry the same address for another owner or without interrupts, 40 is another block's,
// 12 the clock's and 13 its alarm's ----
constexpr uint64_t CORE = 0xc400000, CONFIG = 0xc42d000, OBS = 0xc440000, PEND = 0xc4c0000, CHAN = 0xc500000, PDC = 0xb220000;
struct Arbiter {
    uint32_t version = 0x70000000, channels = 64, pdcVersion = 0x30200;
    std::map<uint32_t, uint32_t> map{{5, 1u << 24 | 0x013 << 8}, {7, 1u << 24 | 0x013 << 8}, {9, 0x013 << 8}, {40, 1u << 24 | 0x18d << 8}, {12, 0x061 << 8}, {13, 1u << 24 | 0x062 << 8}}, owner{{5, 1}, {7, 0}, {9, 0}, {40, 0}, {12, 2}, {13, 0}};
    uint8_t pon[256] = {}, rtc[256] = {}, bell[256] = {};
    uint8_t *block(uint32_t id) {CHECK(id == 7 || id == 12 || id == 13); return id == 7 ? pon : id == 12 ? rtc : bell;}
    uint32_t time() const {uint32_t t; memcpy(&t, rtc + 0x48, 4); return t;}
    void pass(uint32_t s) {   // seconds go by
        while (s--) {
            const uint32_t t = time() + 1; uint32_t want; memcpy(rtc + 0x48, &t, 4); memcpy(&want, bell + 0x40, 4);
            if (t == want && (bell[0x46] & 0x80)) {bell[0x48] |= 1; if ((bell[0x15] & 2) && (bell[0x11] & 2) && (bell[0x12] & 2) && !(bell[0x13] & 2) && access[13]) status[13] |= 2;}
        }
    }
    uint32_t status[64] = {}, access[64] = {}, observed = 0, observedStatus = 1, wdata = 0, writeStatus = 1;
    std::map<uint32_t, uint32_t> pdc;
    unsigned writes = 0, foreignTouched = 0, disturb = 0;
    bool refuse = false, stuck = false;
    void press(bool down) {
        const uint8_t before = pon[0x10];
        pon[0x10] = down ? before | 0x80 : before & ~0x80;
        if (before != pon[0x10] && (pon[0x15] & 0x80) && (pon[0x11] & 0x80) && (pon[down ? 0x12 : 0x13] & 0x80)) status[7] |= 0x80;
    }
    bool line() const {
        const auto on = pdc.find(0x114);
        const bool enabled = on != pdc.end() && (pdcVersion >= 0x30200 ? on->second == (8 | 4) : on->second == 4 && (pdc.count(0x10) && pdc.at(0x10) & 2));
        for (unsigned i = 0; i < 64; ++i) if (status[i] && enabled) return true;
        return stuck && enabled;
    }
} chip;
static uint32_t sim_read(uint64_t base, uint32_t at) {
    if (base == CORE) return at == 0 ? chip.version : at == 4 ? chip.channels : at >= 0x2000 && chip.map.count((at - 0x2000) / 4) ? chip.map[(at - 0x2000) / 4] : 0;
    if (base == CONFIG) return chip.owner.count(at / 4) ? chip.owner[at / 4] : 0;
    if (base == PEND) {uint32_t word = 0; for (unsigned i = 0; i < 32; ++i) if (at / 4 * 32 + i < 64 && chip.status[at / 4 * 32 + i]) word |= 1u << i; return word;}
    if (base == PDC) return at == 0x1000 ? chip.pdcVersion : chip.pdc[at];
    if (base == OBS) {CHECK(at / 0x20 == 7 || at / 0x20 == 12 || at / 0x20 == 13); return at % 0x20 == 8 ? chip.observedStatus : chip.observed;}
    CHECK(base == CHAN);
    if (at / 0x1000 != 7 && at / 0x1000 != 13) ++chip.foreignTouched;   // reading a channel that is not ours can end in an abort
    return at % 0x1000 == 0x104 ? chip.status[at / 0x1000] : at % 0x1000 == 8 ? chip.writeStatus : 0;
}
static void sim_write(uint64_t base, uint32_t at, uint32_t value) {
    CHECK(base != CORE && base != CONFIG && base != PEND);
    if (base == PDC) {chip.pdc[at] = value; return;}
    if (base == OBS) {
        CHECK(at % 0x20 == 0 && value >> 27 == 1 && (value & 15) < 4);
        chip.observed = 0;
        memcpy(&chip.observed, chip.block(at / 0x20) + (value >> 4 & 0xff), (value & 15) + 1);
        if ((value & 15) < 3) chip.observed |= 0xa5u << 8 * ((value & 15) + 1);   // what an earlier, longer answer left there
        if (chip.disturb) {--chip.disturb; chip.observed = chip.pon[0x10];}   // the key poll came in between
        return;
    }
    const uint32_t id = at / 0x1000, reg = at % 0x1000;
    if (reg == 0x108) {chip.status[id] &= ~value; return;}
    CHECK(id == 7 || id == 13);   // nothing else of another block's channel is written, the time neither
    if (reg == 0x10) chip.wdata = value;
    else if (reg == 0x100) chip.access[id] = value;
    else if (reg == 0) {
        CHECK(value >> 27 == 0);
        ++chip.writes;
        chip.writeStatus = chip.refuse ? 1 | 4 : 1;
        const uint32_t to = value >> 4 & 0xff, bytes = (value & 15) + 1;
        CHECK(bytes == 1 || (id == 13 && to == 0x40 && bytes == 4));
        if (!chip.refuse && id == 13 && to == 0x48) {if (chip.wdata & 1) chip.bell[0x48] &= 0xfe;}
        else if (!chip.refuse && to != 0x14) memcpy(chip.block(id) + to, &chip.wdata, bytes);
    } else CHECK(!"a register of the channel nobody asked for");
}
static uint32_t attached; static void (*handler)(void *); static unsigned fed;
// The hypervisor's watchdog: "off" is refused when it is off already.
static struct {bool runs = true, deaf = false; unsigned bites = 32000, calls = 0;} hound;
static int32_t dog(uint64_t what, uint64_t a = 0, uint64_t b = 0, uint64_t *answer = nullptr);
static unsigned panics;
static void panic(const char *, ...) {++panics;}
// The panel and PongDispCold.cpp, which has its own test (tests/display/cold).
static struct {unsigned ms = 0, darkAfter = 0, saves = 0, restores = 0, failures = 0; int save = 0; bool off = false;} screen;
static void IOSleep(unsigned ms) {screen.ms += ms;}
extern "C" int pong_panel_get(int i) {CHECK(i == 4); return screen.ms >= screen.darkAfter ? 3 : 4;}
extern "C" int pong_dispcold_save(void) {++screen.saves; screen.off = !screen.save; return screen.save;}
extern "C" bool pong_dispcold_off(void) {return screen.off;}
extern "C" int pong_dispcold_restore(void) {
    ++screen.restores;
    if (!screen.off) return 0;
    if (screen.failures) {--screen.failures; return -1;}
    screen.off = false; return 1;
}
// The others on the memory: Wi-Fi, the USB port, the two DSPs, the decoder and the cameras. dsps: what they say in turn, the last answer for good.
static struct {
    bool wants = true, wifi = false, usb = false, wifiStays = false, usbStays = false, film = false, picture = false;
    std::vector<unsigned> dsps{0}; unsigned asked = 0, downs = 0, ups = 0, torch = 0;
} others;
static void IODelay(unsigned us) {CHECK(us == 1000);}
extern "C" bool pong_sleep_votes_wanted(void) {return others.wants;}
extern "C" bool pong_wifi_rests(void) {return others.wifi;}
extern "C" bool pong_usb_rests(void) {return others.usb;}
extern "C" bool pong_wifi_sleep(bool down) {++(down ? others.downs : others.ups); others.wifi = down && !others.wifiStays; return others.wifi;}
extern "C" bool pong_usb_sleep(bool down) {++(down ? others.downs : others.ups); others.usb = down && !others.usbStays; return others.usb;}
extern "C" void pong_torch_off(void) {++others.torch;}
extern "C" bool pong_iris_busy(void) {return others.film;}
extern "C" bool pong_camera_busy(void) {return others.picture;}
extern "C" unsigned slpi_dsps_awake(void) {const unsigned n = others.asked++; return others.dsps[n < others.dsps.size() ? n : others.dsps.size() - 1];}
typedef int boolean_t;
static boolean_t ml_set_interrupts_enabled(boolean_t) {return 1;}
#include "PongSleep.inc"
// The GPU's driver: what it was told, and how it answers.
static struct {unsigned off = 0, on = 0; int answer = 0; bool parked = false;} gpu;
extern "C" int pong_gpu_park(int on, uint32_t ms) {
    if (on) {CHECK(ms == 500); ++gpu.off; gpu.parked = !gpu.answer; return gpu.answer;}
    CHECK(!ms); ++gpu.on; gpu.parked = false; return 0;
}
static int32_t dog(uint64_t what, uint64_t a, uint64_t b, uint64_t *answer) {
    ++hound.calls;
    if (what == 0x86000007) {++fed; return 0;}
    if (what == 0x86000006) {if (answer) *answer = hound.runs ? 3 : 2; return 0;}
    if (what == 0x86000008) {CHECK(a == 30000 && b == 32000); return 0;}
    CHECK(what == 0x86000005 && (a == 2 || a == 3));
    if (hound.deaf) return -3;
    if (a == 2 && !hound.runs) return -1;
    hound.runs = a == 3;
    return 0;
}
static const armcpu_sleep_board *given; static bool sleepPossible = true;
volatile struct armcpu_sleep_stats armcpu_sleep_stats;
extern "C" int armcpu_sleep_register(const armcpu_sleep_board *b) {if (!sleepPossible) return 46; given = b; return 0;}
static int (*before)(void); static void (*after)(void);
extern "C" int armcpu_sleep_register_deep(int (*s)(void), void (*r)(void)) {if (!sleepPossible) return 46; before = s; after = r; return 0;}
static uint32_t deepState;
static unsigned votesWritten, votesDropped;
static unsigned may; static int parkSays, unparkSays, parks, unparks, noFlash; static std::string order;
extern "C" int pong_sleep_votes_write(unsigned m) {++votesWritten; may = m; order += "votes "; return 7;}
extern "C" void pong_sleep_votes_drop(void) {++votesDropped; order += "drop ";}
extern "C" int pong_ufs_park_ready(void) {return noFlash;}
extern "C" int pong_ufs_park(int stop) {++parks; order += stop ? "stop " : "park "; return parkSays;}
extern "C" int pong_ufs_unpark(void) {++unparks; order += "unpark "; return unparkSays;}
extern "C" int armcpu_sleep_psci_control(int set, uint32_t state) {if (set) deepState = state; return set ? 0 : int(deepState);}
extern "C" int armcpu_psci_osi_control(int, int) {return 0;}
volatile uint32_t armcpu_sleep_deep[8], armcpu_sleep_deep_gicd[2]; volatile int32_t armcpu_psci[4], armcpu_psci_osi[3];
static uint32_t length = 77;
extern "C" uint32_t armcpu_sleep_alarm(int set, uint32_t s) {CHECK(set); length = s; return s;}
extern "C" int armcpu_spi_attach(uint32_t id, bool edge, void (*f)(void *), void *, uint32_t *, uint64_t *) {CHECK(!edge); attached = id; handler = f; return 0;}
static pong_sleep_status now() {pong_sleep_status s; pong_sleep_get(&s); return s;}

// What macOS can do before and after: 0 asleep, 9 dark wake, 15 awake.
static void change(unsigned flags, unsigned from, unsigned to) {
    IOPMSystemCapabilityChangeParameters c = {1, 0, flags, 0, from, to};
    interest(nullptr, nullptr, kIOMessageSystemCapabilityChange, nullptr, &c, sizeof c);
    CHECK(!c.maxWaitForReply);
}
enum {Will = 1, Did = 2};

static OSData date(uint64_t t) {
    time_t s = time_t(t); tm g; gmtime_r(&s, &g);
    IOPMCalendarStruct c = {uint32_t(g.tm_year + 1900), uint8_t(g.tm_mon + 1), uint8_t(g.tm_mday), uint8_t(g.tm_hour), uint8_t(g.tm_min), uint8_t(g.tm_sec), 0};
    return OSData(&c, sizeof c);
}
static void clocks() {
    // Every day until 2100 against the C library, each at another time of the day.
    for (uint64_t t = 0; t < 4102444800ull; t += 86400 + 3671) {
        const OSData d = date(t); const auto *c = static_cast<const IOPMCalendarStruct *>(d.getBytesNoCopy());
        CHECK(pong_sleep_seconds(c->year, c->month, c->day, c->hour, c->minute, c->second) == t);
    }
    CHECK(!pong_sleep_seconds(0, 0, 0, 0, 0, 0) && !pong_sleep_seconds(2026, 13, 1, 0, 0, 0) && !pong_sleep_seconds(2026, 0, 1, 0, 0, 0) && !pong_sleep_seconds(1969, 12, 31, 0, 0, 0));
    const uint64_t none[PongAlarms] = {}, past[PongAlarms] = {0, 5, 100, 99}, some[PongAlarms] = {0, 500, 160, 0}, soon[PongAlarms] = {30, 500, 160, 0}, late[PongAlarms] = {90, 0, 160, 0};
    CHECK(pong_sleep_length(none, 100, 0) == 0 && pong_sleep_length(past, 100, 0) == 0 && pong_sleep_length(some, 100, 0) == 60 && pong_sleep_length(soon, 100, 0) == 30 && pong_sleep_length(late, 100, 0) == 60);
    const uint64_t far[PongAlarms] = {0, 1ull << 40, 0, 0};
    CHECK(pong_sleep_length(far, 100, 0) == 0x7fffffff && pong_sleep_length(far, 100, 600) == 600 && pong_sleep_length(none, 100, 600) == 600);
    CHECK(pong_sleep_length(some, 100, 600) == 60 && pong_sleep_length(some, 100, 59) == 59);
}

// A deep sleep: nothing runs but the clock in the power chip, which must have been set and must end it; or it stays an ordinary sleep.
static void deep() {
    CHECK(now().canRing && (chip.bell[0x46] & 0x7f) == 0x05 && !(chip.bell[0x46] & 0x80));   // the other bits stay
    // Awake, on request.
    CHECK(!pong_sleep_ring(5)); chip.pass(4); CHECK(!chip.line()); chip.pass(1); CHECK(chip.line());
    const unsigned rings = now().rings; handler(nullptr); CHECK(!chip.line() && now().rings == rings + 1);
    CHECK(!pong_sleep_ring(5) && !pong_sleep_ring(0)); chip.pass(10); CHECK(!chip.line());

    auto sleep = [](uint32_t seconds) {OSNumber n(seconds); power.set("WakeRelativeToSleep", &n); change(Will, 9, 0); CHECK(length == seconds);};
    auto wake = [] {given->restore(); armcpu_sleep_stats.last_reason = 4; change(Will, 0, 9); change(Did, 0, 9);};
    // The watchdog runs: only short ones, and with an end.
    CHECK(!now().dogRests && pong_sleep_dog(0, 0) == 1);
    sleep(0); CHECK(before() && now().refused == 1); wake();
    sleep(26); CHECK(before() && now().refused == 2); wake();
    sleep(1); CHECK(before() && now().refused == 3); wake();
    sleep(20);
    const unsigned meals = fed, claims = power.claimed, users = power.active;
    CHECK(!before() && hound.runs && fed == meals + 1);
    given->prepare(); chip.pass(19); CHECK(!chip.line()); chip.pass(1); CHECK(chip.line());
    CHECK(given->should_wake(513) == 1 && now().source == PongWakeClock);
    after(); wake();
    CHECK(power.claimed == claims + 1 && power.why == "rtc" && power.active == users);   // macOS decides about the screen
    CHECK(said.back().find("clock chip") != std::string::npos && !(chip.bell[0x46] & 0x80));
    handler(nullptr); CHECK(!chip.line() && !(chip.bell[0x48] & 1));
    // The key in the same moment as the clock: the user counts. And the clock is off again.
    sleep(20); CHECK(!before()); given->prepare(); chip.press(true); chip.pass(20);
    CHECK(given->should_wake(513) == 1 && now().source == PongWakeKey); after(); wake(); CHECK(power.active == users + 1);
    handler(nullptr); chip.press(false); handler(nullptr); CHECK(!chip.line()); chip.pass(100); CHECK(!chip.line());
    // The watchdog rests: as long as wanted, for ever too; it runs again afterwards.
    CHECK(pong_sleep_dog(1, 0) == 0);
    sleep(5000); CHECK(!before() && !hound.runs); given->prepare(); chip.pass(5000); CHECK(given->should_wake(513) == 1); after(); CHECK(hound.runs && !now().dogBack); wake(); handler(nullptr);
    sleep(0); CHECK(!before() && !hound.runs); given->prepare(); chip.press(true); CHECK(given->should_wake(513) == 1); after(); CHECK(hound.runs); wake();
    handler(nullptr); chip.press(false); handler(nullptr);
    // It cannot be stopped, or the clock chip does not take the time: an ordinary sleep, and the watchdog as it was.
    const unsigned refused = now().refused;
    hound.deaf = true; sleep(5000); CHECK(before() && hound.runs && now().refused == refused + 1); after(); wake(); hound.deaf = false;
    chip.refuse = true; sleep(20); CHECK(before() && hound.runs && now().refused == refused + 2); wake(); chip.refuse = false;
    CHECK(!pong_sleep_ring(0) && pong_sleep_dog(1, 1) == 1 && !chip.line());
    // The votes go only with the state in which the controller applies them, and always come back.
    CHECK(!votesWritten);
    pong_sleep_deep(1, 0x4100c344);
    const unsigned dropped = votesDropped;
    sleep(20); CHECK(!before() && votesWritten == 1 && now().votes == 7 && votesDropped == dropped); after(); CHECK(votesDropped == dropped + 1); wake();
    hound.deaf = true; pong_sleep_dog(1, 0); sleep(20); CHECK(before() && votesWritten == 2 && votesDropped == dropped + 2); after(); wake(); hound.deaf = false;
    // The flash: parked before the votes, back after them; the rails go only when it is, its clocks are off, and the display side and the GPU are off too.
    CHECK(!parks && !unparks && !may && now().busy == PongBusyFlash);   // it was not asked to rest
    noFlash = -1; CHECK(pong_sleep_flash(1, 2) == -1 && !pong_sleep_flash(0, 0)); noFlash = 0;
    pong_sleep_dog(1, 1);
    auto one = [&](int how, int says, int refused, const char *want, unsigned rails) {
        CHECK(pong_sleep_flash(1, how) == how); parkSays = says; unparkSays = says ? 1 : 0; order.clear();
        if (refused) {hound.deaf = true; pong_sleep_dog(1, 0);}
        sleep(20); CHECK(!!before() == !!refused); if (!refused) after(); wake();
        CHECK(order == want && may == (!how || says ? 0u : PongMayBuses | (rails ? PongMayRails | PongMayDisplay : 0u)) && now().parked == (how ? says : -8) && !panics);
        hound.deaf = false; pong_sleep_dog(1, 1);
    };
    one(0, 0, 0, "votes drop ", 0);
    one(1, 0, 0, "park votes drop unpark ", 0);
    one(2, 0, 0, "stop votes drop unpark ", 0);   // the display runs
    CHECK(pong_sleep_display(1, 1) == 1);
    one(2, 0, 0, "stop votes drop unpark ", 0);   // the GPU does
    CHECK(pong_sleep_gpu(1, 1) == 1);
    gpu.answer = -1; one(2, 0, 0, "stop votes drop unpark ", 0); gpu.answer = 0;
    one(1, 0, 0, "park votes drop unpark ", 0);
    one(2, 0, 0, "stop votes drop unpark ", 1);
    one(2, -11, 0, "stop votes drop unpark ", 0);
    one(2, 0, 1, "stop votes drop unpark ", 1);
    screen.save = -2; one(2, 0, 0, "stop votes drop unpark ", 0); screen.save = 0;
    // Whoever is still at work on the memory keeps it, and everything it stands on.
    auto with = [&](uint32_t busy) {
        order.clear(); others.asked = others.torch = 0; sleep(20); CHECK(others.torch == 1 && !before() && now().busy == busy && may == (busy ? 0u : 7u) && order == "stop votes "); after(); wake();
        CHECK(!others.wifi && !others.usb);
    };
    unparkSays = 0; with(0); CHECK(others.asked == 1);
    others.wifiStays = true; with(PongBusyWifi); others.wifiStays = false; others.usbStays = true; with(PongBusyUsb); others.usbStays = false;
    others.film = true; with(PongBusyVideo); others.film = false; others.picture = true; with(PongBusyCamera); others.picture = false;
    others.dsps = {1, 3, 2, 0}; with(0); CHECK(others.asked == 4);   // they are waited for, but not for ever
    others.dsps = {3, 1}; with(PongBusyAudio); CHECK(others.asked == 1500); others.dsps = {2}; with(PongBusySensors); others.dsps = {0}; with(0);
    // In any other sleep Wi-Fi and the port stay as they are.
    const unsigned downs = others.downs;
    others.wants = false; sleep(20); CHECK(!before() && others.downs == downs && !others.wifi); after(); wake(); others.wants = true;
    pong_sleep_deep(1, 0x40000004); sleep(20); CHECK(!before() && others.downs == downs); after(); wake(); pong_sleep_deep(1, 0x4100c344); with(0);
    CHECK(others.downs == downs + 2);
    CHECK(!pong_sleep_display(1, 0) && !pong_sleep_gpu(1, 0)); screen.saves = 0;
    parkSays = 0; unparkSays = -2; sleep(20); CHECK(!before()); after(); CHECK(panics == 1); wake(); unparkSays = 0;   // the disk is gone
    CHECK(!pong_sleep_flash(1, 0));
    // The processor's own timer came first: for macOS that is the clock too.
    pong_sleep_dog(1, 1); sleep(20); CHECK(!before()); given->prepare(); after();
    const unsigned told = power.claimed;
    wake(); CHECK(power.claimed == told + 1 && power.why == "rtc" && said.back().find("woke by clock after") != std::string::npos);
    pong_sleep_deep(1, 0);
}

// The display side goes off with the system, after the panel, and is there again before anybody hears of the wake.
static void display() {
    CHECK(!screen.saves && !pong_sleep_display(0, 0));   // not without the switch
    const unsigned claims = power.claimed;
    auto down = [](unsigned after) {screen.ms = 0; screen.darkAfter = after; change(Will, 9, 0);};
    auto up = [] {change(Will, 0, 9); const bool off = screen.off; change(Did, 0, 9); return !off;};
    CHECK(pong_sleep_display(1, 1) == 1);
    down(0); CHECK(screen.saves == 1 && screen.off && !screen.ms && said.back() == "pong-sleep: display off 0\n"); CHECK(up());
    down(130); CHECK(screen.saves == 2 && screen.off && screen.ms == 140); CHECK(up());
    down(~0u); CHECK(screen.ms == 2000);   // the panel does not get there: pong_dispcold_save() looks itself, nobody waits longer
    CHECK(up());
    screen.save = -2; down(0); CHECK(!screen.off && said.back() == "pong-sleep: display off -2\n"); CHECK(up()); screen.save = 0;
    screen.failures = 1; down(0); CHECK(up());
    screen.failures = 2; down(0); CHECK(!up() && screen.off); down(0); CHECK(up());   // the panel's worker asks again; here the next wake does
    CHECK(!pong_sleep_display(1, 0)); const unsigned n = screen.saves; down(0); CHECK(screen.saves == n); CHECK(up());
    CHECK(power.claimed == claims);
}

// The GPU goes off with the system only if it was asked for, and comes back with the first word of a wake.
static void gpus() {
    auto round = [](bool off) {
        const unsigned offs = gpu.off, ons = gpu.on;
        change(Will, 15, 9); change(Did, 15, 9); CHECK(gpu.off == offs && gpu.on == ons);   // only the screen
        change(Will, 9, 0); CHECK(gpu.off == offs + off && gpu.on == ons && gpu.parked == (off && !gpu.answer));
        change(Did, 9, 0); CHECK(gpu.off == offs + off && gpu.on == ons);
        given->prepare(); given->restore(); armcpu_sleep_stats.last_reason = 2;
        change(Will, 0, 9); CHECK(!gpu.parked && gpu.on == ons + 1);
        change(Did, 0, 9); change(Will, 9, 15); change(Did, 9, 15); CHECK(!gpu.parked && gpu.off == offs + off);
    };
    CHECK(!pong_sleep_gpu(0, 0)); round(false);
    CHECK(pong_sleep_gpu(1, 1) == 1); round(true);
    CHECK(!now().gpuAnswer);
    gpu.answer = -1; round(true); CHECK(now().gpuAnswer == -1); gpu.answer = 0;   // busy: the phone sleeps all the same
    round(true); CHECK(!pong_sleep_gpu(1, 0)); round(false);
}

// A sleep called off after the parts went off, or a wake of which only the end is told: everything is there again, once.
static void calledOff() {
    CHECK(pong_sleep_gpu(1, 1) == 1 && pong_sleep_display(1, 1) == 1); screen.darkAfter = 0;
    others.wants = true; pong_sleep_deep(1, 0x4100c344);
    for (int message : {kIOMessageSystemWillNotSleep, kIOMessageSystemHasPoweredOn}) {
        const auto tell = [&] {interest(nullptr, nullptr, message, nullptr, nullptr, 0);};
        const unsigned wakes = now().wakes, claimed = power.claimed, active = power.active;
        tell(); CHECK(now().wakes == wakes);   // awake: nothing
        change(Will, 9, 0); CHECK(others.wifi && others.usb && screen.off && gpu.parked);
        const unsigned ons = gpu.on;
        tell(); CHECK(!others.wifi && !others.usb && !screen.off && !gpu.parked && !sheng_system_sleeping && now().wakes == wakes + 1);
        tell(); change(Will, 0, 9); change(Did, 0, 9);
        CHECK(now().wakes == wakes + 1 && gpu.on == ons + 1 && power.claimed == claimed && power.active == active);
        change(Will, 9, 0); change(Will, 0, 9); tell(); CHECK(!others.wifi && now().wakes == wakes + 2); change(Did, 0, 9); CHECK(now().wakes == wakes + 2);
    }
    pong_sleep_deep(1, 0); CHECK(!pong_sleep_gpu(1, 0) && !pong_sleep_display(1, 0));
}

// No sleep is longer than the limit until the key has ended one. A wake by the limit is the clock's, and not the user's.
static void limit() {
    const auto sleepFor = [] {change(Will, 9, 0); const uint32_t was = length; given->prepare(); return was;};
    const auto end = [](uint32_t reason) {given->restore(); armcpu_sleep_stats.last_reason = reason; change(Will, 0, 9); change(Did, 0, 9);};
    const uint32_t keyed = now().keyed;
    CHECK(keyed);                                       // earlier parts of this test pressed it
    pong_sleep_longest(600); CHECK(sleepFor() == 0); end(3);   // proven: no limit
    status.keyed = 0;                                   // as after a start
    CHECK(sleepFor() == 600);
    const unsigned active = power.active, claimed = power.claimed;
    end(2); CHECK(power.active == active && power.claimed == claimed + 1 && power.why == "rtc" && !now().keyed);
    OSNumber twenty(20);
    power.set("WakeRelativeToSleep", &twenty); CHECK(sleepFor() == 20); end(2);
    CHECK(sleepFor() == 600); chip.press(true); CHECK(given->should_wake(513)); end(1); handler(nullptr); chip.press(false); handler(nullptr);
    CHECK(now().keyed == 1 && sleepFor() == 0); end(3);
    pong_sleep_longest(0);
}

int main() {
    clocks();
    const uint32_t started = 0xfffff800;   // the clock may run over while we are looking
    memcpy(chip.rtc + 0x48, &started, 4); chip.rtc[0x46] = 0x80; chip.bell[0x46] = 0x05; chip.bell[0x13] = 2;
    sleepPossible = false;
    CHECK(pong_sleep_start() == -1 && now().state == 0 && !attached && !chip.writes);   // without the boot argument nothing is touched, and it may be asked again
    sleepPossible = true;
    chip.pon[0x11] = 0x40; chip.pon[0x12] = 0x41; chip.pon[0x13] = 0; chip.pon[0x15] = 0;
    chip.disturb = 1;                                   // one read is spoilt by the key poll
    CHECK(pong_sleep_start() == 0 && now().state == 1 && now().channel == 7 && attached == 513 && interest);
    CHECK(chip.pon[0x11] == 0xc0 && chip.pon[0x12] == 0xc1 && chip.pon[0x13] == 0x80 && chip.pon[0x15] == 0x80 && chip.access[7] == 1);
    const unsigned written = chip.writes;
    CHECK(pong_sleep_start() == 0 && chip.writes == written);   // twice is once
    CHECK(given && given->wake_spi_count == 1 && given->wake_spis[0] == 513 && given->tick_s == 1 && power.settings.size() == 4);
    given->tick(); CHECK(fed == 1);

    // Awake: a press is acknowledged, the line drops, other blocks are only cleared.
    chip.press(true); chip.status[40] = 1; CHECK(chip.line());
    handler(nullptr);
    CHECK(!chip.line() && now().interrupts == 1 && now().foreign == 1 && !chip.foreignTouched);
    chip.press(false); CHECK(chip.line()); handler(nullptr); CHECK(!chip.line());

    // Asleep: another block does not wake the phone, the key does, also when it was let go already.
    change(Did, 0, 15);   // what registering brings
    CHECK(!now().wakes && !power.claimed && !power.active);
    change(Will, 15, 9); change(Did, 15, 9);
    CHECK(!sheng_system_sleeping && !now().sleeps);   // still there, only the screen is dark
    interest(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
    CHECK(!sheng_system_sleeping);
    change(Will, 9, 0);
    CHECK(sheng_system_sleeping == 1 && now().sleeps == 1);
    change(Did, 9, 0);
    CHECK(sheng_system_sleeping == 1);
    CHECK(length == 0);   // nothing planned: only the key ends it
    given->prepare();
    chip.status[40] = 1; CHECK(!given->should_wake(513) && !chip.line());
    CHECK(!given->should_wake(240));
    chip.press(true); CHECK(given->should_wake(513) && chip.line());   // stays for the handler after the wake
    given->restore();
    armcpu_sleep_stats.last_reason = 1; armcpu_sleep_stats.asleep_ticks = 19200000ull * 3;
    change(Will, 0, 9);
    CHECK(sheng_system_sleeping == 1 && power.claimed == 1 && power.why == "power key" && !power.active);
    change(Did, 0, 9);
    CHECK(!sheng_system_sleeping && power.claimed == 1 && power.active == 1 && now().wakes == 1 && now().ms == 3000);
    CHECK(said.back() == "pong-sleep: woke by power key after 3000 ms\n");
    change(Will, 9, 15); change(Did, 9, 15);
    CHECK(power.claimed == 1 && power.active == 1 && now().wakes == 1);
    handler(nullptr); chip.press(false); handler(nullptr); CHECK(!chip.line());
    // Pressed and let go before anybody looked.
    change(Will, 9, 0); given->prepare(); chip.press(true); chip.press(false); CHECK(given->should_wake(513)); handler(nullptr); CHECK(!chip.line());
    change(Will, 0, 9); change(Did, 0, 9); CHECK(power.active == 2);

    // The interrupt got lost: a look finds the key held down, or that it was pressed; one from before the sleep does not count.
    chip.press(true); chip.press(false); CHECK(chip.line());
    change(Will, 9, 0); given->prepare(); CHECK(!chip.line() && !given->should_wake(27));
    chip.press(true); CHECK(given->should_wake(27) == 1 && now().source == PongWakeKeySeen);
    chip.press(false); CHECK(given->should_wake(27) == 1);
    armcpu_sleep_stats.last_reason = 1;
    change(Will, 0, 9); change(Did, 0, 9);
    CHECK(power.active == 3 && power.claimed == 3 && power.why == "power key" && said.back().find("power key, seen") != std::string::npos);
    handler(nullptr); CHECK(!chip.line());
    chip.observedStatus = 1 | 4;   // the arbiter refuses: no key
    chip.pon[0x10] |= 0x80; change(Will, 9, 0); given->prepare(); CHECK(!given->should_wake(27) && now().blind == 1 && now().looks == 4); change(Will, 0, 9); change(Did, 0, 9);
    chip.observedStatus = 1; chip.pon[0x10] = 0;
    CHECK(power.active == 3 && power.claimed == 3);

    // The clock: the earliest of macOS's wake-ups counts; it is told "rtc" and decides about the screen itself.
    OSData user = date(today + 3600), house = date(today + 900), service = date(today + 700), never = date(0);
    static_cast<IOPMCalendarStruct *>(const_cast<void *>(never.getBytesNoCopy()))->year = 0;
    OSNumber twenty(20);
    power.set("WakeByCalendarDate", &user); power.set("MaintenanceWakeCalendarDate", &house);
    CHECK(length == 0);   // awake: only noted
    change(Will, 9, 0); CHECK(length == 900 && now().alarm == 900 && said.back() == "pong-sleep: going to sleep, for 900 s at most\n");
    power.set("SleepServiceWakeCalendarKey", &service); CHECK(length == 700);   // still on the way to sleep
    given->prepare(); armcpu_sleep_stats.last_reason = 2; today += 700;
    change(Will, 0, 9); CHECK(power.claimed == 4 && power.why == "rtc");
    change(Did, 0, 9); CHECK(power.active == 3 && said.back().find("clock") != std::string::npos);
    change(Will, 9, 0); CHECK(length == 2900);   // the housekeeping ones are over, the user's stays
    change(Will, 0, 9); change(Did, 0, 9);
    power.set("WakeRelativeToSleep", &twenty); change(Will, 9, 0); CHECK(length == 20); change(Will, 0, 9); change(Did, 0, 9);
    power.set("WakeByCalendarDate", &never); change(Will, 9, 0); CHECK(length == 0);
    power.set("WakeByCalendarDate", &twenty); power.set("WakeRelativeToSleep", &user); CHECK(length == 0);   // not what they should be
    given->prepare(); armcpu_sleep_stats.last_reason = 3; const unsigned claimed = power.claimed;
    change(Will, 0, 9); change(Did, 0, 9);
    CHECK(power.active == 3 && power.claimed == claimed && said.back().find("storm") != std::string::npos && now().sleeps == now().wakes);

    display();
    deep();
    gpus(); calledOff(); limit();

    // A line that never ends is masked, and only then.
    chip.stuck = true;
    unsigned n = 0;
    while (chip.line() && n < 5000) {handler(nullptr); ++n;}
    CHECK(n == 1000 && now().state == -9 && pong_sleep_start() == -9);
    printf("%u checks\n", checks);
}
