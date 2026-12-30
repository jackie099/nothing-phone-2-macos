// SPDX-License-Identifier: BSD-2-Clause-Patent
// System sleep: the wake sources for ArmCpu's platform sleep (boot argument platform-sleep=1), which asks them on the boot core with interrupts
// masked while the other cores are off. After UniXNU-sheng package/ShengSleep.cpp and ButtonProbe.cpp; here without a lid, so the pin
// controller is not touched at all (GPIO 28 to 31 belong to TrustZone, looking at them resets the phone).
// - The power key, by the interrupt of the PMIC arbiter (spmi@c400000, version 7, EE 0): PDC pin 1, SPI 481. While the phone is awake the
//   interrupt is only acknowledged; Panel/PowerKey.h looks at the key itself. Asleep we look too, once a second, in case the interrupt is lost.
// - The clock: macOS's planned wake-ups (alarms, housekeeping, "pmset relative wake SECONDS" for tests). There is no clock chip the kernel could
//   set, ArmCpu's timer runs through the sleep.
// - Once a second the hypervisor's watchdog is fed (pong-ramlog.patch arms it, 32 s). It resets a phone that does not come back.
// Nothing sleeps by itself: macOS decides, "pmset -a disablesleep 1" forbids it, and until root sets kern.pong_sleep=1 there is no wake source.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/IOPMPrivate.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include "PongSleep.h"

// ArmCpuSleep.h
struct armcpu_sleep_board {
    void (*prepare)(void);
    int (*should_wake)(uint32_t);
    void (*restore)(void);
    const uint32_t *wake_spis;
    uint32_t wake_spi_count;
    void (*tick)(void);
    uint32_t tick_s;
};
struct armcpu_sleep_stats {
    uint32_t phase, entries, spurious, last_intid, last_reason, cpu_off_failures;
    uint64_t asleep_ticks;
    uint32_t masked, ticks, unarmed;
};
static_assert(sizeof(armcpu_sleep_board) == 56 && sizeof(armcpu_sleep_stats) == 48, "ArmCpuSleep.h");
extern "C" {
int armcpu_sleep_register(const armcpu_sleep_board *);
uint32_t armcpu_sleep_alarm(int set, uint32_t seconds);
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern volatile struct armcpu_sleep_stats armcpu_sleep_stats;
volatile uint32_t sheng_system_sleeping;   // for ArmCpu: 1 from "the system will sleep" until its programs run again
}

