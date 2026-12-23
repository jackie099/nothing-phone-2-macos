// SPDX-License-Identifier: BSD-2-Clause-Patent
// In the ADSP thread. No second GLINK poller. No low PA or bypass.
namespace Dma {
struct {uintptr_t v; unsigned n;} smmu;
static unsigned cbOffset;
static uint64_t tablePa,physical[Bytes/16384];
static IOBufferMemoryDescriptor *held[1+Bytes/16384];
static bool desktopReady(){return pong_gpu_state()==5 && pong_touch_state()==208;}
static bool fail(const char *s){IOLog("pong-audio: %s\n",s);return false;}
#include "AudioRoute.h"

struct Lease {
    bool locked;
    Lease():locked(pong_audio_route_lock()){}
    ~Lease(){if(locked)pong_audio_route_unlock();}
};
static void *page(unsigned index,uint64_t &pa) {
    auto b=held[index];
    if(!b)b=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|
        IOOptionBits(kIOMemoryMapperNone),CpuPage,CpuPage);
    if(!b)return nullptr;
    held[index]=b; // one fixed pool for this boot, retained on uncertain detach
    IOByteCount n=0;
    pa=b->getPhysicalSegment(0,&n,kIOMemoryMapperNone);
    if(n<CpuPage || pa<gPhysBase || (pa&(CpuPage-1)) || pa>(1ull<<36)-CpuPage ||
       !pmap_valid_page(ppnum_t(pa>>14)))return nullptr;
    return b->getBytesNoCopy();
}
static void clean(void *p) {
    for(uintptr_t a=(uintptr_t)p;a<(uintptr_t)p+CpuPage;a+=64)
        __asm__ volatile("dc civac,%0"::"r"(a):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
static bool setup(bool silence) {
    if(IOMapper::gSystem || PAGE_SIZE!=CpuPage || !environment())return false;
    auto t=(uint64_t *)page(0,tablePa);
    if(!t)return false;
    for(unsigned i=0;i<Bytes/CpuPage;++i) {
        auto p=(int32_t *)page(i+1,physical[i]);
        if(!p || physical[i]==tablePa)return false;
        for(unsigned j=0;j<i;++j)if(physical[i]==physical[j])return false;
        waveform(p,silence,i*CpuPage/8,CpuPage/8);
        clean(p);
    }
    for(unsigned i=0;i<CpuPage/8;++i)t[i]=descriptor(i,tablePa,physical);
    clean(t);
    for(unsigned i=0;i<CpuPage/8;++i)if(t[i]!=descriptor(i,tablePa,physical))return false;
    if(!smmu.v)smmu={map(0x15000000,0x100000),0x100000};
    Lease lock;
    if(!smmu.v || !lock.locked || !environment() || liveRoute ||
       (!parked && !survey(true)) || !install())return false;
    IOLog("pong-audio: SID 1801 CB%u slot=%u read-only PCM ready\n",bank,slot);
    return true;
}
static bool healthy(){return liveRoute && expect(cbOffset+0x58,0,FsrMask);}
static bool detach(){
    Lease lock;
    return lock.locked && withdraw();
}
}
