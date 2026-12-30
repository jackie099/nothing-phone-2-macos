// The end of a shutdown or restart (package/Sleep/PongPower.c) against made-up firmware: which call for which request, never one for a
// notification, touch first, and nothing taken from another part that was installed before.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
enum {  // iokit/IOKit/IOPlatformExpert.h and pexpert.h, in their order
    kPEHaltCPU, kPERestartCPU, kPEHangCPU, kPEUPSDelayHaltCPU, kPEPanicRestartCPU, kPEPanicSync, kPEPagingOff, kPEPanicBegin, kPEPanicEnd,
    kPEPanicRestartCPUNoCallouts, kPEPanicDiagnosticsDone, kPEPanicDiagnosticsInProgress
};
static int (*PE_halt_restart)(unsigned);
static unsigned calls, touches, last, touched_first, lacks;
#define IOLog(...) ((void)snprintf(line, sizeof line, __VA_ARGS__))
static char line[200];
static void firmware(uint64_t *x0, uint64_t x1) {
    if (*x0 == 0x8400000a) {assert(x1 == 0x84000008 || x1 == 0x84000009); *x0 = x1 == lacks ? (uint64_t)-1 : 0; return;}
    ++calls; last = (unsigned)*x0; touched_first = touches; *x0 = (uint64_t)-3;
}
#include "PongPower.inc"
void pong_touch_before_reset(void) {++touches;}
static int other(unsigned type) {return (int)type;}

int main(void) {
    PE_halt_restart = other;
    pong_power_install();
    assert(PE_halt_restart == other);
    for (unsigned round = 0; round < 3; ++round) {
        lacks = round == 1 ? 0x84000008 : round == 2 ? 0x84000009 : 0;
        PE_halt_restart = NULL;
        pong_power_install();
        assert(PE_halt_restart == halt_restart);
        for (unsigned type = 0; type < 14; ++type) {
            const int off = type == kPEHaltCPU || type == kPEUPSDelayHaltCPU;
            const int restart = type == kPERestartCPU || type == kPEPanicRestartCPU || type == kPEPanicRestartCPUNoCallouts;
            const unsigned function = off ? 0x84000008 : restart ? 0x84000009 : 0;
            const int called = function && function != lacks;
            calls = touches = 0;
            const int answer = PE_halt_restart(type);
            assert(calls == (unsigned)called && (!called || last == function));
            // A panic must not wait for another thread.
            assert(touches == (unsigned)(off || type == kPERestartCPU) && (!called || touched_first == touches));
            assert(answer == (function || type == kPEHangCPU || type > kPEPanicDiagnosticsInProgress ? -1 : 0));
        }
    }
    puts("which call for which request, touch first, panics do not wait");
}