namespace {
constexpr uint64_t kCore = 0xc400000, kConfig = 0xc42d000, kObserver = 0xc440000, kPending = 0xc4c0000, kChannel = 0xc500000, kPdc = 0xb220000;
constexpr uint32_t kPon = 0x013, kMostChannels = 0x400, kObserverStep = 0x20, kChannelStep = 0x1000;
constexpr uint32_t kAccEnable = 0x100, kIrqStatus = 0x104, kIrqClear = 0x108;                                             // of a channel
constexpr uint8_t kLevel = 0x10, kType = 0x11, kHigh = 0x12, kLow = 0x13, kLatchedClear = 0x14, kEnable = 0x15;           // of the PMIC's block
constexpr uint32_t kPdcPin = 1, kPdcEnable = 0x10, kPdcConfig = 0x110, kPdcVersion = 0x1000, kPdcLevelHigh = 4, kPdcOn = 1u << 3;

struct Window {
    volatile uint32_t *va;
    bool open(uint64_t pa, uint64_t bytes) {
        IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        va = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        return va != nullptr;
    }
    uint32_t r(uint32_t offset) const {return va[offset / 4];}
    void w(uint32_t offset, uint32_t value) const {va[offset / 4] = value;}
};
Window observers, channels, pending, pdc;
uint32_t channelCount, key;   // key: the channel of the PON block
pong_sleep_status status;
volatile int source;
uint64_t alarms[PongAlarms];   // UTC, the relative one in seconds from the beginning of the sleep; 0 none

void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
void count(uint32_t &n) {__atomic_fetch_add(&n, 1u, __ATOMIC_RELAXED);}

int finish(const Window &w, uint32_t at) {   // 0 done, 1 late, 2 refused
    for (unsigned i = 0; i < 100000; ++i)
        if (const uint32_t s = w.r(at + 8); s & 1) return s & 0xe ? 2 : 0;
    return 1;
}
int read(uint8_t address, uint8_t *value) {
    const uint32_t at = kObserverStep * key;
    observers.w(at, 1u << 27 | uint32_t(address) << 4);
    const int error = finish(observers, at);
    if (!error) *value = uint8_t(observers.r(at + 0x18));
    return error;
}
int write(uint8_t address, uint8_t value) {
    const uint32_t at = kChannelStep * key;
    channels.w(at + 0x10, value);
    channels.w(at, uint32_t(address) << 4);
    return finish(channels, at);
}
// Panel/PowerKey.h reads the key's level through the same observer channel, every 12 ms at most: two equal answers in a row are ours.
int readAlone(uint8_t address, uint8_t *value) {
    for (unsigned tries = 0; tries < 4; ++tries) {
        uint8_t first = 0;
        int error = read(address, &first);
        if (!error) error = read(address, value);
        if (error) return error;
        if (first == *value) return 0;
    }
    return 3;
}

// Acknowledges what waits behind the arbiter's line, so that the line drops. Asleep, a pressed key stays for the interrupt handler after the
// wake; the answer is then true. Channels of other blocks are only cleared at the arbiter (sheng: reading the registers of a channel that is
// not ours ended in an external abort).
bool acknowledge(bool asleep, bool &ours) {
    bool pressed = false;
    for (uint32_t word = 0; word * 32 < channelCount; ++word) {
        for (uint32_t bits = pending.r(4 * word); bits; bits &= bits - 1) {
            const uint32_t id = word * 32 + uint32_t(__builtin_ctz(bits)), at = kChannelStep * id;
            if (id >= channelCount) break;
            if (id != key) {
                channels.w(at + kIrqClear, 0xff);
                count(status.foreign);
                continue;
            }
            ours = true;
            const uint32_t latched = channels.r(at + kIrqStatus);
            if (asleep) {
                uint8_t level = 0;
                read(kLevel, &level);
                if (pong_sleep_key_wakes(level, latched)) {pressed = true; continue;}
            }
            channels.w(at + kIrqClear, latched);
            if (latched) write(kLatchedClear, uint8_t(latched));
        }
    }
    barrier();
    return pressed;
}
void interrupt(void *) {
    static uint32_t idle;
    bool ours = false;
    acknowledge(false, ours);
    count(status.interrupts);
    if (!pong_sleep_line_broken(&idle, ours)) return;
    pdc.w(kPdcConfig + 4 * kPdcPin, kPdcLevelHigh);
    barrier();
    status.state = -9;
}

int setupKey() {
    Window core, config;
    if (!core.open(kCore, 0x3000) || !config.open(kConfig, 0x4000)) return -2;
    channelCount = core.r(4) & 0x7ff;
    if (core.r(0) >> 28 != 7 || !channelCount || channelCount > kMostChannels) return -3;
    bool found = false;
    for (uint32_t i = 0; i < channelCount; ++i) {
        const uint32_t map = core.r(0x2000 + 4 * i);
        // Bit 24: the interrupts of this channel are its owner's.
        if (map && (map >> 8 & 0xfff) == kPon && (map & 1u << 24) && !(config.r(4 * i) & 7)) {key = i; found = true;}
    }
    if (!found) return -4;
    if (!observers.open(kObserver, 0x8000) || !pending.open(kPending, 0x1000) || !pdc.open(kPdc, 0x2000) ||
        !channels.open(kChannel, uint64_t(kChannelStep) * channelCount)) return -2;
    uint8_t type = 0, high = 0, low = 0;
    if (readAlone(kType, &type) || readAlone(kHigh, &high) || readAlone(kLow, &low)) return -5;
    const uint8_t bit = PONG_SLEEP_KEY_BIT;   // both edges; nothing else of the block is changed
    if (write(kType, type | bit) || write(kHigh, high | bit) || write(kLow, low | bit) || write(kLatchedClear, bit) || write(kEnable, bit)) return -6;
    channels.w(kChannelStep * key + kAccEnable, 1);
    status.pdc = pdc.r(kPdcVersion);
    if (status.pdc >= 0x30200) {
        pdc.w(kPdcConfig + 4 * kPdcPin, kPdcOn | kPdcLevelHigh);
    } else {
        pdc.w(kPdcConfig + 4 * kPdcPin, kPdcLevelHigh);
        pdc.w(kPdcEnable, pdc.r(kPdcEnable) | 1u << kPdcPin);
    }
    barrier();
    status.channel = key;
    return armcpu_spi_attach(PONG_SLEEP_KEY_INTID, false, interrupt, nullptr, nullptr, nullptr) ? -7 : 0;
}

// The boot core alone, interrupts masked.
void prepare() {
    source = PongWakeNone;
    // A press from before whose interrupt was lost would end every sleep at its first look.
    if (const uint32_t old = channels.r(kChannelStep * key + kIrqStatus)) {
        channels.w(kChannelStep * key + kIrqClear, old);
        write(kLatchedClear, uint8_t(old));
    }
}
void restore() {}
int shouldWake(uint32_t intid) {
    bool ours = false;
    if (intid == PONG_SLEEP_LOOK) {
        uint8_t level = 0;
        ++status.looks;
        if (read(kLevel, &level)) {level = 0; ++status.blind;}
        if (!pong_sleep_key_wakes(level, channels.r(kChannelStep * key + kIrqStatus))) return 0;
        source = PongWakeKeySeen;
        return 1;
    }
    if (intid != PONG_SLEEP_KEY_INTID || !acknowledge(true, ours)) return 0;
    source = PongWakeKey;
    return 1;
}
void feed() {
    register uint64_t x0 __asm__("x0") = 0x86000007;   // Gunyah: GH_WDT_PET
    register uint64_t x1 __asm__("x1") = 0;
    register uint64_t x2 __asm__("x2") = 0;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
                     "x15", "x16", "x17", "memory");
}
const uint32_t wakeSources[] = {PONG_SLEEP_KEY_INTID};
const armcpu_sleep_board board = {prepare, shouldWake, restore, wakeSources, 1, feed, 1};

