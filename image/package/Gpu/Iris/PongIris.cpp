// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the video decoder needs from the kernel: maps, guarded access, memory, time, the secure world and the desktop's say. See PongIris.h.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMapper.h>
#include <kern/clock.h>
#include <libkern/crc.h>
#include <vm/memory_types.h>
#include "../PongSmmu.h"
#include "PongIris.h"

extern "C" {
extern unsigned long gPhysBase;
boolean_t pmap_valid_page(ppnum_t);
vm_offset_t phystokv(uint64_t);                 // panics for a page that pmap_valid_page does not know
void pmap_set_cache_attributes(ppnum_t,unsigned int);
unsigned int pmap_cache_attributes(ppnum_t);
int pong_gpu_ld32(uintptr_t,uint32_t *);        // nonzero after a synchronous abort
int pong_gpu_st32(uintptr_t,uint32_t);
int pong_gpu_st8(uintptr_t,uint8_t);
int pong_touch_ld64(uintptr_t,uint64_t *);
int pong_touch_st64(uintptr_t,uint64_t);
bool pong_audio_route_lock(void);               // sound, Wi-Fi, the sensor DSP, the camera and this one take SMMU groups under it
void pong_audio_route_unlock(void);
unsigned pong_audio_route_slot(void);
unsigned pong_gpu_state(void), pong_touch_state(void);
bool pong_usb_active(void);
bool pong_adsp_take_tcs(void);
void pong_adsp_drop_tcs(void);
int get_system_inshutdown(void);
int pong_iris_scm(unsigned,uint64_t,int64_t *); // PongAdrenoCp.cpp, with the lock that all secure calls of this port share
}

static_assert(IRIS_SMMU_CR0==PongSmmu::Handoff && uint32_t(IRIS_SMMU_CR0_MASK)==PongSmmu::ControlMask,"one idea of the SMMU's control word");

