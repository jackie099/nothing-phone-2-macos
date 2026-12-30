// SPDX-License-Identifier: BSD-2-Clause-Patent
// What system sleep decides, without the hardware (after UniXNU-sheng package/ShengSleep.h, without its lid), and what the control shows.
#ifndef PONG_SLEEP_H
#define PONG_SLEEP_H
#include <stdint.h>

#define PONG_SLEEP_KEY_INTID (32u + 481u)   // the PMIC arbiter's interrupt (PDC pin 1), with the PMK8350's power key behind it
#define PONG_SLEEP_KEY_BIT 0x80u            // interrupt 7 of its PON block
#define PONG_SLEEP_IDLE_LIMIT 1000u
#define PONG_SLEEP_LOOK 27u                 // what ArmCpu asks about after each tick: its own timer, no wake source of ours

#define PONG_SLEEP_DOG_SECONDS 25u          // the hypervisor's watchdog bites after 32

enum pong_wake {PongWakeNone, PongWakeKey, PongWakeKeySeen, PongWakeClock};   // Seen: not by its interrupt, but by looking once a second
enum pong_alarm {PongAlarmRelative, PongAlarmUser, PongAlarmMaintenance, PongAlarmService, PongAlarms};   // macOS's wake-ups, by setting
enum {PongMayBuses = 1, PongMayRails = 2, PongMayDisplay = 4};   // PongSleepVotes.h
// Others that reach the memory by our requests. While one of them is at work none of these may go (OPPO-Pad-Mini-macOS-Release, votesMayGo: their audio
// processor hung for good). The main rail also feeds the flash controller, the GPU and the display side, and the display's rail stands on it (Linux:
// mmcx_w_cx_parent): all rails go or none.
enum {PongBusyWifi = 1, PongBusyUsb = 2, PongBusyAudio = 4, PongBusySensors = 8, PongBusyVideo = 16, PongBusyCamera = 32, PongBusyFlash = 64};
static inline unsigned pong_sleep_may(unsigned busy, bool flash_off, bool gpu_off, bool display_off)
{
    if (busy) return 0;
    return PongMayBuses | (flash_off && gpu_off && display_off ? PongMayRails | PongMayDisplay : 0);
}
enum {PongArmWakeTimer = 2, PongArmWakeStorm = 3, PongArmWakePowerdown = 4};   // ArmCpuSleep.h, armcpu_wake_reason

struct pong_sleep_status {
    int state;   // 0 not started, 1 ready, negative: the step that failed, -9 the key's line never ended and was masked
    int source;
    uint32_t channel, pdc, interrupts, foreign, sleeps, wakes;
    uint32_t alarm;   // seconds the last sleep could last at most, 0: no end
    uint32_t looks, blind;   // at the key while asleep, and how many of them the arbiter refused
    uint32_t phase, entries, reason, intid, spurious, masked, ticks, unarmed, failures;   // ArmCpu's
    uint64_t ms;
    bool canRing, dogRests;   // the power chip's clock; the watchdog in a deep sleep
    uint32_t rings, refused;   // awake; deep sleeps that became ordinary ones
    int votes;                 // given up in the last deep sleep, negative: why not (PongSleepVotes.c)
    int flash;                 // kern.pong_sleep_ufs: 0 the flash link is left alone, 1 it sleeps, 2 its controller's clocks stop too
    int parked, unparked;      // the answers (PongUfsPark.cpp)
    int dogBack;               // the hypervisor's answer when the watchdog was started again
    int gpuRests, gpuAnswer;   // whether the GPU's power goes too, and what pong_gpu_park() said to it last
    uint32_t longest, keyed;   // no sleep is longer than that (seconds, 0 any) as long as the power key has ended none
    uint32_t busy;             // PongBusy...: who was at work when the last deep sleep began
    uint32_t deep[8], gic[2];  // ArmCpuSleep.h, armcpu_sleep_deep_slot
    int32_t osi[3], psci[3];   // now, last answer, calls; version, features of CPU_SUSPEND and of SET_SUSPEND_MODE
};

static inline int pong_sleep_by_user(int source) {return source == PongWakeKey || source == PongWakeKeySeen;}
// A deep sleep ends by the key or by the power chip's clock only. With the watchdog running it has to end before that one bites.
static inline int pong_sleep_deep_allowed(uint32_t alarm, int dog_rests, int can_ring)
{
    return (!alarm || (can_ring && alarm > 1)) && (dog_rests || (alarm && alarm <= PONG_SLEEP_DOG_SECONDS));
}
static inline int pong_sleep_deep_state(uint32_t state)   // the power states of this chip's device tree: core, cluster, cluster and system cache
{
    return state == 0x40000004u || state == 0x41000044u || state == 0x4100c344u;
}

// A short press may be over before anybody looks: the arbiter keeps it latched.
static inline int pong_sleep_key_wakes(uint8_t level, uint32_t latched) {return ((level | latched) & PONG_SLEEP_KEY_BIT) != 0;}

// Powerdown: a deep sleep ended and nothing of ours waits, so it was the processor's own timer.
static inline int pong_sleep_by_clock(uint32_t reason, int source)
{
    return source == PongWakeClock || (!source && (reason == PongArmWakeTimer || reason == PongArmWakePowerdown));
}
static inline const char *pong_sleep_woke_by(uint32_t reason, int source)
{
    if (source) return source == PongWakeKey ? "power key" : source == PongWakeClock ? "clock chip" : "power key, seen";
    if (reason == PongArmWakeTimer || reason == PongArmWakePowerdown) return "clock";
    return reason == PongArmWakeStorm ? "storm" : "nothing";
}

// The line serves every PMIC block of ours. Is it one that keeps firing with nothing of ours behind it?
static inline int pong_sleep_line_broken(uint32_t *idle, int ours)
{
    if (ours) {*idle = 0; return 0;}
    return ++*idle >= PONG_SLEEP_IDLE_LIMIT;
}

// IOPMCalendarStruct, which is UTC, as seconds since 1970; 0 for "no wake-up" (year 0) and for no date at all.
static inline uint64_t pong_sleep_seconds(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute, uint32_t second)
{
    if (year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return 0;
    const uint32_t y = year - (month < 3), m = (month + 9) % 12;   // the year begins in March: the leap day is its last
    const uint64_t days = (uint64_t)y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + day - 1 - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}
// How long to sleep: until the first wake-up still to come, or `relative` seconds if that is sooner, and not longer than `longest`. 0: for ever.
static inline uint32_t pong_sleep_length(const uint64_t at[PongAlarms], uint64_t now, uint32_t longest)
{
    uint64_t least = at[PongAlarmRelative];
    if (longest && (!least || longest < least)) least = longest;
    for (int i = PongAlarmUser; i < PongAlarms; ++i)
        if (at[i] > now && (!least || at[i] - now < least)) least = at[i] - now;
    return least > 0x7fffffff ? 0x7fffffff : (uint32_t)least;
}
#endif