// macOS says when it wants to be woken: before every sleep, and for the user's alarms whenever they change. IOPMrootDomain keeps the reason.
void setAlarm() {
    clock_sec_t now;
    clock_usec_t part;
    clock_get_calendar_microtime(&now, &part);
    status.alarm = pong_sleep_length(alarms, now);
    armcpu_sleep_alarm(1, status.alarm);
}
IOReturn alarmChanged(OSObject *, const OSSymbol *, OSObject *value, uintptr_t which) {
    uint64_t at = 0;
    if (which == PongAlarmRelative) {
        if (const OSNumber *n = OSDynamicCast(OSNumber, value)) at = n->unsigned32BitValue();
    } else if (const OSData *data = OSDynamicCast(OSData, value); data && data->getLength() == sizeof(IOPMCalendarStruct)) {
        const auto *c = static_cast<const IOPMCalendarStruct *>(data->getBytesNoCopy());
        at = pong_sleep_seconds(c->year, c->month, c->day, c->hour, c->minute, c->second);
    }
    alarms[which] = at;
    if (__atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) setAlarm();
    return kIOReturnSuccess;
}
bool takeAlarms(IOPMrootDomain *root) {
    static const char *const names[PongAlarms] = {kIOPMSettingDebugWakeRelativeKey, kIOPMSettingAutoWakeCalendarKey,
                                                  kIOPMSettingMaintenanceWakeCalendarKey, kIOPMSettingSleepServiceWakeCalendarKey};
    static OSObject *handles[PongAlarms];
    for (unsigned i = 0; i < PongAlarms; ++i) {
        const OSSymbol *const list[] = {OSSymbol::withCString(names[i]), nullptr};
        if (!list[0] || root->registerPMSettingController(const_cast<const OSSymbol **>(list), alarmChanged, nullptr, i, &handles[i])) return false;
    }
    return true;
}