static uintptr_t mapped[IRIS_PAGES];            // kept until reboot
bool iris_hw_open(void)
{
    for (unsigned i=0;i<IRIS_PAGES;i++) {
        const iris_page &p=iris_pages[i];
        if (mapped[i]) continue;
        if ((p.pa|p.bytes)&(IRIS_CPU_PAGE-1)) return false;
        IOMemoryDescriptor *md=IOMemoryDescriptor::withPhysicalAddress(p.pa,p.bytes,kIODirectionInOut);
        if (!md) return false;
        IOMemoryMap *m=md->map(kIOMapAnywhere|kIOMapInhibitCache);
        md->release();
        if (!m || m->getLength()!=p.bytes || !m->getVirtualAddress()) {
            if (m) m->release();
            return false;
        }
        mapped[i]=m->getVirtualAddress();
    }
    return true;
}
static uintptr_t address(unsigned window,uint32_t offset,unsigned bytes)
{
    const uint64_t pa=iris_base[window]+offset;
    for (unsigned i=0;i<IRIS_PAGES;i++) {
        const iris_page &p=iris_pages[i];
        if (p.window==window && mapped[i] && pa>=p.pa && pa-p.pa<=p.bytes-bytes) return mapped[i]+uintptr_t(pa-p.pa);
    }
    return 0;
}
static uintptr_t locate(unsigned window,uint32_t offset,bool write)
{
    return window<IrisWindows && iris_allowed(window,offset,write) ? address(window,offset,4) : 0;
}
static uintptr_t locate_wide(unsigned window,uint32_t offset)
{
    return window<IrisWindows && !(offset&7) && iris_allowed_wide(window,offset) ? address(window,offset,8) : 0;
}
int iris_hw_read(unsigned window,uint32_t offset,uint32_t *value)
{
    const uintptr_t at=locate(window,offset,false);
    return at ? pong_gpu_ld32(at,value) : 1;
}
int iris_hw_write(unsigned window,uint32_t offset,uint32_t value)
{
    const uintptr_t at=locate(window,offset,true);
    if (!at) return 1;
    __asm__ volatile("dsb sy":::"memory");                  // what the block may look at next is in memory first
    return pong_gpu_st32(at,value);
}
int iris_hw_read_wide(unsigned window,uint32_t offset,uint64_t *value)
{
    const uintptr_t at=locate_wide(window,offset);
    return at ? pong_touch_ld64(at,value) : 1;
}
int iris_hw_write_wide(unsigned window,uint32_t offset,uint64_t value)
{
    const uintptr_t at=locate_wide(window,offset);
    return at ? pong_touch_st64(at,value) : 1;
}
void iris_hw_us(unsigned us) {IODelay(us);}
void iris_hw_ms(unsigned ms) {if (ms) IOSleep(ms);}
uint64_t iris_hw_ns(void)
{
    uint64_t t=0,ns=0;
    clock_get_uptime(&t);
    absolutetime_to_nanoseconds(t,&ns);
    return ns;
}
const char *iris_hw_stop(void)
{
    if (get_system_inshutdown()) return "shutting down";
    if (!pong_usb_active()) return "USB console is gone";
    if (pong_gpu_state()!=5) return "GPU is not ready";     // it and touch have finished voting in these states
    if (pong_touch_state()!=208) return "touch is not ready";
    return nullptr;
}
// Programs decode with or without the cable. To begin with, the other users of what is shared must be through with it.
const char *iris_hw_leave(bool begin)
{
    if (get_system_inshutdown()) return "shutting down";
    if (begin && (pong_gpu_state()!=5 || pong_touch_state()!=208)) return "the desktop is not up yet";
    return nullptr;
}
bool iris_hw_lease(void) {return pong_adsp_take_tcs();}
void iris_hw_unlease(void) {pong_adsp_drop_tcs();}
bool iris_hw_route_lease(void) {return pong_audio_route_lock();}
void iris_hw_route_unlease(void) {pong_audio_route_unlock();}
unsigned iris_hw_route_skip(void) {return pong_audio_route_slot();}
void iris_hw_say(const char *phase,bool drain)
{
    IOLog("pong-iris: %s\n",phase);
    if (drain) IOSleep(20);                                 // so that this line is out before a first access
}
uint32_t iris_hw_crc32(uint32_t crc,const void *data,size_t bytes) {return crc32(crc,data,bytes);}
void iris_hw_flush(const void *data,size_t bytes)
{
    const uintptr_t end=uintptr_t(data)+bytes;
    __asm__ volatile("dsb sy":::"memory");
    for (uintptr_t a=uintptr_t(data)&~uintptr_t(63);a<end;a+=64) __asm__ volatile("dc civac,%0"::"r"(a):"memory");
    __asm__ volatile("dsb sy":::"memory");
}

