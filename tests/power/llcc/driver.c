/* PongLlcc.c itself on a made-up cache: what it reads and writes, in which order, and every way to fail. */
#include <assert.h>
#include "kernel.h"
#include "PongLlcc.c"
int root=1,wakeups; char out[8192]; uint64_t clock_now; unsigned slept;
static uint32_t reg[PongLlccWindow/4],version=0x03010000,banks=4u<<28; static bool active[32];
static int boot=-2; static unsigned route=99,ops,refuse,stuck=99,deaf=99,logs; static bool gpu_refuses;
bool PE_parse_boot_argn(const char *n,void *v,int size) {assert(!strcmp(n,"pong-slc") && size==4);if(boot==-2)return false;*(int *)v=boot;return true;}
void IOLog(const char *f,...) {(void)f;logs++;}
void IODelay(unsigned us) {assert(us==1);}
vm_offset_t ml_io_map(vm_offset_t p,vm_size_t n) {assert(p==0x19a00000 && n==0x38000);return p;}
vm_offset_t ml_io_map_with_prot(vm_offset_t p,vm_size_t n,vm_prot_t r) {assert(p==0x19234000 && n==0x4000 && r==VM_PROT_READ);return p;}
static bool ours(unsigned id) {return id==1 || id==5 || id==11 || id==12 || id==13 || id==23 || id==31;}
static bool config(uint32_t at) {return at==0x21f00 || at==0x21f04 || at==0x21f20 || at==0x21f2c || (at>=0x21000 && at<0x21100 && ours((at-0x21000)/8));}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {
    if(++ops==refuse)return 1;
    if(a==0x1923400c) {*v=banks;return 0;}
    const uint32_t at=(uint32_t)(a-0x19a00000); assert(at<PongLlccWindow);
    if(at==0x34000) {*v=version;return 0;}
    if(config(at)) {*v=at==0x21000+8*deaf?0:reg[at/4];return 0;}
    assert(at%0x1000==4 && ours(at>>12));
    const unsigned id=at>>12; *v=id==stuck?3:active[id]?1:2; return 0;
}
int pong_gpu_st32(uintptr_t a,uint32_t v) {
    const uint32_t at=(uint32_t)(a-0x19a00000); assert(at<PongLlccWindow);
    if(++ops==refuse)return 1;
    if(config(at)) {reg[at/4]=v;return 0;}
    assert(at%0x1000==0 && ours(at>>12)); const unsigned id=at>>12;
    if(v&1)assert(v==3 || v==5); else {
        assert(v==2 || v==4); assert(reg[(0x21000+8*id)/4] && (reg[(0x21004+8*id)/4]>>16));       // Sized before it starts
        if(v==4 && id>=11 && id<=12)assert(!route || route==99 || gpu_refuses);                    // No GPU traffic into a slice that stops
        if(id!=stuck)active[id]=v==2;
    }
    return 0;
}
int pong_gpu_slc_route(unsigned id) {if(id)assert(id==12 && active[12] && active[11]);route=id;return gpu_refuses;}
static int set(int v) {struct sysctl_oid o;struct sysctl_req r={out,&v};return sysctl_pong_llcc(&o,NULL,0,&r);}
static const char *stats(void) {struct sysctl_oid o;struct sysctl_req r={out,NULL};assert(!sysctl_pong_llcc_stats(&o,NULL,0,&r));return out;}
static unsigned map(void) {unsigned m=0;for(unsigned i=0;i<32;i++)m|=(unsigned)active[i]<<i;return m;}
static void fresh(void) {memset(&llcc,0,sizeof llcc);llcc.mode=-1;llcc.error="none";memset(reg,0,sizeof reg);reg[0x21f04/4]=~0u;memset(active,0,sizeof active);
    boot=-2;route=99;ops=refuse=0;stuck=deaf=99;gpu_refuses=false;version=0x03010000;banks=4u<<28;root=1;}
enum { Cpu=1u<<1|1u<<5|1u<<13|1u<<23|1u<<31,Gpu=1u<<11|1u<<12 };
int main(void) {
    unsigned n=0;
    fresh();root=0;assert(set(1)==EPERM && !ops);root=1;assert(set(3)==EINVAL && set(-1)==EINVAL && !ops);
    fresh();stats();assert(strstr(out,"mode=-1 error=\"none\" look=\"ok\" version=3010000 banks=4") && !map());
    fresh();assert(!set(0) && !map() && route==99);
    const int walk[]={1,2,1,0,2,0,1,1,2,2,0};
    for(unsigned i=0;i<sizeof walk/sizeof *walk;i++) {assert(!set(walk[i]));assert(map()==(walk[i]==2?Cpu|Gpu:walk[i]?Cpu:0));assert(llcc.mode==walk[i]);
        if(route!=99)assert(route==(walk[i]==2?12u:0u));}
    assert(reg[0x21f20/4]==1u<<12 && !reg[0x21f00/4] && !reg[0x21f2c/4] && !(reg[0x21f04/4]&(1u<<13|1u<<31|1u<<23)) && (reg[0x21f04/4]>>1&1));
    // At boot
    fresh();pong_llcc_start();assert(map()==(PongLlccAtBoot==2?Cpu|Gpu:Cpu));
    fresh();boot=-1;pong_llcc_start();assert(!ops && llcc.mode==-1); fresh();boot=2;pong_llcc_start();assert(map()==(Cpu|Gpu) && route==12);
    // The wrong chip: nothing is written
    fresh();version=0x04010000;assert(set(2)==EIO && !map() && strstr(stats(),"not version 2.1")); fresh();banks=2u<<28;assert(set(2)==EIO && !map());
    // A slice that hangs, one that does not take its size, a GPU that does not follow
    fresh();stuck=13;assert(set(1)==EIO && llcc.mode==-1 && !strcmp(llcc.error,"a slice does not start"));stuck=99;assert(!set(1) && map()==Cpu);
    stuck=5;assert(set(0)==EIO && llcc.mode==1);stuck=99;assert(!set(0) && !map());
    fresh();deaf=12;assert(set(2)==EIO && !active[12] && route==99);
    fresh();gpu_refuses=true;assert(set(2)==EIO && llcc.mode==-1);gpu_refuses=false;assert(!set(2) && route==12);
    gpu_refuses=true;assert(set(0)==EIO && map()==(Cpu|Gpu));
    // The bus refuses the k-th access: an error, no further access ever
    for(unsigned k=1;;k++) {fresh();refuse=k;const int rc=set(2);if(ops<k) {assert(!rc);n=k-1;break;}
        assert(rc==EIO && llcc.refused && ops==k);refuse=0;const unsigned was=ops;assert(set(1)==EIO && set(0)==EIO && ops==was);assert(strstr(stats(),"refused=1") && ops==was);}
    printf("driver: all passed, %u accesses for both groups, each refused once\n",n); return 0;
}
