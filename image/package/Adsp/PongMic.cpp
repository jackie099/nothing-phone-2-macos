// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the microphone sequence needs from the kernel: maps, guarded access, time, and the desktop's say. See PongMic.h.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include "PongMic.h"

extern "C" {
int pong_gpu_ld32(uintptr_t,uint32_t *);        // nonzero after a synchronous abort
int pong_gpu_st32(uintptr_t,uint32_t);
unsigned pong_gpu_state(void), pong_touch_state(void);
bool pong_usb_active(void);
bool pong_adsp_take_tcs(void);
void pong_adsp_drop_tcs(void);
int get_system_inshutdown(void);
bool pong_run_record(const char *,size_t);
unsigned pong_mic_quiet;
}

static uintptr_t mapped[MIC_PAGES];             // kept until reboot
static constexpr uint32_t forbidden[][2]={{MIC_TLMM+0x1000*28,MIC_TLMM+0x1000*32},{MIC_TLMM+0x1000*36,MIC_TLMM+0x1000*40},{0x17d90000,0x17d91000}};
static bool overlaps(uint32_t pa,uint32_t bytes)
{
    for (auto &f : forbidden) if (pa<f[1] && pa+bytes>f[0]) return true;
    return false;
}
bool mic_hw_open(void)
{
    for (unsigned i=0;i<MIC_PAGES;i++) {
        const mic_page &p=mic_pages[i];
        if (mapped[i]) continue;
        if (overlaps(p.pa,p.bytes) || ((p.pa|p.bytes)&0x3fff)) return false;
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
static uintptr_t locate(unsigned window,uint32_t offset,bool write)
{
    if (window>=MicWindows || !mic_allowed(window,offset,write)) return 0;
    const uint32_t pa=mic_base[window]+offset;
    if (overlaps(pa,4)) return 0;
    for (unsigned i=0;i<MIC_PAGES;i++) {
        const mic_page &p=mic_pages[i];
        if (p.window==window && mapped[i] && pa>=p.pa && pa-p.pa<=p.bytes-4) return mapped[i]+(pa-p.pa);
    }
    return 0;
}
int mic_hw_read(unsigned window,uint32_t offset,uint32_t *value)
{
    const uintptr_t at=locate(window,offset,false);
    return at ? pong_gpu_ld32(at,value) : 1;
}
int mic_hw_write(unsigned window,uint32_t offset,uint32_t value)
{
    const uintptr_t at=locate(window,offset,true);
    return at ? pong_gpu_st32(at,value) : 1;
}
void mic_hw_us(unsigned us) {IODelay(us);}
void mic_hw_ms(unsigned ms) {IOSleep(ms+1);}                // never shorter than asked
uint64_t mic_hw_ns(void)
{
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns;
}
const char *mic_hw_stop(void)
{
    if (get_system_inshutdown()) return "shutting down";
    if (!pong_usb_active()) return "USB console is gone";
    if (pong_gpu_state()!=5) return "GPU is not ready";     // it and touch have finished voting in these states
    if (pong_touch_state()!=208) return "touch is not ready";
    return nullptr;
}
bool mic_hw_lease(void) {return pong_adsp_take_tcs();}
void mic_hw_unlease(void) {pong_adsp_drop_tcs();}
void mic_hw_say(const char *what)
{
    if (__atomic_load_n(&pong_mic_quiet,__ATOMIC_RELAXED)) return;
    char line[96];
    const int n=snprintf(line,sizeof line,"pong-mic: %s\n",what);
    if (n<=0 || size_t(n)>=sizeof line) return;
    for (unsigned i=0;i<3 && !pong_run_record(line,size_t(n));i++) {}
    __asm__ volatile("dsb sy":::"memory");
    IOLog("%s",line);
}
void mic_hw_fresh(const void *p,size_t bytes)
{
    const uintptr_t end=uintptr_t(p)+bytes;
    for (uintptr_t a=uintptr_t(p)&~uintptr_t(63);a<end;a+=64) __asm__ volatile("dc civac,%0"::"r"(a):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
