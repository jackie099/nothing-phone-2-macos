// SPDX-License-Identifier: BSD-2-Clause-Patent
// What happens to 10 ms of microphone sound once the DSP has returned it: it is measured, or it goes to Core Audio, or it is dropped.
// Plain C, no kernel calls, so that tests/media/mic runs exactly this file. Only the thread of the ADSP link calls mic_sound_put().
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "PongMicPCM.h"
#ifdef __cplusplus
extern "C" {
#endif

#define MIC_GET(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
#define MIC_SET(x,v) __atomic_store_n(&(x),(v),__ATOMIC_RELEASE)
#define MIC_FRAMES 480u                 // of one period, 10 ms
#define MIC_BLOCK 4800u                 // the tone is looked for in pieces of 100 ms, so 10 Hz wide

// Levels only, never samples. The tones are 1 kHz, and 900 and 1100 Hz beside it to compare with.
enum {MicTones=3};
struct mic_levels {
    uint64_t frames,energy,nonzero,power[MicTones];
    int64_t sine[MicTones],cosine[MicTones];
    uint32_t peak,fill,blocks;
};
// In tenths of a dB. 0 dBFS is a sine of full scale for the tones and for the peak, and a square wave of full scale for the RMS.
struct mic_numbers {int peak,rms,tone[MicTones];};

enum mic_sound_mode {MicDrop, MicMeasure, MicRecord};
struct mic_sound {
    unsigned mode;                      // set by the microphone's thread
    unsigned listen;                    // a client of Core Audio has started; without it nothing reaches the ring
    unsigned seed; uint64_t origin;     // of that start, in ns. The seed is written last.
    PongMicPCM *ring;                   // the same memory until reboot
    // The rest belongs to the link's thread.
    unsigned seen;
    bool placed;
    unsigned window;
    int64_t total,low,anchor,zero;      // frames since the graph began; smallest delay lately; the one in use; frame 0 of this start
    uint32_t fade,jumps,gaps;
    struct mic_levels levels;
};
void mic_sound_begin(struct mic_sound *s);                      // before the graph starts, with the link's thread not looking
void mic_sound_put(struct mic_sound *s,const int16_t *p,unsigned frames,uint64_t now);
void mic_sound_start(struct mic_sound *s,uint64_t origin);      // the client's start and stop
void mic_sound_stop(struct mic_sound *s);
struct mic_numbers mic_numbers(const struct mic_levels *l);
#ifdef __cplusplus
}
#endif
