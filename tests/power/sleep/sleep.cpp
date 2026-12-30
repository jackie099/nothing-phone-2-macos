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
enum {kIOReturnSuccess = 0, kIOMessageSystemWillSleep = 1, kIOMessageSystemCapabilityChange,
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

// ---- the arbiter: channel 7 is the key's, 5 and 9 carry the same address for another owner or without interrupts, 40 is another block's ----
constexpr uint64_t CORE = 0xc400000, CONFIG = 0xc42d000, OBS = 0xc440000, PEND = 0xc4c0000, CHAN = 0xc500000, PDC = 0xb220000;
struct Arbiter {
    uint32_t version = 0x70000000, channels = 64, pdcVersion = 0x30200;
    std::map<uint32_t, uint32_t> map{{5, 1u << 24 | 0x013 << 8}, {7, 1u << 24 | 0x013 << 8}, {9, 0x013 << 8}, {40, 1u << 24 | 0x18d << 8}}, owner{{5, 1}, {7, 0}, {9, 0}, {40, 0}};
    uint8_t pon[256] = {};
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
    if (base == OBS) {CHECK(at / 0x20 == 7); return at % 0x20 == 8 ? chip.observedStatus : chip.observed;}
    CHECK(base == CHAN);
    if (at / 0x1000 != 7) ++chip.foreignTouched;   // reading a channel that is not ours can end in an abort
    return at % 0x1000 == 0x104 ? chip.status[at / 0x1000] : at % 0x1000 == 8 ? chip.writeStatus : 0;
}
static void sim_write(uint64_t base, uint32_t at, uint32_t value) {
    CHECK(base != CORE && base != CONFIG && base != PEND);
    if (base == PDC) {chip.pdc[at] = value; return;}
    if (base == OBS) {
        CHECK(at == 0x20 * 7 && value >> 27 == 1);
        chip.observed = chip.pon[value >> 4 & 0xff];
        if (chip.disturb) {--chip.disturb; chip.observed = chip.pon[0x10];}   // the key poll came in between
        return;
    }
    const uint32_t id = at / 0x1000, reg = at % 0x1000;
    if (reg == 0x108) {chip.status[id] &= ~value; return;}
    CHECK(id == 7);   // nothing else of another block's channel is written
    if (reg == 0x10) chip.wdata = value;
    else if (reg == 0x100) chip.access[id] = value;
    else if (reg == 0) {
        CHECK(value >> 27 == 0);
        ++chip.writes;
        chip.writeStatus = chip.refuse ? 1 | 4 : 1;
        if (!chip.refuse && (value >> 4 & 0xff) != 0x14) chip.pon[value >> 4 & 0xff] = uint8_t(chip.wdata);
    } else CHECK(!"a register of the channel nobody asked for");
}
static uint32_t attached; static void (*handler)(void *); static unsigned fed;
#include "PongSleep.inc"
static const armcpu_sleep_board *given; static bool sleepPossible = true;
volatile struct armcpu_sleep_stats armcpu_sleep_stats;
extern "C" int armcpu_sleep_register(const armcpu_sleep_board *b) {if (!sleepPossible) return 46; given = b; return 0;}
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
    CHECK(pong_sleep_length(none, 100) == 0 && pong_sleep_length(past, 100) == 0 && pong_sleep_length(some, 100) == 60 && pong_sleep_length(soon, 100) == 30 && pong_sleep_length(late, 100) == 60);
    const uint64_t far[PongAlarms] = {0, 1ull << 40, 0, 0};
    CHECK(pong_sleep_length(far, 100) == 0x7fffffff);
}

int main() {
    clocks();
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

    // A line that never ends is masked, and only then.
    chip.stuck = true;
    unsigned n = 0;
    while (chip.line() && n < 5000) {handler(nullptr); ++n;}
    CHECK(n == 1000 && now().state == -9 && pong_sleep_start() == -9);
    printf("%u checks\n", checks);
}
