// What PongAdrenoPlatform.cpp needs of the kernel. Threads and locks are real ones; time is the model's, but for deadlines.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <mach/kern_return.h>
#include <unistd.h>
#include <mach/mach_time.h>
// These two exist in bank.cpp as other classes.
#define IOMemoryDescriptor ParkRegisters
#define IOBufferMemoryDescriptor ParkBuffer
typedef int IOReturn, wait_result_t;
typedef unsigned IOOptionBits;
typedef size_t IOByteCount;
typedef uint64_t AbsoluteTime;
typedef unsigned long clock_sec_t;
typedef unsigned clock_usec_t;
enum {kIOReturnSuccess,kIOReturnBadArgument,kIOReturnBusy,kIOReturnNoResources,kIOReturnNoMemory,kIOReturnUnsupported,kIOReturnNotReady,
      kIOReturnIOError,kIOReturnTimeout,kIOReturnNotPermitted,kIOReturnInternalError,kIOReturnNotFound};
enum {THREAD_UNINT=0,THREAD_AWAKENED=0,THREAD_TIMED_OUT=1,kIODirectionInOut=3,kIOMapAnywhere=1,kIOMapInhibitCache=0x100,
      kIOMemoryPhysicallyContiguous=0x10,kIOMemoryMapperNone=0x800};

void IOLog(const char *,...) __attribute__((format(printf,1,2)));
uint64_t park_now();            // us, of the model
void park_wait(uint64_t us);
static inline void IODelay(unsigned us) {park_wait(us);}
void IOSleep(unsigned ms);
static inline void clock_get_system_microtime(clock_sec_t *s,clock_usec_t *u) {const uint64_t t=park_now();*s=t/1000000;*u=unsigned(t%1000000);}
static inline void clock_interval_to_deadline(uint32_t n,uint32_t scale,uint64_t *out)
{
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    *out=mach_absolute_time()+uint64_t(n)*scale*base.denom/base.numer;
}
static inline void absolutetime_to_nanoseconds(uint64_t t,uint64_t *out) {*out=t;}
static inline int ml_at_interrupt_context() {return 0;}
static inline int ml_get_interrupts_enabled() {return 1;}

#define thread_t pthread_t
uintptr_t current_thread();     // the test may lend a thread another name
static inline void thread_deallocate(thread_t) {}
static inline void thread_terminate(uintptr_t) {}
struct ParkStart {void (*run)(void *,wait_result_t);void *argument;};
static inline int kernel_thread_start(void (*run)(void *,wait_result_t),void *argument,thread_t *out)
{
    return pthread_create(out,nullptr,[](void *p) -> void * {const ParkStart s=*static_cast<ParkStart *>(p);delete static_cast<ParkStart *>(p);
        s.run(s.argument,0);return nullptr;},new ParkStart{run,argument}) || pthread_detach(*out);
}

// A sleeping lock whose waiters name an event. Taking it twice ends the test.
struct IOLock {pthread_mutex_t mutex;pthread_cond_t changed;struct {const void *event;unsigned wakes;} seen[4];};
IOLock *IOLockAlloc();
void IOLockLock(IOLock *);
void IOLockUnlock(IOLock *);
void IOLockWakeup(IOLock *,void *event,bool one);
int IOLockSleepDeadline(IOLock *,void *event,uint64_t deadline,uint32_t);
static inline int IOLockSleep(IOLock *lock,void *event,uint32_t how) {return IOLockSleepDeadline(lock,event,0,how);}

struct OSNoRetainTag {};
constexpr OSNoRetainTag OSNoRetain;
template<class T> struct OSSharedPtr {
    T *p;
    OSSharedPtr(T *q,OSNoRetainTag):p(q) {}
    ~OSSharedPtr() {delete p;}
    explicit operator bool() const {return p;}
    T *operator->() const {return p;}
};
// Registers are "mapped" far above their physical address, where nothing but the model's loads and stores may go.
extern "C" boolean_t PE_parse_boot_argn(const char *,void *,int);
constexpr uint64_t ParkMapped=1ull<<44;
struct IOMemoryMap {
    uint64_t at,bytes;
    uint64_t getVirtualAddress() const {return ParkMapped+at;}
    uint64_t getLength() const {return bytes;}
};
class ParkRegisters {
public:
    uint64_t at,bytes;
    static ParkRegisters *withPhysicalAddress(uint64_t at,uint64_t bytes,unsigned) {return new ParkRegisters{at,bytes};}
    IOMemoryMap *map(unsigned) {return new IOMemoryMap{at,bytes};}
};
extern void *kernel_task;
class ParkBuffer {
public:
    void *cpu;uint64_t physical;size_t bytes;
    static ParkBuffer *inTaskWithOptions(void *,unsigned,size_t bytes,size_t alignment);
    void *getBytesNoCopy() {return cpu;}
    uint64_t getPhysicalSegment(size_t,size_t *length,unsigned) {*length=bytes;return physical;}
};
