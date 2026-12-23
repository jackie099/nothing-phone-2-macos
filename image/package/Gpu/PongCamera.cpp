// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the camera sequence needs from the kernel: maps, guarded access, time, and the desktop's say. See PongCamera.h.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMapper.h>
#include <kern/clock.h>
#include "../PongSmmu.h"
#include "PongCamera.h"

extern "C" {
extern unsigned long gPhysBase;
boolean_t pmap_valid_page(ppnum_t);
int pong_touch_ld64(uintptr_t,uint64_t *);      // the same for 64 bits
int pong_touch_st64(uintptr_t,uint64_t);
bool pong_audio_route_lock(void);               // sound, Wi-Fi, the sensor DSP and the camera take SMMU groups under it
void pong_audio_route_unlock(void);
unsigned pong_audio_route_slot(void);
int pong_gpu_ld32(uintptr_t,uint32_t *);        // nonzero after a synchronous abort
int pong_gpu_st32(uintptr_t,uint32_t);
unsigned pong_gpu_state(void), pong_touch_state(void);
bool pong_usb_active(void);
bool pong_adsp_take_tcs(void);
void pong_adsp_drop_tcs(void);
int get_system_inshutdown(void);
void cam_device_tick(void);
}

static_assert(CAM_SMMU_CR0==PongSmmu::Handoff && uint32_t(CAM_SMMU_CR0_MASK)==PongSmmu::ControlMask,"one idea of the SMMU's control word");

static uintptr_t mapped[CAM_PAGES];             // kept until reboot
static constexpr uint64_t forbidden[][2]={{CAM_TLMM+0x1000*28,CAM_TLMM+0x1000*32},{CAM_TLMM+0x1000*36,CAM_TLMM+0x1000*40}};
static bool overlaps(uint64_t pa,uint64_t bytes)
{
    for (auto &f : forbidden) if (pa<f[1] && pa+bytes>f[0]) return true;
    return false;
}

