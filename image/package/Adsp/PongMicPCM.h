// SPDX-License-Identifier: BSD-2-Clause-Patent
// Shared with PongMicrophone.driver, which can only read it. The kernel writes silence or sound at the place of its time.
#pragma once
#include <stdint.h>
#define PONG_MIC_SERVICE "PongMicrophone"
enum {PongMicMagic=0x50434d36, PongMicFrames=65536, PongMicRate=48000, PongMicStart=1, PongMicStop=2};
// PongMicStart answers with two numbers: the Mach time of frame 0, and the seed of this start.
typedef struct PongMicPCM {
    uint32_t magic,capacity,online;
    uint32_t seed;                      // the start that head and mono belong to, 0 while they change over
    uint64_t head;                      // frames since frame 0 that are in the ring, silence included
    uint64_t reserved;
    int16_t mono[PongMicFrames];        // frame n is at n modulo capacity
} PongMicPCM;
