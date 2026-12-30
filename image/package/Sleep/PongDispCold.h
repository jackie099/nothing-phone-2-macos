// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef PONG_DISP_COLD_H
#define PONG_DISP_COLD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// The display side stored and switched off, 0 done (also when it is off already). Negative: -1 no memory, -2 refused and nothing was changed,
// -3 it did not switch off and runs again, -4 it is half off and pong_dispcold_restore() has to try again. The panel must sleep.
int pong_dispcold_save(void);
int pong_dispcold_restore(void);           // 1 rebuilt, 0 nothing was lost, negative: failed, may be asked again
// Whether the rail may go now. For the last core, with the others stopped: the panel's worker may have started to build it again since the save.
bool pong_dispcold_off(void);
int pong_dispcold_store(void);             // the registers are only read, 0 done
int pong_dispcold_line(char *,size_t);     // what happened last
int pong_dispcold_block(unsigned,char *,size_t);   // reads one block of the list, -1 there is none, -2 the display does not run
#ifdef __cplusplus
}
#endif
#endif
