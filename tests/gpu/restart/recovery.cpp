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
#include "NativeAdrenoPreempt.h"
#include "PongAdrenoCpProfile.h"
static uint64_t ticks;
static uint64_t now(void*) {return ticks;}
void IODelay(unsigned n){ticks+=n;}
static void IOSleep(unsigned n){ticks+=1000*n;}
static bool noAck,badScratch,noLock,badPower,failMask,noStay,locked;
static unsigned resets,held;
static uint32_t regs[0x25000],ringData[8192],fenceData[1024],scratch[1024],ram[70000];
static uint32_t ringData1[8192],fenceData1[1024];
static uint8_t sqe[4096],record[2][4096],smmu[2][4096];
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
struct Submit {unsigned loaded=0;NativeAdrenoVm *pongActiveVm(){return &vm;}unsigned loadedRing(){return loaded;}} sub;
struct Device {
    NativeAdrenoRing ring;
    bool started=true,irq_attached=true,poisoned=false;
    uint32_t irq_gate=0;
    struct { NativeAdrenoRingIo registers; } ops;
    struct {int programMask(void*){return failMask;}} irq;
    volatile uint8_t *gpu_cpu[11]={sqe,(uint8_t*)ringData,(uint8_t*)fenceData,nullptr,(uint8_t*)scratch,record[0],record[1],smmu[0],smmu[1],(uint8_t*)ringData1,(uint8_t*)fenceData1};
    struct {uint64_t iova,bytes;} gpu_buffers[11]={{0x10000,4096},{0x20000,sizeof ringData},{0x30000,4096},{0x40000,4096},{0x50000,4096},{0x60000,4096},{0x70000,4096},{0x80000,4096},{0x90000,4096},{0xa0000,sizeof ringData1},{0xb0000,4096}};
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
// The packets of a ring from word `at`: opcode and first payload word of each, until the end.
struct Packet {unsigned op;uint32_t first;};
static unsigned packets(const uint32_t *ring,uint32_t at,uint32_t end,Packet *out) {
 unsigned n=0;
 while(at!=end) {
  const uint32_t h=ring[at],count=h>>28==7?h&0x3fff:h&0x7f;
  assert(h>>28==7 || h>>28==4);
  out[n++]={h>>28==7?(h>>16)&127:0x100,count?ring[(at+1)&8191]:0};
  at=(at+1+count)&8191;
 }
 return n;
}
// Two rings on the model: what a job of the second one looks like, how the CP gets there and back, and that a restart leaves nothing behind.
static void twoRings(const NativeAdrenoRingIo &io,const NativeAdrenoRingCache &cache) {
 static NativeAdrenoRing second;
 assert(!second.attachSecondary(&io,&cache,ringData1,sizeof ringData1,0xa0000,fenceData1,sizeof fenceData1,0xb0000));
 assert(!dev.ring.setPreempt(0x60000,0x80000,0x30008) && !second.setPreempt(0x70000,0x90000,0xb0008));
 assert(!second.writePreemptRecord(record[1]) && NativeAdrenoPreempt::recordWptr(record[1])==0);
 uint32_t ib[4]={0,0x1234,0,16},issued=0,from=second.writePointer();
 assert(!AdrenoPM4Type7(0x3f,3,ib));
 Packet p[64];
 // As before: nothing says that the CP may leave the job halfway
 second.setCurrent(false);
 assert(!second.submitFramed(ib,4,100,&issued) && issued==100 && second.restorePending());
 unsigned n=packets(ringData1,from,second.writePointer(),p);
 for(unsigned i=0;i<n;++i)assert(p[i].op!=0x65 || (p[i].first!=0xd && p[i].first!=0xe));
 assert(p[n-1].op==0x6b);
 // With the marks: they stand right around the job, inside the ones for IFPC, and the yield is still the last word
 second.setInterruptible(true);
 from=second.writePointer();
 assert(!second.submitFramed(ib,4,101,&issued) && issued==101);
 n=packets(ringData1,from,second.writePointer(),p);
 unsigned at=0;
 while(p[at].op!=0x3f)++at;
 assert(p[at-1].op==0x65 && p[at-1].first==0xd && p[at+1].op==0x65 && p[at+1].first==0xe && p[n-1].op==0x6b && p[n-2].op==0x65 && p[n-2].first==0x100);
 unsigned marks=0;
 for(unsigned i=0;i<n;++i)marks+=p[i].op==0x65;
 assert(marks==4);
 // The switch, saving all or not
 NativeAdrenoPreempt sw;
 NativeAdrenoPreemptIo pio{};
 pio.write32=io.write32;pio.read32=io.read32;pio.barrier=io.barrier;pio.gmu_write32=io.write32;
 static int owners;
 pio.oob_acquire=[](void*){++owners;return true;};
 pio.oob_release=[](void*){assert(owners);--owners;};
 NativeAdrenoPreemptRings pages{{0x60000,0x70000},{0x80000,0x90000},{record[0],record[1]},{smmu[0],smmu[1]}};
 assert(!sw.attach(&pio,pages,0,now,nullptr) && !owners && regs[0x8e50]==1);
 assert(sw.trigger(1,true) && regs[0x8a0]==0x341 && regs[0x8a1]==0x90000 && regs[0x8a3]==0x70000 && regs[0x1f8c4]==1 && owners==1);
 assert(!sw.complete() && sw.inFlight());
 regs[0x8a0]&=~1u;
 assert(sw.complete() && sw.loaded()==1 && sw.releaseKeepalive() && !regs[0x1f8c4] && owners==1);    // GX stays up while the second ring runs
 sw.saveAll(true);
 assert(sw.trigger(0,true) && regs[0x8a0]==0x141 && regs[0x8a3]==0x60000);
 assert(sw.rearm(0x341) && regs[0x8a0]==0x141);
 regs[0x8a0]&=~1u;
 assert(sw.complete() && !sw.loaded() && sw.releaseKeepalive() && !owners);
 // The CP left its read pointer in the record. A restart empties the ring, so the record has to begin anew with it
 assert(NativeAdrenoPreempt::recordWord(record[1],20)==0);
 record[1][20]=0x55;
 assert(!second.restartSecondary(101) && !second.writePreemptRecord(record[1]));
 assert(NativeAdrenoPreempt::recordWord(record[1],20)==0 && NativeAdrenoPreempt::recordWptr(record[1])==0 && !second.writePointer() && second.lastSubmitted()==101 && fenceData1[1]==101);
 // The picture of a hang is of the ring that the CP runs
 ringData[7]=1;ringData1[7]=2;sub.loaded=1;
 pongSnapshot(1,2,3,4,base+1,0,100,0,10);
 assert(hang.ringVa==0xa0000 && hang.data[7]==2);pong_hang_done();
 sub.loaded=0;
 pongSnapshot(1,2,3,4,base+1,0,100,0,10);
 assert(hang.ringVa==0x20000 && hang.data[7]==1);pong_hang_done();
 puts("PASS two rings: marks around a job, both ways of saving, GX held, the record after a restart, the right ring in the picture");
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
 twoRings(io,cache);
}
