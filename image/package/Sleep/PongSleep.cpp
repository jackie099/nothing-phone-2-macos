// SPDX-License-Identifier: BSD-2-Clause-Patent
// System sleep: the wake sources for ArmCpu's platform sleep (boot argument platform-sleep=1), which asks them on the boot core with interrupts
// masked while the other cores are off. After UniXNU-sheng package/ShengSleep.cpp and ButtonProbe.cpp; here without a lid, so the pin
// controller is not touched at all (GPIO 28 to 31 belong to TrustZone, looking at them resets the phone).
// - The power key, by the interrupt of the PMIC arbiter (spmi@c400000, version 7, EE 0): PDC pin 1, SPI 481. While the phone is awake the
//   interrupt is only acknowledged; Panel/PowerKey.h looks at the key itself. Asleep we look too, once a second, in case the interrupt is lost.
// - The clock: macOS's planned wake-ups (alarms, housekeeping, "pmset relative wake SECONDS" for tests). ArmCpu's timer runs through an ordinary
//   sleep. In a deep one (kern.pong_sleep_deep: a PSCI power state) the core and its timer have no power: there the clock in the power chip rings
//   (PMK8350, Linux: rtc-pm8xxx.c), on the same line as the key.
// - Once a second the hypervisor's watchdog is fed (pong-ramlog.patch arms it, 32 s). It resets a phone that does not come back. Nobody can feed it
//   in a deep sleep: that one is either shorter than the watchdog's patience, or the watchdog rests too (kern.pong_sleep_dog=0).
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
#include "PongDispCold.h"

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
int armcpu_sleep_register_deep(int (*suspend)(void), void (*resume)(void));
int armcpu_sleep_psci_control(int set, uint32_t state);
int armcpu_psci_osi_control(int set, int value);
extern volatile uint32_t armcpu_sleep_deep[8], armcpu_sleep_deep_gicd[2];
extern volatile int32_t armcpu_psci[4], armcpu_psci_osi[3];
int pong_sleep_votes_write(unsigned may);
void pong_sleep_votes_drop(void);
bool pong_sleep_votes_wanted(void);
bool pong_wifi_sleep(bool down), pong_wifi_rests(void);   // Wifi/drivers/PongWifi/Worker.h
bool pong_usb_sleep(bool down), pong_usb_rests(void);     // Adsp/PongUsbRole.c
bool pong_iris_busy(void), pong_camera_busy(void);
void pong_torch_off(void);                                // Lights/PongTorch.c
unsigned slpi_dsps_awake(void);
int pong_ufs_park_ready(void), pong_ufs_park(int stop), pong_ufs_unpark(void);
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
extern volatile struct armcpu_sleep_stats armcpu_sleep_stats;
int pong_panel_get(int);   // Panel/Panel.h
int pong_gpu_park(int on, uint32_t ms) __attribute__((weak_import));   // PongAdrenoPlatform.cpp, in an image with the GPU's driver
volatile uint32_t sheng_system_sleeping;   // for ArmCpu: 1 from "the system will sleep" until its programs run again
}

