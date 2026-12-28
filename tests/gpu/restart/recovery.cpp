// PongRecovery.inc and PongHang.inc with the real ring, CP start and packet builder, over a model of the registers they use: every step that can
// fail does so once, and the GPU counts as restarted only when all of them passed.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <cstdlib>
#include "AdrenoPM4.h"
#include "NativeAdrenoCpInit.h"
#include "PongAdrenoCpProfile.h"
static uint64_t ticks;
static uint64_t now(void*) {return ticks;}
void IODelay(unsigned n){ticks+=n;}
static void IOSleep(unsigned n){ticks+=1000*n;}
static bool noAck,badScratch,noLock,badPower,failMask,noStay,locked;
static unsigned resets,held;
static uint32_t regs[0x25000],ringData[8192],fenceData[1024],scratch[1024],ram[70000];
static uint8_t sqe[4096];
static const uint8_t PongAdrenoSqeFirmware[]={7,6,5,4,3,2,1,0};
static const size_t PongAdrenoSqeFirmwareBytes=8;
static uint32_t rd(uint32_t r){assert(r<0x25000);return regs[r];}
static bool wr(uint32_t r,uint32_t v){
    assert(r<0x25000);regs[r]=v;
    if(r==GEN7_RBBM_GBIF_HALT && !noAck)regs[GEN7_RBBM_GBIF_HALT_ACK]=v;
    if(r==GEN7_RBBM_SW_RESET_CMD && v){assert(regs[GEN7_RBBM_GBIF_HALT_ACK]);++resets;regs[0x806]=regs[0x807]=0;}
    if(r==0x807){
        regs[0x806]=v;
        if(v==18 && !badScratch) {assert((ringData[12]>>16&127)==0x3d);scratch[0]=ringData[15];}
    }
    return true;
}
static bool wr64(uint32_t r,uint64_t v){return wr(r,v)&&wr(r+1,v>>32);}
using NativeAdrenoRestart=IOReturn(*)(void*,NativeAdrenoRing*,uint32_t);
constexpr uint64_t base=0x100400000;
struct NativeAdrenoVm{
 uint64_t handleAt(uint64_t va){return va>=base && va-base<sizeof ram;}
 int describe(uint64_t,uint64_t *b,size_t *sz,unsigned *perm){*b=base;*sz=sizeof ram;*perm=3;return 0;}
 int headWords(uint64_t,uint64_t va,uint32_t *out,uint32_t n){memcpy(out,&ram[(va-base)/4],n*4);return 0;}
}vm;
struct Submit {NativeAdrenoVm *pongActiveVm(){return &vm;}} sub;
struct Device {
    NativeAdrenoRing ring;
    bool started=true,irq_attached=true,poisoned=false;
    uint32_t irq_gate=0;
    struct { NativeAdrenoRingIo registers; } ops;
    struct {int programMask(void*){return failMask;}} irq;
    volatile uint8_t *gpu_cpu[5]={sqe,(uint8_t*)ringData,(uint8_t*)fenceData,nullptr,(uint8_t*)scratch};
    struct {uint64_t iova,bytes;} gpu_buffers[5]={{0x10000,4096},{0x20000,sizeof ringData},{0x30000,4096},{0x40000,4096},{0x50000,4096}};
    Submit *submit=&sub;
} dev,*gpu=&dev;
extern "C" const char *pong_gx_stay(){if(noStay)return "GX does not stay up";++held;return nullptr;}
extern "C" void pong_gx_allow(){assert(held && !locked);--held;}
extern "C" bool pong_reset_enter(){assert(!locked && held==1);return locked=!noLock;}
extern "C" void pong_reset_leave(){assert(locked);locked=false;}
static bool pong_gpu_held_power(){return !badPower;}
static bool faulted(){return gpu->poisoned;}
static bool hardware_init(){return wr(GEN7_CP_PROTECT_CNTL,11);}
static int cp_error(const char*,IOReturn status=kIOReturnIOError){return status;}
static void note(const char*,int,uint32_t){}
static bool wait_bootstrap(uint32_t n,const char*){return regs[0x806]==n;}
#include "PongHang.inc"
#include "PongRecovery.inc"
static int run(){
 dev.poisoned=false;
 dev.irq_gate=0;
 int rc=pongRestart(nullptr,&dev.ring,5);
 assert(!locked && !held);
 return rc;
}
int main(){
 auto io=NativeAdrenoRingIo{nullptr,[](void*,uint32_t r,uint32_t v){return int(!wr(r,v));},
 [](void*,uint32_t r,uint32_t *v){*v=rd(r);return 0;},[](void*){return 0;},nullptr,nullptr};
 dev.ops.registers=io;
 NativeAdrenoRingCache cache{nullptr,[](void*,const volatile uint32_t*,size_t){return 0;},[](void*,volatile uint32_t*,size_t){return 0;}};
 assert(!dev.ring.attach(&io,&cache,ringData,sizeof ringData,0x20000,fenceData,sizeof fenceData,0x30000));
 noStay=true;assert(run()==kIOReturnNotReady && !resets && !dev.poisoned);noStay=false;
 noLock=true;assert(run()==kIOReturnBusy && !resets && !dev.poisoned);noLock=false;
 badPower=true;assert(run() && !resets);badPower=false;
 dev.poisoned=false;dev.irq_gate=1;
 assert(pongRestart(nullptr,&dev.ring,5) && !resets && !locked && ticks>=100000);
 noAck=true;assert(run() && !resets && dev.poisoned);noAck=false;
 badScratch=true;assert(run() && dev.poisoned && resets==1);badScratch=false;
 failMask=true;assert(run() && dev.poisoned && resets==2);failMask=false;
 assert(!run() && !dev.poisoned && resets==3 && !dev.irq_gate);
 assert(dev.ring.lastSubmitted()==5 && fenceData[1]==5 && fenceData[3]==5 && sqe[0]==3 && sqe[2]==1);
 assert(rd(GEN7_CP_BV_RB_RPTR_ADDR_LO)==0x30008 && rd(GEN7_CP_SQE_INSTR_BASE_LO)==0x10000);
 assert((ringData[2]>>16&127)==0x48 && (ringData[10]>>16&127)==0x66);
 uint32_t nop=0,issued=0;
 assert(!AdrenoPM4Type7(0x10,0,&nop)&&!dev.ring.submit(&nop,1,&issued)&&issued==6);
 pongSnapshot(1,2,3,4,base,base+sizeof ram-8,100,0,80000);
 assert(hang.words1==65536 && hang.words2==2 && hang.bytes==80+4*(8192+65536+2));
 const void *p;size_t size;
 assert(!pong_hang_read(&p,&size)&&pong_hang_read(&p,&size)==EBUSY);
 pongSnapshot(1,2,3,4,base+1,0,100,0,10);
 assert(hang.sequence==1);pong_hang_done();
 pongSnapshot(1,2,3,4,base+1,0,100,0,10);
 assert(!hang.words1&&!hang.words2);
 ram[0]=0x70bf8003;ram[1]=uint32_t(base+sizeof ram-8);ram[2]=1;ram[3]=2;ram[69998]=0x70100001;
 pongSnapshot(1,2,3,4,base,base+sizeof ram-8,1,0,4);
 assert(!pong_hang_read(&p,&size)&&hang.words1==4&&hang.words2==2);
 assert(p==&hang && size==hang.bytes && size==80+4*(8192+4+2));pong_hang_done();
 puts("PASS restart: real PM4, ring and ME init, reset exclusion, power, IRQ drain, GX halt, scratch, mask, next fence, bounded snapshot and lease");
}
