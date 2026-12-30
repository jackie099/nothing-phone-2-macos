// SPDX-License-Identifier: BSD-2-Clause-Patent
// The torch (Lights/PongTorch.c) over a simulated bus arbiter and flash block: only the two sources of the LEDs, never above 250 mA each, no
// write to somebody else's block, and dark after any fault at any transfer.
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static unsigned checks,failures;
#define CHECK(ok,...) do {checks++; if (!(ok)) {failures++; printf("FAILED line %d: ",__LINE__); printf(__VA_ARGS__); printf("\n");}} while (0)
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t;
struct sysctl_req {const int *newptr; int old; char *text;};
typedef struct {void (*f)(void *,void *); bool armed;} *thread_call_t;
#define LCK_GRP_DECLARE(name,text) int name
#define LCK_MTX_DECLARE(name,group) int name
#define lck_mtx_lock(l) (++*(l))
#define lck_mtx_unlock(l) (--*(l))
#define SYSCTL_HANDLER_ARGS (void *oidp,void *arg1,int arg2,struct sysctl_req *req)
#define SYSCTL_PROC(...) _Static_assert(1,"")
#define SYSCTL_OUT(req,from,n) (strlcpy((req)->text,from,n),0)
#define scnprintf snprintf
#define NSEC_PER_SEC 1000000000u
static int sysctl_handle_int(void *oid,int *value,int size,struct sysctl_req *req) {(void)oid; (void)size; req->old=*value; if (req->newptr) *value=*req->newptr; return 0;}
static struct {void (*f)(void *,void *); bool armed;} timer;
static thread_call_t thread_call_allocate(void (*f)(void *,void *),void *a) {(void)a; timer.f=f; return (thread_call_t)&timer;}
static void thread_call_enter_delayed(thread_call_t c,uint64_t when) {(void)c; CHECK(when==4,"looks after %llu s",(unsigned long long)when); timer.armed=true;}
static void clock_interval_to_deadline(uint32_t n,uint32_t scale,uint64_t *when) {(void)scale; *when=n;}

