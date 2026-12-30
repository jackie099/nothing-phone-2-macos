// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongSleep.cpp against a made-up PMIC arbiter and power manager. sleep.py prepares the file: registers go through the functions here.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
struct IOPMrootDomain {
    unsigned active = 0, claimed = 0;
    void requestUserActive(IOPMrootDomain *, const char *) {++active;}
    void claimSystemWakeEvent(IOPMrootDomain *, unsigned, const char *) {++claimed;}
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
extern "C" int armcpu_spi_attach(uint32_t id, bool edge, void (*f)(void *), void *, uint32_t *, uint64_t *) {CHECK(!edge); attached = id; handler = f; return 0;}
static pong_sleep_status now() {pong_sleep_status s; pong_sleep_get(&s); return s;}

// What macOS can do before and after: 0 asleep, 9 dark wake, 15 awake.
static void change(unsigned flags, unsigned from, unsigned to) {
    IOPMSystemCapabilityChangeParameters c = {1, 0, flags, 0, from, to};
    interest(nullptr, nullptr, kIOMessageSystemCapabilityChange, nullptr, &c, sizeof c);
    CHECK(!c.maxWaitForReply);
}
enum {Will = 1, Did = 2};

int main() {
    sleepPossible = false;
    CHECK(pong_sleep_start() == -1 && now().state == 0 && !attached && !chip.writes);   // without the boot argument nothing is touched, and it may be asked again
    sleepPossible = true;
    chip.pon[0x11] = 0x40; chip.pon[0x12] = 0x41; chip.pon[0x13] = 0; chip.pon[0x15] = 0;
    chip.disturb = 1;                                   // one read is spoilt by the key poll
    CHECK(pong_sleep_start() == 0 && now().state == 1 && now().channel == 7 && attached == 513 && interest);
    CHECK(chip.pon[0x11] == 0xc0 && chip.pon[0x12] == 0xc1 && chip.pon[0x13] == 0x80 && chip.pon[0x15] == 0x80 && chip.access[7] == 1);
    const unsigned written = chip.writes;
    CHECK(pong_sleep_start() == 0 && chip.writes == written);   // twice is once
    CHECK(given && given->wake_spi_count == 1 && given->wake_spis[0] == 513 && given->tick_s == 10);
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
    given->prepare();
    chip.status[40] = 1; CHECK(!given->should_wake(513) && !chip.line());
    CHECK(!given->should_wake(240));
    chip.press(true); CHECK(given->should_wake(513) && chip.line());   // stays for the handler after the wake
    given->restore();
    armcpu_sleep_stats.last_reason = 1; armcpu_sleep_stats.asleep_ticks = 19200000ull * 3;
    change(Will, 0, 9);
    CHECK(sheng_system_sleeping == 1 && power.claimed == 1 && !power.active);
    change(Did, 0, 9);
    CHECK(!sheng_system_sleeping && power.claimed == 1 && power.active == 1 && now().wakes == 1 && now().ms == 3000);
    CHECK(said.back() == "pong-sleep: woke by power key after 3000 ms\n");
    change(Will, 9, 15); change(Did, 9, 15);
    CHECK(power.claimed == 1 && power.active == 1 && now().wakes == 1);
    handler(nullptr); chip.press(false); handler(nullptr); CHECK(!chip.line());
    // Pressed and let go before anybody looked.
    change(Will, 9, 0); given->prepare(); chip.press(true); chip.press(false); CHECK(given->should_wake(513)); handler(nullptr); CHECK(!chip.line());
    change(Will, 0, 9); change(Did, 0, 9); CHECK(power.active == 2);

    // The alarm brings the screen back as well, and claims nothing. A wake by anything else stays dark.
    change(Will, 9, 0); given->prepare(); armcpu_sleep_stats.last_reason = 2;
    change(Will, 0, 9); change(Did, 0, 9);
    CHECK(power.claimed == 2 && power.active == 3 && said.back().find("alarm") != std::string::npos);
    change(Will, 9, 0); given->prepare(); armcpu_sleep_stats.last_reason = 3;
    change(Will, 0, 9); change(Did, 0, 9);
    CHECK(power.active == 3 && said.back().find("storm") != std::string::npos && now().sleeps == 4 && now().wakes == 4);

    // A line that never ends is masked, and only then.
    chip.stuck = true;
    unsigned n = 0;
    while (chip.line() && n < 5000) {handler(nullptr); ++n;}
    CHECK(n == 1000 && now().state == -9 && pong_sleep_start() == -9);
    printf("%u checks\n", checks);
}
