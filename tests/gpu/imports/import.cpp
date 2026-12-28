// The real import paths and the real physical walk over a small cache model: a write-combined import whose zero fill is still dirty in the
// CPU cache is cleaned exactly once, before it is reported, and no line of it can go back over the GPU's pixels later.
#include "XnuMemoryFixture.h"
#include "NativeAdrenoMemory.h"
#include <cstdio>
#include <map>
#include <set>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
extern "C" volatile uint32_t native_adreno_import_stage,native_adreno_pool_stats_uncached[2],native_adreno_import_memory[4];
extern "C" volatile uint64_t native_adreno_import_clean;
constexpr uintptr_t Alias=0x500000000000;
static std::map<uint64_t,char> dram;            // line -> content: 'z' zeros written back, 'g' GPU pixels
static std::set<uint64_t> dirty;                // lines with a dirty zero in the CPU cache
static std::map<uint64_t,unsigned> maintained;  // line -> DC operations
static unsigned passes,barriers,preempt; static bool uncached,badAlias; static uint64_t device=~0ull; static int lastOp;
static void dc(int op,uintptr_t address) {
    const uint64_t line=address-Alias; CHECK(!(line&63) && preempt==1); ++maintained[line]; lastOp=op;
    if(dirty.erase(line) && op!=3)dram[line]='z';
}
IOReturn NativeAdrenoQueryCpuPages(NativeAdrenoCpuState *out){*out={};return kIOReturnSuccess;}
IOReturn NativeAdrenoMaintainOwnedPages(void *,size_t,NativeAdrenoCacheOperation){return kIOReturnSuccess;}
IOReturn NativeAdrenoSetPagesCacheMode(const NativeAdrenoPhysicalSpan *,size_t,bool){return kIOReturnSuccess;}
IOReturn NativeAdrenoReassertWriteCombined(const NativeAdrenoPhysicalSpan *,size_t,uint32_t *){return kIOReturnSuccess;}
bool NativeAdrenoPagesUncached(const NativeAdrenoPhysicalSpan *,size_t){return uncached;}
typedef uintptr_t vm_offset_t;
static bool kernelPage(uint64_t pa){return pa!=device;}
static uintptr_t phystokv(uint64_t pa){return badAlias?0:Alias+pa;}
static void disable_preemption(){++preempt;} static void enable_preemption(){--preempt;}
static bool ml_get_interrupts_enabled(){return true;} static bool ml_at_interrupt_context(){return false;} static int get_preemption_level(){return preempt;}
static void noteMaintenance(uint64_t,size_t){++passes;}
typedef void *thread_call_param_t; struct Call {void (*f)(void *,void *);void *p;}; typedef Call *thread_call_t; static unsigned calls;
#define THREAD_CALL_PRIORITY_HIGH 0
static thread_call_t thread_call_allocate_with_priority(void (*f)(void *,void *),void *,int){return new Call{f,nullptr};}
static void thread_call_free(thread_call_t c){delete c;}
static void thread_call_enter1(thread_call_t c,void *p){c->p=p;++calls;if(calls%2){c->f(nullptr,p);c->p=nullptr;}}   // every other one is still pending at the wait
static bool thread_call_cancel_wait(thread_call_t c){const bool pending=c->p;c->p=nullptr;return pending;}
#include "walk.inc"
static void zeroFill(const NativeAdrenoPhysicalSpan *,size_t){}
static void *const task=reinterpret_cast<void *>(2);
// The pages of the next import: the fixture hands out every other page from next_physical.
static std::vector<uint64_t> nextLines(size_t bytes){std::vector<uint64_t> v;for(size_t o=0;o<bytes;o+=64)v.push_back(fixture.next_physical+2*(o&~size_t(4095))+(o&4095));return v;}
static void surface(const std::vector<uint64_t> &v){dram.clear();dirty.clear();maintained.clear();passes=0;for(auto l:v)dirty.insert(l);}   // XNU's zero fill
static void draw(const std::vector<uint64_t> &v){for(auto l:v)dram[l]='g';}
static void evict(){for(auto l:dirty)dram[l]='z';dirty.clear();}
static size_t black(const std::vector<uint64_t> &v){size_t n=0;for(auto l:v)n+=dram[l]!='g';return n;}
static void once(const std::vector<uint64_t> &v){CHECK(maintained.size()==v.size());for(auto l:v)CHECK(maintained[l]==1);CHECK(passes==1 && lastOp==2 && !preempt);}
int main() {
    uncached=true; uint64_t pages=0;
    for(size_t bytes:{size_t(4096),size_t(65536),size_t(300)*4096,size_t(2)<<20,size_t(10)<<20}) for(bool prepared:{false,true}) {
        const auto v=nextLines(bytes);surface(v);
        NativeAdrenoMemory m;NativeAdrenoPreparedImport p{};
        if(prepared) {
            CHECK(!NativeAdrenoMemory::prepareImport(task,0x10000000,bytes,40,bytes,&p) && p.held() && p.owner_uncached && p.stage==19);
            once(v);
        }
        CHECK(!m.importTask(task,0x10000000,bytes,40,bytes,prepared?&p:nullptr));
        once(v);pages+=bytes/4096;
        CHECK(m.ownerUncached() && dirty.empty() && native_adreno_import_stage==19 && native_adreno_import_clean==pages);
        for(int submit=0;submit<3;++submit)CHECK(!m.publishForDevice(0,bytes,true) && !m.acquireDeviceWrites(0,bytes));
        once(v);draw(v);evict();CHECK(!black(v));
        CHECK(!m.release() && !fixture.imports_live && fixture.metadata.empty());
    }
    const unsigned uncachedImports=native_adreno_pool_stats_uncached[1];CHECK(uncachedImports==10);
    // A prepared import of another range is not used: each of the two is cleaned once.
    {
        NativeAdrenoPreparedImport p{};NativeAdrenoMemory m;auto v=nextLines(8192);surface(v);
        CHECK(!NativeAdrenoMemory::prepareImport(task,0x20000000,8192,40,8192,&p));once(v);
        v=nextLines(4096);surface(v);CHECK(!m.importTask(task,0x30000000,4096,40,4096,&p) && p.held());once(v);pages+=3;
        NativeAdrenoMemory::discardImport(&p);CHECK(!m.release() && !fixture.imports_live && native_adreno_import_clean==pages);
    }
    // A device page (the firmware framebuffer) has no line and no alias.
    {
        const auto v=nextLines(12288);surface(v);device=v[64];NativeAdrenoMemory m;
        CHECK(!m.importTask(task,0x10000000,12288,40,12288));CHECK(maintained.size()==128 && !maintained.count(device));pages+=3;
        CHECK(!m.release());device=~0ull;
    }
    // An error fails the import and leaves nothing behind.
    for(bool prepared:{false,true}) {
        badAlias=true;NativeAdrenoMemory m;NativeAdrenoPreparedImport p{};
        if(prepared)CHECK(NativeAdrenoMemory::prepareImport(task,0x10000000,65536,40,65536,&p)==kIOReturnUnsupported && !p.held() && p.stage==20);
        CHECK(m.importTask(task,0x10000000,65536,40,65536,prepared?&p:nullptr)==kIOReturnUnsupported);
        CHECK(native_adreno_import_stage==20 && !m.backed() && !m.ownerUncached() && !fixture.imports_live && fixture.metadata.empty());
        CHECK(!m.release() && native_adreno_import_clean==pages && !native_adreno_import_memory[0] && !preempt);badAlias=false;
    }
    // Cacheable imports are as before: nothing at the import, one pass before and one after the GPU.
    uncached=false;
    for(bool prepared:{false,true}) {
        const auto v=nextLines(65536);surface(v);NativeAdrenoMemory m;NativeAdrenoPreparedImport p{};
        if(prepared)CHECK(!NativeAdrenoMemory::prepareImport(task,0x10000000,65536,40,65536,&p));
        CHECK(!m.importTask(task,0x10000000,65536,40,65536,prepared?&p:nullptr) && !m.ownerUncached() && !passes);
        CHECK(!m.publishForDevice(0,65536,true) && passes==1);draw(v);CHECK(!m.acquireDeviceWrites(0,65536) && passes==2 && !black(v));CHECK(!m.release());
    }
    CHECK(native_adreno_import_clean==pages && native_adreno_pool_stats_uncached[1]==uncachedImports+2);
    std::printf("PASS imports, write-combined: every line cleaned and invalidated once, before the import is reported, none later (4 KiB to 10 MiB, direct and prepared)\n");
    std::printf("PASS imports: unused prepared one, device page, failed clean, cacheable imports as before\n");
}