enum {Mine=517,Count=700};
static uint8_t block[256]; static uint32_t version=0x70010000,owner,answer[2]; static long transfers,fail_at,drop_at; static int subtype=7;
static bool lit(void) {return block[0x46]&0x80 && block[0x4e]&15;}
static int milliamps(void)
{
    int sum=0;
    for (int n=0;n<4;n++) if (lit() && block[0x4e]>>n&1) sum+=((block[0x42+n]&0x7f)+1)*(block[0x49]>>n&1 ? 5 : 12)+(block[0x49]>>n&1 ? 0 : 1000);
    return sum;
}
static vm_offset_t ml_io_map(vm_offset_t at,vm_size_t size) {CHECK(!(at&0x3fff) && size==0x4000,"map %lx",at); return at;}
static void IODelay(unsigned us) {(void)us;}
static int pong_gpu_ld32(uintptr_t at,uint32_t *v)
{
    const uintptr_t observer=0xc440000+0x20*Mine,channel=0xc500000+0x1000*Mine; *v=0;
    if (at==0xc400000) *v=version;
    else if (at==0xc400004) *v=Count;
    else if (at>=0xc402000 && at<0xc403000) {const unsigned i=(unsigned)(at-0xc402000)/4; *v=(i==Mine || i==20 ? 0x2eeu : 0x300+i)<<8;}     /* 20: the same block, another's channel */
    else if (at>=0xc42d000 && at<0xc42e000) {const unsigned i=(unsigned)(at-0xc42d000)/4; *v=i==Mine ? owner : i==20 ? 3 : 0;}
    else if (at==observer+8 || at==channel+8) *v=answer[at==channel+8];
    else if (at==observer+0x18) *v=answer[0]>>8;
    else CHECK(false,"read %lx",at);
    return 0;
}
static uint32_t data;
static int pong_gpu_st32(uintptr_t at,uint32_t v)
{
    const uintptr_t observer=0xc440000+0x20*Mine,channel=0xc500000+0x1000*Mine; const unsigned reg=v>>4&255;
    if (at==channel+0x10) {data=v; return 0;}
    CHECK((at==observer && v>>27==1) || (at==channel && v>>27==0),"write %x to %lx",v,at); CHECK(!(v&15) && !(v>>12&0x7fff),"length %x",v);
    transfers++;
    if (transfers==drop_at) {answer[at==channel]=0; return 0;}                                 /* never an answer */
    if (transfers==fail_at) {answer[at==channel]=3; return 0;}
    if (at==observer) {answer[0]=(uint32_t)(reg==4 ? 0x18 : reg==5 ? subtype : block[reg])<<8|1; return 0;}
    CHECK((reg>=0x3e && reg<=0x4e) || reg==0xed,"register %02x written",reg);
    block[reg]=(uint8_t)data; answer[1]=1;
    CHECK(milliamps()<=500,"%d mA",milliamps()); CHECK(!lit() || !(block[0x4e]&6),"other sources: %02x",block[0x4e]);
    CHECK(!lit() || !(block[0x3e]|block[0x41]),"a time limit");
    return 0;
}
#include "torch.inc"
static int put_percent(int p) {struct sysctl_req r={&p,0,NULL}; return torch_level(NULL,NULL,0,&r);}
static void fresh(void) {memset(block,0,sizeof block); block[0x43]=0x55; block[0x49]=0xf0; block[0x4a]=block[0x4d]=0x86; block[0x3e]=0x93; block[0xed]=0x1f; block[0x42]=0x7f; memset(&t,0,sizeof t); timer.armed=false; transfers=0;}
int main(void)
{
    fresh();
    CHECK(!put_percent(0) && !transfers,"0 at the start must not touch the block");
    CHECK(put_percent(-1)==EINVAL && put_percent(101)==EINVAL && !transfers,"limits");
    static const int steps[][2]={{1,10},{2,10},{10,50},{50,250},{99,490},{100,500},{3,10}};
    for (unsigned i=0;i<sizeof steps/sizeof *steps;i++) {CHECK(!put_percent(steps[i][0]) && milliamps()==steps[i][1],"%d%% are %d mA",steps[i][0],milliamps()); CHECK(timer.armed,"nobody looks");}
    CHECK(block[0x43]==0x55 && block[0x49]==0xf9 && block[0xed]==49 && block[0x4a]==0x81,"neighbours: %02x %02x %02x %02x",block[0x43],block[0x49],block[0xed],block[0x4a]);
    CHECK(t.times==1,"%u times",t.times);
    CHECK(!put_percent(0) && !lit() && !block[0x4e] && !(block[0x46]&0x80),"off");
    timer.armed=false; timer.f(NULL,NULL); CHECK(!timer.armed,"looks although it is dark");
    for (int bit=0;bit<8;bit++) for (int which=6;which<8;which++) {                            /* what switches it off */
        fresh(); CHECK(!put_percent(40),"on"); block[which]=(uint8_t)(1<<bit); timer.armed=false; timer.f(NULL,NULL);
        const bool must=which==6 ? bit==0 || bit==6 : bit==0 || (bit>=4 && bit<=6);
        CHECK(lit()==!must && timer.armed==!must && t.offs==must,"fault %d bit %d: lit %d",which,bit,lit());
        if (must) {struct sysctl_req r={NULL,9,NULL}; CHECK(!torch_level(NULL,NULL,0,&r) && r.old==0,"still said to be on"); CHECK(put_percent(40)==EIO && !lit(),"on again in spite of it"); block[which]=0; CHECK(!put_percent(40) && lit(),"on after it");}
    }
    fresh(); CHECK(!put_percent(40),"on"); pong_torch_off(); CHECK(!lit() && !t.percent,"before a sleep"); const long quiet=transfers; pong_torch_off(); CHECK(transfers==quiet,"touched while dark");
    for (int kind=0;kind<2;kind++) for (int from=0;from<3;from++) for (long at=1;at<200;at++) {         /* one fault anywhere: lit as told, or dark and said so */
        fresh(); if (from) CHECK(!put_percent(20),"on");
        const long base=transfers; *(kind ? &drop_at : &fail_at)=base+at;
        const int want=from==2 ? 0 : 60,error=put_percent(want); const bool reached=transfers>=base+at; fail_at=drop_at=0;
        if (!error) CHECK(want ? milliamps()==300 : !lit(),"wrong light after a fault at %ld",at);
        else {CHECK(!want || !lit(),"%s: lit after a fault at %ld",from ? "brighter" : "on",at); CHECK(!t.percent,"said to be lit"); CHECK(!put_percent(0) && !lit(),"off after it");}
        if (!reached) {CHECK(!error,"error without a fault"); break;}
    }
    fresh(); owner=2; CHECK(put_percent(10)==ENXIO && !transfers,"another's block"); owner=0;
    fresh(); version=0x50000000; CHECK(put_percent(10)==ENXIO && !transfers,"another arbiter"); version=0x70010000;
    fresh(); subtype=4; CHECK(put_percent(10)==ENXIO && transfers==2,"another block"); subtype=7;
    char text[128]; struct sysctl_req r={NULL,0,text}; fresh(); CHECK(!put_percent(33) && !torch_status(NULL,NULL,0,&r) && !strncmp(text,"ready, 33%, 1 times; step 0, last error 0;",42),"%s",text);
    CHECK(!torch_lock,"still locked");
    printf("%u checks, %u failed\n",checks,failures);
    return failures!=0;
}