bool cam_hw_open(void)
{
    for (unsigned i=0;i<CAM_PAGES;i++) {
        const cam_page &p=cam_pages[i];
        if (mapped[i]) continue;
        if (overlaps(p.pa,p.bytes) || ((p.pa|p.bytes)&(CAM_PAGE-1))) return false;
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
    const uint64_t pa=cam_base[window]+offset;
    if (overlaps(pa,bytes)) return 0;
    for (unsigned i=0;i<CAM_PAGES;i++) {
        const cam_page &p=cam_pages[i];
        if (p.window==window && mapped[i] && pa>=p.pa && pa-p.pa<=p.bytes-bytes) return mapped[i]+uintptr_t(pa-p.pa);
    }
    return 0;
}
static uintptr_t locate(unsigned window,uint32_t offset,bool write)
{
    return window<CamWindows && cam_allowed(window,offset,write) ? address(window,offset,4) : 0;
}
int cam_hw_read(unsigned window,uint32_t offset,uint32_t *value)
{
    const uintptr_t at=locate(window,offset,false);
    return at ? pong_gpu_ld32(at,value) : 1;
}
int cam_hw_write(unsigned window,uint32_t offset,uint32_t value)
{
    const uintptr_t at=locate(window,offset,true);
    return at ? pong_gpu_st32(at,value) : 1;
}
void cam_hw_us(unsigned us) {IODelay(us);}
void cam_hw_ms(unsigned ms) {cam_device_tick();if (ms) IOSleep(ms+1);}       // never shorter than asked
const char *cam_hw_stop(void)
{
    if (get_system_inshutdown()) return "shutting down";
    if (!pong_usb_active()) return "USB console is gone";
    if (pong_gpu_state()!=5) return "GPU is not ready";     // it and touch have finished voting in these states
    if (pong_touch_state()!=208) return "touch is not ready";
    return nullptr;
}
bool cam_hw_lease(void) {return pong_adsp_take_tcs();}
void cam_hw_unlease(void) {pong_adsp_drop_tcs();}
void cam_hw_say(const char *phase,bool drain)
{
    IOLog("pong-camera: %s\n",phase);
    if (drain) IOSleep(20);                                 // so that this line is out before a first access
}

// ---- The picture path: 64-bit access to our table bases, the SMMU lease, and memory ----
static uintptr_t locate_wide(unsigned window,uint32_t offset)
{
    return window<CamWindows && !(offset&7) && cam_allowed_wide(window,offset) ? address(window,offset,8) : 0;
}
int cam_hw_read_wide(unsigned window,uint32_t offset,uint64_t *value)
{
    const uintptr_t at=locate_wide(window,offset);
    return at ? pong_touch_ld64(at,value) : 1;
}
int cam_hw_write_wide(unsigned window,uint32_t offset,uint64_t value)
{
    const uintptr_t at=locate_wide(window,offset);
    return at ? pong_touch_st64(at,value) : 1;
}
bool cam_hw_route_lease(void) {return pong_audio_route_lock();}
void cam_hw_route_unlease(void) {pong_audio_route_unlock();}
unsigned cam_hw_route_skip(void) {return pong_audio_route_slot();}
uint64_t cam_hw_ns(void)
{
    uint64_t t=0,ns=0;
    clock_get_uptime(&t);
    absolutetime_to_nanoseconds(t,&ns);
    return ns;
}
void cam_hw_flush(const void *data,size_t bytes)
{
    const uintptr_t end=uintptr_t(data)+bytes;
    __asm__ volatile("dsb sy":::"memory");                  // what the engine wrote is there before the lines go
    for (uintptr_t a=uintptr_t(data)&~uintptr_t(63);a<end;a+=64) __asm__ volatile("dc civac,%0"::"r"(a):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
void cam_hw_flush_each(const void *data,size_t bytes,size_t step)
{
    const uintptr_t end=uintptr_t(data)+bytes;
    __asm__ volatile("dsb sy":::"memory");
    for (uintptr_t a=uintptr_t(data);a<end;a+=step) __asm__ volatile("dc civac,%0"::"r"(a&~uintptr_t(63)):"memory");
    __asm__ volatile("dsb sy":::"memory");
}

// Taken once and kept until reboot: whatever happens, the engine's addresses never lead to memory of someone else.
// Each sensor has its own frames: 4 of 3.7 MiB, 4 of 9.7 MiB, 4 of 15 MiB, taken when it first needs them.
static struct {uint8_t *cpu; uint64_t pa[CAM_MOST_PAGES];} frame[CamSensors][CAM_SLOTS];
static struct {uint64_t *cpu,pa; bool tried;} tables[2];       // the second one, larger, for the main camera
static bool ours(IOBufferMemoryDescriptor *b,IOByteCount at,uint64_t &pa)
{
    IOByteCount n=0;
    pa=b->getPhysicalSegment(at,&n,kIOMemoryMapperNone);
    return n>=CAM_CPU_PAGE && pa>=gPhysBase && !(pa&(CAM_CPU_PAGE-1)) && pa<=(1ull<<36)-CAM_CPU_PAGE && pmap_valid_page(ppnum_t(pa>>14));
}
bool cam_hw_reserve(unsigned sensor,unsigned slots)
{
    if (IOMapper::gSystem || PAGE_SIZE!=CAM_CPU_PAGE || sensor>=CamSensors || slots>CAM_SLOTS) return false;
    const unsigned pages=cam_shape(sensor).pages,bytes=pages*CAM_CPU_PAGE;
    if (pages>CAM_MOST_PAGES) return false;
    auto &t=tables[sensor==CamMain];
    if (!t.cpu) {
        if (t.tried) return false;                          // one try: a block that will not do is kept, and is the answer
        IOBufferMemoryDescriptor *b=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,IOOptionBits(kIODirectionInOut)|
            IOOptionBits(kIOMemoryPhysicallyContiguous)|IOOptionBits(kIOMemoryMapperNone),CAM_TABLE_MEMORY(sensor),CAM_CPU_PAGE);
        uint64_t first=0;
        if (!b) return false;
        t.tried=true;
        for (unsigned at=0;at<CAM_TABLE_MEMORY(sensor);at+=CAM_CPU_PAGE) {
            uint64_t pa=0;
            if (!ours(b,at,pa)) return false;
            if (!at) first=pa;
            else if (pa!=first+at) return false;
        }
        t.pa=first;
        t.cpu=static_cast<uint64_t *>(b->getBytesNoCopy());
        if (!t.cpu) return false;
    }
    for (unsigned s=0;s<slots;s++) {
        auto &f=frame[sensor][s];
        if (f.cpu) continue;
        IOBufferMemoryDescriptor *b=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
            IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPageable),bytes,CAM_CPU_PAGE);
        if (!b) return false;
        if (b->prepare()!=kIOReturnSuccess) {b->release();return false;}      // wired from here on
        uint8_t *cpu=static_cast<uint8_t *>(b->getBytesNoCopy());
        bool good=cpu && !(uintptr_t(cpu)&(CAM_CPU_PAGE-1)) && b->getLength()==bytes;
        for (unsigned p=0;p<pages && good;p++) good=ours(b,p*CAM_CPU_PAGE,f.pa[p]);
        if (!good) {b->complete();b->release();return false;}
        bzero(cpu,bytes);                                   // nothing old leaves with a frame
        f.cpu=cpu;
    }
    return true;
}
void *cam_hw_frame(unsigned sensor,unsigned slot) {return sensor<CamSensors && slot<CAM_SLOTS ? frame[sensor][slot].cpu : nullptr;}
uint64_t cam_hw_frame_page(unsigned sensor,unsigned slot,unsigned page)
{
    return sensor<CamSensors && slot<CAM_SLOTS && page<cam_shape(sensor).pages && frame[sensor][slot].cpu ? frame[sensor][slot].pa[page] : 0;
}
uint64_t *cam_hw_tables(unsigned sensor,uint64_t *physical)
{
    *physical=tables[sensor==CamMain].pa;
    return tables[sensor==CamMain].cpu;
}
