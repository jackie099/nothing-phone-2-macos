// SPDX-License-Identifier: BSD-2-Clause-Patent
// awdl0's events for macOS, a ring in shared memory instead of the kernel event socket. Adapted from UniXNU-sheng d08f67e
// package/ShengEthernet.cpp; the ring itself is their WifiAwdlIoucRing.h (Wifi/drivers/PongWifi/Awdl.cpp). See LICENSE.sheng.
#pragma once
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
extern "C" bool pong_awdl_ring(void *ring,uint32_t size,void *state,uint16_t *sequence,uint32_t code,const void *data,size_t length,
                               uint64_t seconds,uint64_t microseconds);
extern "C" errno_t ifnet_set_eflags(ifnet_t,u_int32_t,u_int32_t);
static AirAnswer awdlAnswer;

// The family keeps this call for its own classes. Never an object.
struct AwdlWake : IOUserClient { using IOUserClient::sendAsyncResult64WithOptions; };

class AwdlPipe {
    enum : uint32_t { RingBytes=65536, StateBytes=16384 };
    static IOLock *guard() {
        static IOLock *lock;
        if (!__atomic_load_n(&lock,__ATOMIC_ACQUIRE)) {
            IOLock *mine=IOLockAlloc();
            if (mine && !OSCompareAndSwapPtr(nullptr,mine,&lock)) IOLockFree(mine);
        }
        return lock;
    }
    static inline AwdlPipe *all;
    AwdlPipe *next=nullptr;
    IOBufferMemoryDescriptor *ring=nullptr,*state=nullptr;
    OSAsyncReference64 to={};
    bool wake=false,listed=false;
    uint16_t sequence=0;
    void list(bool on) {
        if (on==listed) return;
        AwdlPipe **p=&all;
        if (on) next=all;
        else { while (*p!=this) p=&(*p)->next; }
        *p=on ? this : next;
        listed=on;
    }
    static IOBufferMemoryDescriptor *shared(uint32_t bytes) {
        return IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryKernelUserShared),bytes,page_size);
    }
public:
    IOReturn start() {
        IOLock *lock=guard();
        if (!lock) return kIOReturnNoMemory;
        IOLockLock(lock);
        if (!ring) ring=shared(RingBytes);
        if (!state) state=shared(StateBytes);
        const bool ok=ring && state;
        if (ok) {
            memset(ring->getBytesNoCopy(),0,RingBytes);
            memset(state->getBytesNoCopy(),0,StateBytes);
            sequence=0;
            list(true);
        }
        IOLockUnlock(lock);
        return ok ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    IOReturn listen(IOExternalMethodArguments *a) {
        if (!a->asyncReference || a->asyncWakePort==MACH_PORT_NULL) return kIOReturnBadArgument;
        IOLock *lock=guard();
        if (!lock) return kIOReturnNoMemory;
        OSAsyncReference64 old={};
        const uint32_t n=a->asyncReferenceCount<kOSAsyncRef64Count ? a->asyncReferenceCount : uint32_t(kOSAsyncRef64Count);
        IOLockLock(lock);
        const bool had=wake;
        memcpy(old,to,sizeof old);
        bzero(to,sizeof to);
        memcpy(to,a->asyncReference,n*sizeof(io_user_reference_t));
        wake=true;
        IOLockUnlock(lock);
        if (had) IOUserClient::releaseAsyncReference64(old);
        return kIOReturnSuccess;
    }
    void stop() {
        if (!listed && !wake) return;
        IOLock *lock=guard();
        OSAsyncReference64 old={};
        IOLockLock(lock);
        list(false);
        const bool had=wake;
        memcpy(old,to,sizeof old);
        wake=false;
        IOLockUnlock(lock);
        if (had) IOUserClient::releaseAsyncReference64(old);
    }
    void end() {
        stop();
        OSSafeReleaseNULL(ring);
        OSSafeReleaseNULL(state);
    }
    // The ring can only be read by the daemon. The state is its place in it, which the ring's writer checks.
    IOReturn memory(UInt32 type,IOOptionBits *options,IOMemoryDescriptor **out) {
        IOLock *lock=guard();
        if (!lock || !options || !out) return kIOReturnBadArgument;
        IOLockLock(lock);
        auto m=type==1 ? ring : type==2 ? state : nullptr;
        if (m) { m->retain(); *options=type==1 ? IOOptionBits(kIOMapReadOnly) : 0; *out=m; }
        IOLockUnlock(lock);
        return m ? kIOReturnSuccess : kIOReturnBadArgument;
    }
    static void tell(uint32_t code,const void *data,size_t length) {
        IOLock *lock=guard();
        if (!lock) return;
        clock_sec_t seconds=0; clock_usec_t micro=0;
        clock_get_calendar_microtime(&seconds,&micro);
        IOLockLock(lock);
        for (auto p=all;p;p=p->next)
            if (pong_awdl_ring(p->ring->getBytesNoCopy(),RingBytes,p->state->getBytesNoCopy(),&p->sequence,code,data,length,seconds,micro) && p->wake)
                AwdlWake::sendAsyncResult64WithOptions(p->to,kIOReturnSuccess,nullptr,0,kIOUserNotifyOptionCanDrop);
        IOLockUnlock(lock);
    }
};
