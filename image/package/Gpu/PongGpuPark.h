/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_GPU_PARK_H
#define PONG_GPU_PARK_H
#include <stdint.h>

/* Who may touch the registers of the GPU, the GMU, their SMMU and their clock controller, and when all of that is without power
 * (PongGpuPark.inc). A read of such a register while its power is off resets the phone, so everyone passes this gate first, whatever
 * thread they are on. It shuts only when nobody is inside: who holds a right may ask for more of them and is never refused halfway.
 * While it is shut, only the thread that shut it goes through. No hardware or kernel calls here: tests/gpu/park runs the same file. */
struct PongGpuGate {
    static constexpr uint32_t Shut=1u<<31;
    uint32_t word=0;            /* accesses under way, and Shut */
    uint64_t owner=0;           /* the thread that shut it */
    uint32_t refused=0;         /* for kern.pong_gpu_park */
    uint64_t refusedAt=0;       /* the last refused register, or 0 */

    bool shut() const {return __atomic_load_n(&word,__ATOMIC_ACQUIRE)&Shut;}
    bool mine(uint64_t self) const {return shut() && __atomic_load_n(&owner,__ATOMIC_RELAXED)==self;}
    /* False: the power is off or about to go, touch nothing. */
    bool enter(uint64_t self,uint64_t at=0)
    {
        uint32_t seen=__atomic_load_n(&word,__ATOMIC_RELAXED);
        do {
            if(seen&Shut) {
                if(mine(self))return true;
                refuse(at);
                return false;
            }
        } while(!__atomic_compare_exchange_n(&word,&seen,seen+1,true,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED));
        return true;
    }
    /* The owner holds no right when it shuts or opens the gate, so what it leaves is what it entered. */
    void leave(uint64_t self) {if(!mine(self))__atomic_fetch_sub(&word,1u,__ATOMIC_RELEASE);}
    void refuse(uint64_t at)
    {
        __atomic_fetch_add(&refused,1u,__ATOMIC_RELAXED);
        __atomic_store_n(&refusedAt,at,__ATOMIC_RELAXED);
    }
    /* False: somebody is inside. Try again a little later. */
    bool tryShut(uint64_t self)
    {
        uint32_t nobody=0;
        __atomic_store_n(&owner,self,__ATOMIC_RELAXED);
        return __atomic_compare_exchange_n(&word,&nobody,Shut,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED);
    }
    void open() {__atomic_store_n(&word,0u,__ATOMIC_RELEASE);}
};
#endif