// Root domain's messages to drivers. Every change of what the system can do comes as a capability change; a dark wake (only for housekeeping,
// macOS sleeps again soon) sends nothing else. macOS decides on a full wake itself, but it has to hear that there is a user.
IOReturn sleepWake(void *, void *, natural_t message, IOService *, void *argument, vm_size_t) {
    if (message != kIOMessageSystemCapabilityChange || !argument) return kIOReturnSuccess;
    const auto &change = *static_cast<const IOPMSystemCapabilityChangeParameters *>(argument);
    const bool will = change.changeFlags & kIOPMSystemCapabilityWillChange;
    const bool from = change.fromCapabilities & kIOPMSystemCapabilityCPU, to = change.toCapabilities & kIOPMSystemCapabilityCPU;
    if (will && !to) {
        source = PongWakeNone;
        __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
        setAlarm();
        count(status.sleeps);
        IOLog("pong-sleep: going to sleep, for %u s at most\n", status.alarm);
    }
    // Registering brings a first message about what the system can do already: that is no wake.
    if (!to || from || !__atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE)) return kIOReturnSuccess;
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const uint32_t reason = armcpu_sleep_stats.last_reason;
    if (will) {
        // "rtc" makes macOS look up which wake-up it was, and whether that one lights the screen.
        if (source) root->claimSystemWakeEvent(root, kIOPMWakeEventSource, "power key");
        else if (reason == PongArmWakeTimer) root->claimSystemWakeEvent(root, kIOPMWakeEventSource, "rtc");
        // macOS plans these anew before each sleep.
        alarms[PongAlarmRelative] = alarms[PongAlarmMaintenance] = alarms[PongAlarmService] = 0;
        return kIOReturnSuccess;
    }
    __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
    count(status.wakes);
    if (source) root->requestUserActive(root, "power key");
    IOLog("pong-sleep: woke by %s after %llu ms\n", pong_sleep_woke_by(reason, source), armcpu_sleep_stats.asleep_ticks / 19200);
    return kIOReturnSuccess;   // maxWaitForReply stays 0: nothing to wait for
}
}

extern "C" int pong_sleep_start(void) {   // PongSleepControl.c, one at a time
    if (status.state > 0) return 0;
    if (status.state < 0) return status.state;
    if (armcpu_sleep_register(&board)) return -1;   // not started with platform-sleep=1; may be asked again
    int state = setupKey();
    if (!state && !registerPrioritySleepWakeInterest(sleepWake, nullptr, nullptr)) state = -8;
    if (!state && !takeAlarms(IOService::getPMRootDomain())) state = -10;
    status.state = state ? state : 1;
    return state;
}
extern "C" void pong_sleep_get(pong_sleep_status *to) {
    const volatile struct armcpu_sleep_stats &cpu = armcpu_sleep_stats;
    *to = status;
    to->source = source;
    to->phase = cpu.phase; to->entries = cpu.entries; to->reason = cpu.last_reason; to->intid = cpu.last_intid;
    to->spurious = cpu.spurious; to->masked = cpu.masked; to->ticks = cpu.ticks; to->unarmed = cpu.unarmed; to->failures = cpu.cpu_off_failures;
    to->ms = cpu.asleep_ticks / 19200;
}