namespace {
constexpr uint64_t kCore = 0xc400000, kConfig = 0xc42d000, kObserver = 0xc440000, kPending = 0xc4c0000, kChannel = 0xc500000, kPdc = 0xb220000;
constexpr uint32_t kPon = 0x013, kClock = 0x061, kRing = 0x062, kMostChannels = 0x400, kObserverStep = 0x20, kChannelStep = 0x1000;
constexpr uint32_t kAccEnable = 0x100, kIrqStatus = 0x104, kIrqClear = 0x108;                                             // of a channel
constexpr uint8_t kLevel = 0x10, kType = 0x11, kHigh = 0x12, kLow = 0x13, kLatchedClear = 0x14, kEnable = 0x15;           // of the PMIC's block
constexpr uint8_t kClockControl = 0x46, kClockTime = 0x48, kRingTime = 0x40, kRingControl = 0x46, kRingClear = 0x48, kClockOn = 0x80, kRingBit = 2;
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
uint32_t channelCount, key, clockTime, ring;   // the channels of the blocks with the key, the time and the alarm
bool canRing, dogStopped, down;
pong_sleep_status status;
volatile int source, displayToo;
uint64_t alarms[PongAlarms];   // UTC, the relative one in seconds from the beginning of the sleep; 0 none

void barrier() {__asm__ volatile("dsb sy" ::: "memory");}
void count(uint32_t &n) {__atomic_fetch_add(&n, 1u, __ATOMIC_RELAXED);}

int finish(const Window &w, uint32_t at) {   // 0 done, 1 late, 2 refused
    for (unsigned i = 0; i < 100000; ++i)
        if (const uint32_t s = w.r(at + 8); s & 1) return s & 0xe ? 2 : 0;
    return 1;
}
int readWord(uint32_t channel, uint8_t address, uint32_t bytes, uint32_t *value) {
    const uint32_t at = kObserverStep * channel;
    observers.w(at, 1u << 27 | uint32_t(address) << 4 | (bytes - 1));
    const int error = finish(observers, at);
    if (!error) *value = observers.r(at + 0x18) & (bytes < 4 ? (1u << 8 * bytes) - 1 : ~0u);
    return error;
}
int writeWord(uint32_t channel, uint8_t address, uint32_t bytes, uint32_t value) {
    const uint32_t at = kChannelStep * channel;
    channels.w(at + 0x10, value);
    channels.w(at, uint32_t(address) << 4 | (bytes - 1));
    return finish(channels, at);
}
int read(uint8_t address, uint8_t *value) {
    uint32_t word = 0;
    const int error = readWord(key, address, 1, &word);
    if (!error) *value = uint8_t(word);
    return error;
}
int write(uint8_t address, uint8_t value) {return writeWord(key, address, 1, value);}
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
// wake, as does the clock's ring; the answer says which it was, the key first. Channels of other blocks are only cleared at the arbiter (sheng: reading the registers of a channel that is
// not ours ended in an external abort).
pong_wake acknowledge(bool asleep, bool &ours) {
    pong_wake woke = PongWakeNone;
    for (uint32_t word = 0; word * 32 < channelCount; ++word) {
        for (uint32_t bits = pending.r(4 * word); bits; bits &= bits - 1) {
            const uint32_t id = word * 32 + uint32_t(__builtin_ctz(bits)), at = kChannelStep * id;
            if (id >= channelCount) break;
            if (canRing && id == ring) {
                ours = true;
                if (asleep) {
                    if (!woke) woke = PongWakeClock;
                    continue;
                }
                channels.w(at + kIrqClear, 0xff);
                writeWord(ring, kLatchedClear, 1, kRingBit);
                count(status.rings);
                continue;
            }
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
                if (pong_sleep_key_wakes(level, latched)) {woke = PongWakeKey; continue;}
            }
            channels.w(at + kIrqClear, latched);
            if (latched) write(kLatchedClear, uint8_t(latched));
        }
    }
    barrier();
    return woke;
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

// The clock counts seconds. Read again until the bytes belong together.
bool seconds(uint32_t *now) {
    uint32_t before = 0;
    for (unsigned tries = 0; tries < 4; ++tries)
        if (!readWord(clockTime, kClockTime, 4, &before) && !readWord(clockTime, kClockTime, 4, now) && *now - before <= 1) return true;
    return false;
}
// Rings after so many seconds, 0 never. True when the chip says so itself.
bool setRing(uint32_t after) {
    uint32_t control = 0, now = 0, set = 0;
    if (readWord(ring, kRingControl, 1, &control) || writeWord(ring, kRingControl, 1, control & ~uint32_t(kClockOn)) || writeWord(ring, kRingClear, 1, 1) ||
        writeWord(ring, kLatchedClear, 1, kRingBit)) return false;
    channels.w(kChannelStep * ring + kIrqClear, 0xff);
    if (!after) return true;
    if (!seconds(&now) || writeWord(ring, kRingTime, 4, now + after) || writeWord(ring, kRingControl, 1, control | kClockOn)) return false;
    if (readWord(ring, kRingTime, 4, &set) || set != now + after || readWord(ring, kRingControl, 1, &control) || !(control & kClockOn)) return false;
    return seconds(&now) && int32_t(set - now) > 0;   // it compares, so a moment already over never rings
}
bool setupRing() {
    uint32_t control = 0, type = 0, high = 0, low = 0;
    if (readWord(clockTime, kClockControl, 1, &control) || !(control & kClockOn)) return false;
    if (readWord(ring, kType, 1, &type) || readWord(ring, kHigh, 1, &high) || readWord(ring, kLow, 1, &low)) return false;
    if (writeWord(ring, kType, 1, type | kRingBit) || writeWord(ring, kHigh, 1, high | kRingBit) || writeWord(ring, kLow, 1, low & ~uint32_t(kRingBit)) ||
        writeWord(ring, kLatchedClear, 1, kRingBit) || writeWord(ring, kEnable, 1, kRingBit)) return false;
    channels.w(kChannelStep * ring + kAccEnable, 1);
    return true;
}

int setupKey() {
    Window core, config;
    if (!core.open(kCore, 0x3000) || !config.open(kConfig, 0x4000)) return -2;
    channelCount = core.r(4) & 0x7ff;
    if (core.r(0) >> 28 != 7 || !channelCount || channelCount > kMostChannels) return -3;
    bool found = false, clock = false, rings = false;
    for (uint32_t i = 0; i < channelCount; ++i) {
        const uint32_t map = core.r(0x2000 + 4 * i);
        // Bit 24: the interrupts of this channel are its owner's.
        const bool mine = map && (map & 1u << 24) && !(config.r(4 * i) & 7);
        if (mine && (map >> 8 & 0xfff) == kPon) {key = i; found = true;}
        if (mine && (map >> 8 & 0xfff) == kRing) {ring = i; rings = true;}
        if (map && (map >> 8 & 0xfff) == kClock) {clockTime = i; clock = true;}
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
    if (clock && rings) canRing = setupRing();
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
void restore() {if (canRing) setRing(0);}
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
    if (intid != PONG_SLEEP_KEY_INTID) return 0;
    const pong_wake woke = acknowledge(true, ours);
    if (woke) source = woke;
    return woke != PongWakeNone;
}
// The hypervisor's watchdog (Linux: gunyah_wdt.c).
enum : uint64_t {DogControl = 0x86000005, DogStatus = 0x86000006, DogFood = 0x86000007, DogTime = 0x86000008, DogOff = 2, DogOn = 3};
int32_t dog(uint64_t what, uint64_t a = 0, uint64_t b = 0, uint64_t *answer = nullptr) {
    register uint64_t x0 __asm__("x0") = what;
    register uint64_t x1 __asm__("x1") = a;
    register uint64_t x2 __asm__("x2") = b;
    register uint64_t x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
                     "x15", "x16", "x17", "memory");
    if (answer) *answer = x1;
    return int32_t(x0);
}
void feed() {dog(DogFood);}
// First of all the requests of the sleep, then the disk: without it nothing else would come back.
void back() {
    pong_sleep_votes_drop();
    if (status.parked == -8) return;
    status.unparked = pong_ufs_unpark();
    if (status.unparked < 0) panic("the flash did not come back from a deep sleep: %d (parked %d)", status.unparked, status.parked);
}
// The last core asks. The two DSPs wake for a moment several times a second.
uint32_t whoIsBusy() {
    uint32_t busy = (pong_wifi_rests() ? 0 : PongBusyWifi) | (pong_usb_rests() ? 0 : PongBusyUsb) | (pong_iris_busy() ? PongBusyVideo : 0) |
                    (pong_camera_busy() ? PongBusyCamera : 0) | (status.parked ? PongBusyFlash : 0);
    unsigned dsps = 3;
    for (unsigned ms = 0; dsps && ms < 1500; ++ms) {
        dsps = slpi_dsps_awake();
        if (dsps) IODelay(1000);
    }
    return busy | (dsps & 1 ? PongBusyAudio : 0) | (dsps & 2 ? PongBusySensors : 0);
}
// Before a deep sleep. Not 0: this one stays an ordinary sleep.
int suspendTick() {
    if (!pong_sleep_deep_allowed(status.alarm, status.dogRests, canRing) || (status.alarm && !setRing(status.alarm))) {
        count(status.refused);
        return -1;
    }
    status.parked = -8;   // not asked
    if (armcpu_sleep_psci_control(0, 0) == 0x4100c344) {   // the only state in which anybody applies votes
        if (status.flash) status.parked = pong_ufs_park(status.flash > 1);
        status.busy = whoIsBusy();
        status.votes = pong_sleep_votes_write(pong_sleep_may(status.busy, status.flash > 1 && !status.parked, !status.gpuAnswer, pong_dispcold_off()));
    }
    feed();
    if (!status.dogRests) return 0;
    uint64_t runs = 1;
    dog(DogControl, DogOff);
    dogStopped = !dog(DogStatus, 0, 0, &runs) && !(runs & 1);
    if (dogStopped) return 0;
    count(status.refused);
    back();
    return -1;
}
void resumeTick() {
    back();
    if (dogStopped) {
        dogStopped = false;
        status.dogBack = dog(DogTime, 30000, 32000);   // as at the start, pong-ramlog.patch
        if (!status.dogBack) status.dogBack = dog(DogControl, DogOn);
    }
    feed();
}
const uint32_t wakeSources[] = {PONG_SLEEP_KEY_INTID};
const armcpu_sleep_board board = {prepare, shouldWake, restore, wakeSources, 1, feed, 1};

// macOS says when it wants to be woken: before every sleep, and for the user's alarms whenever they change. IOPMrootDomain keeps the reason.
void setAlarm() {
    clock_sec_t now;
    clock_usec_t part;
    clock_get_calendar_microtime(&now, &part);
    status.alarm = pong_sleep_length(alarms, now, status.keyed ? 0 : status.longest);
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

// kern.pong_sleep_display: the display's power may go once the panel sleeps (State 3), which macOS asked for just before. If it does not get
// there, or something refuses, the display side stays on through this sleep.
void displayDown() {
    if (!displayToo) return;
    for (unsigned ms = 0; ms < 2000 && pong_panel_get(4) != 3; ms += 20) IOSleep(20);
    IOLog("pong-sleep: display off %d\n", pong_dispcold_save());
}
// Before anybody draws. The panel's worker asks once more before it lights the panel.
void displayUp() {
    int rc = pong_dispcold_restore();
    if (rc < 0) rc = pong_dispcold_restore();
    if (rc) IOLog("pong-sleep: display on again %d\n", rc);
}

// The only state in which our requests go. Wi-Fi and the USB port, with whatever hangs on them, are gone for as long as it lasts.
bool deepest() {return armcpu_sleep_psci_control(0, 0) == 0x4100c344 && pong_sleep_votes_wanted();}

// Down with everything that a sleep takes away, and up again, once each: the kernel's messages may skip a step (a sleep called off at the last moment).
void goDown() {
    source = PongWakeNone;
    __atomic_store_n(&sheng_system_sleeping, 1u, __ATOMIC_RELEASE);
    setAlarm();
    count(status.sleeps);
    IOLog("pong-sleep: going to sleep, for %u s at most\n", status.alarm);
    down = true;
    pong_torch_off();
    if (deepest()) (void)pong_wifi_sleep(true);
    // The programs have agreed to the sleep already, so little or nothing is left for the GPU to do.
    status.gpuAnswer = -8;
    if (status.gpuRests && &pong_gpu_park != nullptr) {
        status.gpuAnswer = pong_gpu_park(1, 500);
        IOLog("pong-sleep: GPU %s\n", status.gpuAnswer ? "stays on" : "off");
    }
    displayDown();
    if (deepest()) (void)pong_usb_sleep(true);
}
void comeUp() {
    if (!down) return;
    down = false;
    if (&pong_gpu_park != nullptr) (void)pong_gpu_park(0, 0);   // on its own thread, beside the rest of the wake; nothing if it was not off
    displayUp();
    (void)pong_usb_sleep(false);
    (void)pong_wifi_sleep(false);
}
void awake(IOPMrootDomain *root) {
    comeUp();
    __atomic_store_n(&sheng_system_sleeping, 0u, __ATOMIC_RELEASE);
    count(status.wakes);
    if (pong_sleep_by_user(source)) {
        count(status.keyed);
        root->requestUserActive(root, "power key");
    }
    IOLog("pong-sleep: woke by %s after %llu ms\n", pong_sleep_woke_by(armcpu_sleep_stats.last_reason, source), armcpu_sleep_stats.asleep_ticks / 19200);
}

// Root domain's messages to drivers. Every change of what the system can do comes as a capability change; a dark wake (only for housekeeping,
// macOS sleeps again soon) sends nothing else. macOS decides on a full wake itself, but it has to hear that there is a user.
IOReturn sleepWake(void *, void *, natural_t message, IOService *, void *argument, vm_size_t) {
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const bool asleep = __atomic_load_n(&sheng_system_sleeping, __ATOMIC_ACQUIRE);
    if (asleep && (message == kIOMessageSystemWillNotSleep || message == kIOMessageSystemHasPoweredOn)) awake(root);
    if (message != kIOMessageSystemCapabilityChange || !argument) return kIOReturnSuccess;
    const auto &change = *static_cast<const IOPMSystemCapabilityChangeParameters *>(argument);
    const bool will = change.changeFlags & kIOPMSystemCapabilityWillChange;
    const bool from = change.fromCapabilities & kIOPMSystemCapabilityCPU, to = change.toCapabilities & kIOPMSystemCapabilityCPU;
    if (will && !to) {
        goDown();
        return kIOReturnSuccess;
    }
    // Registering brings a first message about what the system can do already: that is no wake.
    if (!to || from || !asleep) return kIOReturnSuccess;
    if (!will) {
        awake(root);
        return kIOReturnSuccess;   // maxWaitForReply stays 0: nothing to wait for
    }
    comeUp();
    // "rtc" makes macOS look up which wake-up it was, and whether that one lights the screen.
    if (pong_sleep_by_user(source)) root->claimSystemWakeEvent(root, kIOPMWakeEventSource, "power key");
    else if (pong_sleep_by_clock(armcpu_sleep_stats.last_reason, source)) root->claimSystemWakeEvent(root, kIOPMWakeEventSource, "rtc");
    // macOS plans these anew before each sleep.
    alarms[PongAlarmRelative] = alarms[PongAlarmMaintenance] = alarms[PongAlarmService] = 0;
    return kIOReturnSuccess;
}
}

extern "C" int pong_sleep_start(void) {   // PongSleepControl.c, one at a time
    if (status.state > 0) return 0;
    if (status.state < 0) return status.state;
    if (armcpu_sleep_register(&board) || armcpu_sleep_register_deep(suspendTick, resumeTick)) return -1;   // not started with platform-sleep=1; may be asked again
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
    to->canRing = canRing;
    for (unsigned i = 0; i < 8; ++i) to->deep[i] = armcpu_sleep_deep[i];
    for (unsigned i = 0; i < 2; ++i) to->gic[i] = armcpu_sleep_deep_gicd[i];
    for (unsigned i = 0; i < 3; ++i) {to->osi[i] = armcpu_psci_osi[i]; to->psci[i] = armcpu_psci[i + 1];}
}
extern "C" int pong_sleep_deep(int set, uint32_t state) {return armcpu_sleep_psci_control(set, state);}
extern "C" int pong_sleep_osi(int set, int value) {return armcpu_psci_osi_control(set, value);}
extern "C" int pong_sleep_flash(int set, int how) {
    if (set && how && pong_ufs_park_ready()) return -1;
    if (set) status.flash = how;
    return status.flash;
}
extern "C" int pong_sleep_display(int set, int on) {
    if (set) displayToo = on;
    return displayToo;
}
extern "C" int pong_sleep_dog(int set, int runs) {
    if (set) status.dogRests = !runs;
    return !status.dogRests;
}
extern "C" int pong_sleep_gpu(int set, int rests) {
    if (set) status.gpuRests = rests;
    return status.gpuRests;
}
// Until the key has ended a sleep no other lasts longer (setAlarm), 0: no limit.
extern "C" void pong_sleep_longest(uint32_t most) {status.longest = most;}
// For tests: the clock rings while the phone is awake (kern.pong_sleep_stats counts it), 0 takes it back.
extern "C" int pong_sleep_ring(uint32_t after) {
    const boolean_t enabled = ml_set_interrupts_enabled(false);
    const bool done = status.state > 0 && canRing && setRing(after);
    ml_set_interrupts_enabled(enabled);
    return done ? 0 : -1;
}
