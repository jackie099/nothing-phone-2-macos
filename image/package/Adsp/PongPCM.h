// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#define PONG_SERVICE "PongSpeaker"
enum { PongMagic=0x50434d35, PongFrames=65536, PongStart=1, PongStop=2 };
typedef struct PongPCM {
    uint32_t magic,capacity,online,sleeping,levelMilli,muted,overruns,callbacks;
    uint32_t put; // producer publishes samples with release ordering
    uint32_t take; // consumer publishes free space, never trusted by kernel
    int32_t mono[PongFrames]; // native Q31, post-volume
} PongPCM;
#define PCM_GET(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
#define PCM_SET(x,v) __atomic_store_n(&(x),(v),__ATOMIC_RELEASE)
