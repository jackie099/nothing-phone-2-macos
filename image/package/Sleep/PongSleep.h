// SPDX-License-Identifier: BSD-2-Clause-Patent
// What system sleep decides, without the hardware (after UniXNU-sheng package/ShengSleep.h, without its lid), and what the control shows.
#ifndef PONG_SLEEP_H
#define PONG_SLEEP_H
#include <stdint.h>

#define PONG_SLEEP_KEY_INTID (32u + 481u)   // the PMIC arbiter's interrupt (PDC pin 1), with the PMK8350's power key behind it
#define PONG_SLEEP_KEY_BIT 0x80u            // interrupt 7 of its PON block
#define PONG_SLEEP_IDLE_LIMIT 1000u

enum pong_wake {PongWakeNone, PongWakeKey};
enum {PongArmWakeTimer = 2, PongArmWakeStorm = 3, PongArmWakePowerdown = 4};   // ArmCpuSleep.h, armcpu_wake_reason

struct pong_sleep_status {
    int state;   // 0 not started, 1 ready, negative: the step that failed, -9 the key's line never ended and was masked
    int source;
    uint32_t channel, pdc, interrupts, foreign, sleeps, wakes;
    uint32_t phase, entries, reason, intid, spurious, masked, ticks, unarmed, failures;   // ArmCpu's
    uint64_t ms;
};

// A short press may be over before anybody looks: the arbiter keeps it latched.
static inline int pong_sleep_key_wakes(uint8_t level, uint32_t latched) {return ((level | latched) & PONG_SLEEP_KEY_BIT) != 0;}

static inline const char *pong_sleep_woke_by(uint32_t reason, int source)
{
    if (source == PongWakeKey) return "power key";
    if (reason == PongArmWakeTimer) return "alarm";
    return reason == PongArmWakeStorm ? "storm" : reason == PongArmWakePowerdown ? "powerdown" : "nothing";
}

// The line serves every PMIC block of ours. Is it one that keeps firing with nothing of ours behind it?
static inline int pong_sleep_line_broken(uint32_t *idle, int ours)
{
    if (ours) {*idle = 0; return 0;}
    return ++*idle >= PONG_SLEEP_IDLE_LIMIT;
}
#endif
