// SPDX-License-Identifier: MIT
// The end of a shutdown or restart: XNU asks the platform when the file systems are written and the drivers are stopped. Without an answer it
// waits forever, with a dark screen and the phone on. What to do for which request is UniXNU-sheng's (BootPower.h, unchanged).
#include <stdint.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include "BootPower.h"

void pong_touch_before_reset(void);   // Touch/PongTouch.h
enum {PsciFeatures = 0x8400000au};
static int off_available, reset_available;

static uint64_t psci(uint64_t function, uint64_t argument) {
    register uint64_t x0 __asm__("x0") = function, x1 __asm__("x1") = argument, x2 __asm__("x2") = 0, x3 __asm__("x3") = 0;
    __asm__ volatile("dsb sy\n\tsmc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :: "memory", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12",
                     "x13", "x14", "x15", "x16", "x17");
    return x0;
}
static int invoke(uint32_t function) {
    const int64_t status = (int64_t)psci(function, 0);
    IOLog("pong-power: PSCI %x came back with %lld\n", function, (long long)status);
    return -1;
}
static int halt_restart(unsigned type) {
    if (type == kPEHaltCPU || type == kPERestartCPU || type == kPEUPSDelayHaltCPU) {
        IOLog("pong-power: %s\n", type == kPERestartCPU ? "restart" : "power off");
        pong_touch_before_reset();   // the touch controller's transfers end first, 1.5 s at most
    }
    return boot_power_dispatch(type, off_available, reset_available, invoke);
}
// Once at boot (Usb/PongUsb.cpp).
void pong_power_install(void) {
    off_available = (int32_t)psci(PsciFeatures, BootPowerOff) >= 0;
    reset_available = (int32_t)psci(PsciFeatures, BootPowerReset) >= 0;
    int (*none)(unsigned) = NULL;
    const int installed = __atomic_compare_exchange_n(&PE_halt_restart, &none, halt_restart, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
    IOLog("pong-power: %s, off %d, restart %d\n", installed ? "installed" : "another part is installed", off_available, reset_available);
}
