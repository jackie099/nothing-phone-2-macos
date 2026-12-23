/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_GPU_FREQ_H
#define PONG_GPU_FREQ_H
#include "PongAdrenoPower.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Levels are HFI indices, ascending. Zero means unknown or not running.
 * pin=-1 selects automatic control. No raw clock, rail or bus interface. */
typedef struct {
    unsigned level,active,transitions,up,down,samples,busy,measured,peak;
    unsigned throttles,reason,hold_ms,error,transport,skipped,rollback;
    int pin;
    unsigned sampleErrors;
    const char *lastSampleCheck; /* Static literal, never copied out as a pointer. */
    uint64_t lastSampleValue;
} PongFreqStatus;
enum { PongFreqTable=1,PongFreqSetup=2,PongFreqProbe=3,PongFreqSample=4,
       PongFreqVote=5,PongFreqStopped=6,PongFreqFault=7 };
int pong_gpu_pin(int);
void pong_gpu_freq_snapshot(PongFreqStatus *);
const PongPowerTables *pong_gpu_power_table(void);
unsigned pong_gpu_fault_count(void);
#ifdef __cplusplus
}
#endif
#endif
