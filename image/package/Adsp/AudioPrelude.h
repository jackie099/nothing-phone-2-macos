// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOMapper.h>
#include <vm/memory_types.h>
#include "ShengGpr.h"
#include "ShengAudioReach.h"
extern "C" {
boolean_t pmap_valid_page(ppnum_t);
int pong_touch_ld32(uintptr_t,uint32_t *);
int pong_touch_ld64(uintptr_t,uint64_t *);
int pong_touch_st32(uintptr_t,uint32_t);
int pong_touch_st64(uintptr_t,uint64_t);
}
// UFS and touch are installed before both optional clients. Serialize
// Wi-Fi and audio allocations and removals at the same SMMU.
static unsigned routeBusy;
extern "C" bool pong_audio_route_lock(void){
    for(unsigned i=0;i<500;++i) {
        if(!__atomic_exchange_n(&routeBusy,1u,__ATOMIC_ACQUIRE))return true;
        IOSleep(1);
    }
    return false;
}
extern "C" void pong_audio_route_unlock(void){__atomic_store_n(&routeBusy,0u,__ATOMIC_RELEASE);}
