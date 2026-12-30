// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#define PONG_SERVICE "PongSpeaker"
enum { PongMagic=0x50434d35, PongFrames=65536, PongStart=1, PongStop=2, PongLatency=3840 };
typedef struct PongPCM {
    uint32_t magic,capacity,online,sleeping,levelMilli,muted,overruns,callbacks;
    uint32_t put; // producer publishes samples with release ordering
    uint32_t take; // consumer publishes free space, never trusted by kernel
    int32_t mono[PongFrames]; // native Q31, post-volume, half of left and right together
    // Up to here since the first plug-in. A plug-in or a kernel without the rest works with that alone, in mono.
    uint32_t engaged; // consumer: the amplifiers are on, what comes now is heard on time
    uint32_t timed; // producer: it keeps the mark
    uint32_t markSeq; // odd while the mark changes, 0 without one since the start
    uint32_t markFrame; // this frame of the ring ...
    uint64_t markTime; // ... belongs to this host time on macOS's device clock. It is heard PongLatency frames later.
    int32_t side[PongFrames]; // half of what left has more than right
} PongPCM;
#define PCM_GET(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
#define PCM_SET(x,v) __atomic_store_n(&(x),(v),__ATOMIC_RELEASE)
static inline void pongSetMark(PongPCM *r,uint32_t frame,uint64_t time) {
    const uint32_t odd=PCM_GET(r->markSeq)|1;
    __atomic_store_n(&r->markSeq,odd,__ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&r->markFrame,frame,__ATOMIC_RELAXED);
    __atomic_store_n(&r->markTime,time,__ATOMIC_RELAXED);
    PCM_SET(r->markSeq,odd==0xffffffffu?2:odd+1);
}
static inline int pongGetMark(PongPCM *r,uint32_t *frame,uint64_t *time) {
    for(int i=0;i<8;++i){
        const uint32_t seq=PCM_GET(r->markSeq);
        if(!seq)return 0;
        *frame=__atomic_load_n(&r->markFrame,__ATOMIC_RELAXED);
        *time=__atomic_load_n(&r->markTime,__ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if(!(seq&1) && __atomic_load_n(&r->markSeq,__ATOMIC_RELAXED)==seq)return 1;
    }
    return 0;
}
