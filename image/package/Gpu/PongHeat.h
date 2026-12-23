/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * The temperature limit (kern.pong_heat) for whoever sets a clock. PongHeat.c owns the sensors, PongHeatPolicy.h the numbers. */
#ifndef PONG_HEAT_H
#define PONG_HEAT_H
#include <stdint.h>
// The first three are the domains of PongCpuPolicy.h, in the same order
enum { PongHeatA510,PongHeatA710,PongHeatX2,PongHeatGpu,PongHeatMem,PongHeatGroups };
#ifdef __cplusplus
extern "C" {
#endif
/* The highest row that may be asked for now, 0..top. clock: the rows' clocks, ascending, any unit, there for ever. One caller
 * per group. The first call starts the limiter and may wait for memory; after that it is two loads and a look at the clock. */
unsigned pong_heat_cap(unsigned group,const uint32_t *clock,unsigned top);
unsigned pong_heat_gpu_cap(void);       // The same for the GPU, a level of PongGpuFreq.h: 1..13
#ifdef __cplusplus
}
#endif
#endif
