// SPDX-License-Identifier: BSD-2-Clause-Patent
// How hot macOS believes the phone to be. Programs read it as ProcessInfo.thermalState and do less while it is high.
// From GuangYiDing/OPPO-Pad-Mini-macOS-Release #429, board/opd2515/package/Opd2515ThermalLevel.h. Runs on the Mac too: tests/power/cpu/thermal.cpp
//
// Who does what on a Mac: the SMC has the key 'mTPL', the kernel's AppleSMCSensorDispatcher hands it to thermalmonitord, and that one posts
// com.apple.system.thermalpressurelevel, from which ProcessInfo.thermalState is made. Where this is known from:
//  - the notification and the names of the levels: Apple's public header libkern/OSThermalNotification.h;
//  - the key, its values 0 to 3, the four calls and their sizes: the ports of zhangxucheng018 (UniXNU-iceland, package/power/IcelandThermalLevel.cpp)
//    and juniorWee (y700-gen5-macos, BaldurThermalLevel.cpp), both BSD-2-Clause-Patent.
#ifndef PONG_THERMAL_LEVEL_H
#define PONG_THERMAL_LEVEL_H

#include <stdint.h>

extern "C" uint64_t mach_continuous_time(void);
extern "C" void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *result);

namespace pong_thermal_level {

// kOSThermalPressureLevel... of the public header for macOS. The next one there, 4 (sleeping), means that the Mac is about to sleep because of the
// heat: never ours.
enum Level : uint8_t { kNominal = 0u, kModerate = 1u, kHeavy = 2u, kTrapping = 3u };

// Our own policy says the same four levels (pong_heat_pressure). It may change them ten times a second; a program that reacts
// wants to hear of what lasts. One step at a time, up after three seconds, down after fifteen.
constexpr uint32_t kUpMs = 3000u, kDownMs = 15000u;
constexpr uint32_t kDeafMs = 10000u;              // so long without a word from the policy: nobody knows, that is nominal

struct Slow {
    uint8_t  level;
    int8_t   way;                                 // +1 hotter than told, -1 cooler, 0 as told
    uint64_t sinceMs, heardMs;

    void hear(uint32_t policy, uint64_t now) {
        const uint8_t want = policy > kTrapping ? static_cast<uint8_t>(kTrapping) : static_cast<uint8_t>(policy);
        if (heardMs == 0u || now - heardMs >= kDeafMs) *this = {};
        heardMs = now;
        const int8_t to = want > level ? 1 : want < level ? -1 : 0;
        if (to != way) {
            way = to;
            sinceMs = now;
        }
        if (to == 0 || now - sinceMs < (to > 0 ? kUpMs : kDownMs)) return;
        level = static_cast<uint8_t>(level + to);
        sinceMs = now;
    }
};
// What a reader gets, on another thread: the last level and when the policy spoke last.
static inline uint32_t told(uint8_t level, uint64_t heardMs, uint64_t now) { return heardMs == 0u || now - heardMs >= kDeafMs ? 0u : level; }

// The clock that goes on while the phone sleeps: a level from before a sleep is old after it.
static inline uint64_t clockMs() {
    uint64_t ns = 0u;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns / 1000000u;
}

// The policy's thread writes, thermalmonitord's reads.
struct Mac {
    Slow slow;                                    // only the policy's thread
    volatile uint8_t  level;
    volatile uint64_t atMs;

    void hear(uint32_t policy) {
        const uint64_t now = clockMs();
        slow.hear(policy, now);
        __atomic_store_n(&level, slow.level, __ATOMIC_RELEASE);
        __atomic_store_n(&atMs, now, __ATOMIC_RELEASE);
    }
    uint32_t now() const { return told(__atomic_load_n(&level, __ATOMIC_ACQUIRE), __atomic_load_n(&atMs, __ATOMIC_ACQUIRE), clockMs()); }
};

// ---- The calls of thermalmonitord ----
constexpr uint32_t kKey = 0x6d54504cu;            // 'mTPL'
constexpr uint32_t kSlots = 15u;                  // a list has room for so many keys, ours has one
constexpr uint32_t kListBytes = 4u * kSlots;      // 60
constexpr uint32_t kWriteBytes = 88u;             // a count and up to five keys with values, which it wants to have written into the SMC
constexpr uint32_t kWritesMost = 5u;
enum Selector : uint32_t { kCount = 0u, kKeys = 1u, kValues = 2u, kWrite = 3u, kSelectors = 4u };

static inline void list(uint32_t out[kSlots], uint32_t first) {
    out[0] = first;
    for (uint32_t i = 1u; i < kSlots; ++i) out[i] = 0u;
}
static inline bool writeOk(const uint8_t *in, uint32_t bytes) { return in && bytes == kWriteBytes && in[0] <= kWritesMost; }

}  // namespace pong_thermal_level

#endif  // PONG_THERMAL_LEVEL_H
