// The GPU's own bank of the SMMU: the real NativeAdrenoSmmuContext with its tables, and PongAdrenoCpTranslate() cut from PongAdrenoCp.cpp.
// The ring and the CP behind it are not here: park.cpp has a small one.
#include "XnuMemoryFixture.h"
#include "NativeAdrenoSmmuContext.h"
#include <cstdio>
struct GpuContext {
    NativeAdrenoTablePages tables;
    NativeAdrenoSmmuContext smmu;
    IOReturn powerBack() {return smmu.again();}
};
static GpuContext context;
static GpuContext *NativeAdrenoGpuContextObject() {return &context;}
struct Device {
    struct {ArmSmmu4KIo smmu;} ops;
    size_t bank_offset;
    unsigned slots[4];
    bool poisoned;
};
static Device *gpu;
extern "C" uint64_t bank_now();
static uint64_t now(void *) {return bank_now();}
static bool cp_failed(const char *step,uint64_t a=0,uint64_t b=0) {fprintf(stderr,"%s %llx %llx\n",step,(unsigned long long)a,(unsigned long long)b);return false;}
#include "bank.inc"
// NativeAdrenoCpu.cpp's: the model has no caches
void NativeAdrenoNotePhase(unsigned,size_t) {}
size_t NativeAdrenoCpuPageBytes() {return 16384;}
IOReturn NativeAdrenoQueryCpuPages(NativeAdrenoCpuState *s) {s->kernel_page_bytes=16384;return 0;}
IOReturn NativeAdrenoMaintainOwnedPages(void *,size_t,NativeAdrenoCacheOperation) {return 0;}
IOReturn NativeAdrenoSetPagesCacheMode(const NativeAdrenoPhysicalSpan *,size_t,bool) {return 0;}

extern "C" bool bank_first(const ArmSmmu4KIo *io)
{
    static Device device{{*io},32*4096,{4,5,6,7},false};
    gpu=&device;
    fixture.cpu_page_bytes=16384;
    if(!sw(gpu->bank_offset,0) || !fault_routes(false) || context.tables.begin(36) ||
       context.smmu.prepare(&context.tables,0,0,1ull<<36,1u<<24,0,2,1000,36,36) || context.smmu.program(io))return false;
    ArmSmmu4KStream routes[4];
    for(unsigned i=0;i<4;i++)routes[i]={gpu->slots[i],gpu_sids[i]};
    return !context.smmu.attach(routes,4) && set_actlr();
}
extern "C" uint64_t bank_table() {return context.tables.pagePhysical(0);}
