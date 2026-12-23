// SPDX-License-Identifier: BSD-2-Clause-Patent
// In the ADSP thread. No second GLINK poller. No low PA or bypass.
namespace Dma {
struct {uintptr_t v; unsigned n;} smmu;
static unsigned cbOffset;
static uint64_t tablePa,physical[Bytes/16384];
static IOBufferMemoryDescriptor *held[2+Bytes/16384];
// The speaker and the microphones share the DSP's stream ID, so one bank and one table. Each has its own leaves in it.
// The first one in puts the route up and the last one out takes it away.
enum {ForSpeaker=1,ForMic=2};
static unsigned users;
static uint64_t micPhysical;
constexpr unsigned MicLeaf=1024+((MIC_IOVA>>12)&511);
static_assert((MIC_IOVA>>21)==(Iova>>21) && MIC_IOVA>=Iova+Bytes+4096 && ((MIC_IOVA>>12)&511)+MIC_MEMORY/4096<=512 && MIC_MEMORY==16384);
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
static void *micMemory(){return PAGE_SIZE==CpuPage?page(1+Bytes/CpuPage,micPhysical):nullptr;}
static uint64_t entry(unsigned i){
    if(i>=MicLeaf && i<MicLeaf+MIC_MEMORY/4096) // as descriptor(), but AP=01: the DSP writes here
        return users&ForMic?(micPhysical+4096*(i-MicLeaf))|(3ull<<53)|0xf43:0;
    return i<1024 || users&ForSpeaker?descriptor(i,tablePa,physical):0;
}
static bool fill(){
    auto t=(volatile uint64_t *)page(0,tablePa);
    if(!t)return false;
    for(unsigned i=0;i<CpuPage/8;++i)if(t[i]!=entry(i))t[i]=entry(i);
    clean((void *)t);
    for(unsigned i=0;i<CpuPage/8;++i)if(t[i]!=entry(i))return false;
    return true;
}
static bool healthy(){return liveRoute && expect(cbOffset+0x58,0,FsrMask);}
static bool enter(unsigned user){
    if(IOMapper::gSystem || !environment())return false;
    if(users&user)return healthy();
    if(!page(0,tablePa) || (liveRoute && !users))return false;
    if(!smmu.v)smmu={map(0x15000000,0x100000),0x100000};
    Lease lock;
    if(!smmu.v || !lock.locked || !environment())return false;
    users|=user;
    if(fill() && (liveRoute?healthy():(parked || survey(true)) && install()))return true;
    // The DSP was never told the address. Only a route that may be half up keeps its owner.
    if(!liveRoute)users&=~user;
    else if(users!=user){
        users&=~user;
        fill();
    }
    return false;
}
static bool leave(unsigned user){
    if(!(users&user))return true;
    Lease lock;
    if(!lock.locked)return false;
    if(users!=user){
        users&=~user;
        return fill() && syncAsid() && healthy();
    }
    if(!withdraw())return false;
    users=0;
    return true;
}
static bool setup(bool silence) {
    if(IOMapper::gSystem || PAGE_SIZE!=CpuPage || !environment())return false;
    if((users&ForSpeaker) || (liveRoute && !users) || !page(0,tablePa))return false;
    for(unsigned i=0;i<Bytes/CpuPage;++i) {
        auto p=(int32_t *)page(i+1,physical[i]);
        if(!p || physical[i]==tablePa)return false;
        for(unsigned j=0;j<i;++j)if(physical[i]==physical[j])return false;
        waveform(p,silence,i*CpuPage/8,CpuPage/8);
        clean(p);
    }
    if(!enter(ForSpeaker))return false;
    IOLog("pong-audio: SID 1801 CB%u slot=%u read-only PCM ready\n",bank,slot);
    return true;
}
static bool detach(){return leave(ForSpeaker);}
}