// ---- Memory: whole pages of our own, wired for as long as we hold them ----
struct block {IOBufferMemoryDescriptor *memory; bool uncached;};
uint64_t iris_hw_memory_start(void) {return gPhysBase;}
uint64_t iris_hw_memory_page(void *handle,unsigned page)
{
    auto b=static_cast<block *>(handle);
    IOByteCount n=0;
    if (!b || uint64_t(page)*IRIS_CPU_PAGE>=b->memory->getLength()) return 0;
    const uint64_t pa=b->memory->getPhysicalSegment(IOByteCount(page)*IRIS_CPU_PAGE,&n,kIOMemoryMapperNone);
    return n>=IRIS_CPU_PAGE && pmap_valid_page(ppnum_t(pa>>14)) ? pa : 0;
}
// XNU has one cache attribute for a page wherever it is mapped, as the Wi-Fi arena uses it.
static bool uncache(block *b,bool on)
{
    const unsigned pages=unsigned(b->memory->getLength()/IRIS_CPU_PAGE),want=on ? VM_WIMG_WCOMB : VM_WIMG_USE_DEFAULT;
    bool good=true;
    for (unsigned p=0;p<pages;p++) {
        const uint64_t pa=iris_hw_memory_page(b,p);
        if (!pa) return false;
        pmap_set_cache_attributes(ppnum_t(pa>>14),want);
        if (on) good&=(pmap_cache_attributes(ppnum_t(pa>>14))&VM_WIMG_MASK)==VM_WIMG_WCOMB;
    }
    return good;
}
void *iris_hw_memory(size_t bytes,enum iris_memory kind,void **handle)
{
    *handle=nullptr;
    if (IOMapper::gSystem || PAGE_SIZE!=IRIS_CPU_PAGE || !bytes || (bytes&(IRIS_CPU_PAGE-1))) return nullptr;
    // Without a task it is mapped nowhere, as the GPU's memory. What is mapped shares 1.5 GiB of addresses with all other drivers.
    const bool ours=kind!=IrisMemoryBlock;
    auto m=IOBufferMemoryDescriptor::inTaskWithOptions(ours ? kernel_task : nullptr,IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPageable),bytes,IRIS_CPU_PAGE);
    if (!m) return nullptr;
    if (m->prepare()!=kIOReturnSuccess) {m->release();return nullptr;}         // wired from here on
    void *cpu=ours ? m->getBytesNoCopy() : nullptr;
    auto b=new block{m,false};
    if (!b || (ours && !cpu) || (uintptr_t(cpu)&(IRIS_CPU_PAGE-1)) || m->getLength()!=bytes) {
        m->complete();
        m->release();
        delete b;
        return nullptr;
    }
    if (!ours) {                                            // the zeros that the VM filled it with, out of the cache
        for (unsigned p=0;p<bytes/IRIS_CPU_PAGE;p++) {
            const uint64_t pa=iris_hw_memory_page(b,p);
            if (!pa) {iris_hw_memory_free(b);return nullptr;}
            iris_hw_flush(reinterpret_cast<const void *>(phystokv(pa)),IRIS_CPU_PAGE);
        }
        *handle=b;
        return nullptr;
    }
    bzero(cpu,bytes);                                       // nothing old is seen by the firmware
    if (kind==IrisMemoryUncached) {
        iris_hw_flush(cpu,bytes);
        b->uncached=true;
        if (!uncache(b,true)) {iris_hw_memory_free(b);return nullptr;}
    }
    *handle=b;
    return cpu;
}
void iris_hw_memory_free(void *handle)
{
    auto b=static_cast<block *>(handle);
    if (!b) return;
    if (b->uncached && !uncache(b,false)) return;           // keep a page whose attribute is unknown
    b->memory->complete();
    b->memory->release();
    delete b;
}

// ---- The secure world, and the memory it guards for the firmware ----
int iris_hw_scm(unsigned call,uint64_t metadata,int64_t *answer) {return pong_iris_scm(call,metadata,answer);}
static IOMemoryMap *carveout;
bool iris_hw_carveout_open(void)
{
    if (carveout || gPhysBase<IRIS_CARVEOUT+IRIS_CARVEOUT_BYTES) return false;
    IOMemoryDescriptor *md=IOMemoryDescriptor::withPhysicalAddress(IRIS_CARVEOUT,IRIS_CARVEOUT_BYTES,kIODirectionInOut);
    if (!md) return false;
    carveout=md->map(kIOMapAnywhere|kIOMapWriteCombineCache);
    md->release();
    if (carveout && (carveout->getLength()!=IRIS_CARVEOUT_BYTES || !carveout->getVirtualAddress())) iris_hw_carveout_close();
    return carveout!=nullptr;
}
// Byte by byte like the sensor DSP's firmware: a refused store is an answer, not a panic.
bool iris_hw_carveout_store(uint32_t offset,const uint8_t *data,uint32_t bytes)
{
    if (!carveout || offset>IRIS_CARVEOUT_BYTES || bytes>IRIS_CARVEOUT_BYTES-offset) return false;
    const uintptr_t to=carveout->getVirtualAddress()+offset;
    for (uint32_t i=0;i<bytes;i++) if (pong_gpu_st8(to+i,data ? data[i] : 0)) return false;
    return true;
}
void iris_hw_carveout_close(void)
{
    __asm__ volatile("dsb sy":::"memory");
    if (carveout) carveout->release();
    carveout=nullptr;
}
