// The phone's random generator (package/Gpu/PongRandom.c) over a simulated block: only its two words are read, a number only when the block says it has one, 64 bytes
// or nothing go to the kernel, none stay on the stack's copy, a broken block is no reason to stop, and the next time is half an hour later.
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#define NSEC_PER_SEC 1000000000ull
#define STARTUP(a,b,f) static void (*const startup)(void)=f
#define SYSCTL_HANDLER_ARGS (void *oidp,void *arg1,int arg2,struct request *req)
#define SYSCTL_PROC(...) struct unused_proc
#define SYSCTL_OUT(req,text,n) (memcpy((req)->out,text,n),0)
#define scnprintf snprintf
#define THREAD_CALL_DELAY_LEEWAY 1
#define need(x) do {if (!(x)) {printf("line %d: %s\n",__LINE__,#x); exit(1);}} while (0)
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t; typedef void *thread_call_param_t;
struct request {void *newptr; char out[256];};
typedef struct call {void (*f)(void *,void *);} *thread_call_t;
static struct call one;
static uint64_t now=1000,when,slack; static bool no_map,no_call,mute; static int refuse=-1,kind; static unsigned reads,waits,mixed,delay; static uint32_t given[16],next=7;
static uint8_t taken[64];
static thread_call_t thread_call_allocate(void (*f)(void *,void *),void *p) {need(!p); one.f=f; return no_call ? NULL : &one;}
static bool thread_call_enter_delayed_with_leeway(thread_call_t c,void *p,uint64_t at,uint64_t late,unsigned flags) {need(c==&one && !p && flags==1); when=at; slack=late; return false;}
static uint64_t mach_absolute_time(void) {return now;}
static void clock_interval_to_deadline(uint32_t n,uint32_t scale,uint64_t *at) {*at=now+(uint64_t)n*scale;}
static void clock_interval_to_absolutetime_interval(uint32_t n,uint32_t scale,uint64_t *at) {*at=(uint64_t)n*scale;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) {*ns=t;}
static vm_offset_t ml_io_map(vm_offset_t at,vm_size_t n) {need(at==0x010c0000 && n==0x4000); return no_map ? 0 : 0x70000000;}
static void IODelay(unsigned us) {delay+=us; if (!mute) waits=0;}
static int pong_gpu_ld32(uintptr_t at,uint32_t *v)
{
    if ((int)reads++==refuse) return 1;
    if (at==0x70003004) {*v=waits ? 0xfffffffe : 1; return 0;}
    need(at==0x70003000 && !waits);                     // only these two, and a number only when there is one
    next=next*1664525+1013904223; *v=kind==1 ? 0 : kind==2 ? ~0u : kind==3 ? 5 : next;
    waits=1;
    return 0;
}
static int write_random(void *p,unsigned n) {need(n==64); memcpy(taken,p,64); memcpy(given,p,64); mixed++; return 0;}
static int wiped;
static int pong_memset_s(void *p,size_t n,int v,size_t m) {need(n==64 && m==64 && !v); memset(p,0,64); wiped++; return 0;}
#undef memset_s
#define memset_s pong_memset_s
#include "random.inc"

int main(void)
{
    struct request r={0};
    startup();
    need(mixed==1 && rnd.times==1 && !rnd.failures && wiped==1 && reads>=32 && when==now+1800*NSEC_PER_SEC && slack==180*NSEC_PER_SEC);
    for (int i=1;i<16;i++) need(given[i]!=given[i-1]);
    now=when; one.f(NULL,NULL);
    need(mixed==2 && when==now+1800*NSEC_PER_SEC);
    now+=65*NSEC_PER_SEC; need(!random_status(NULL,NULL,0,&r) && !strcmp(r.out,"times mixed in: 2, last 65 s ago; failures: 0, last answer: good\n"));
    r.newptr=&r; need(random_status(NULL,NULL,0,&r)==EPERM); r.newptr=NULL;
    for (kind=1;kind<4;kind++) one.f(NULL,NULL);        // zeros, ones, one word again and again
    need(mixed==2 && rnd.failures==3 && wiped==5); kind=0;
    for (refuse=0;refuse<32;refuse+=7) {reads=0; waits=0; one.f(NULL,NULL); need(mixed==2 && strstr(rnd.error,"refused"));}
    refuse=-1; mute=true; waits=1; delay=0; one.f(NULL,NULL);
    need(mixed==2 && delay>=10000 && delay<=10100 && !strcmp(rnd.error,"no number within 10 ms"));
    mute=false; waits=0; one.f(NULL,NULL); need(mixed==3 && !rnd.error);        // and it goes on afterwards
    memset(&rnd,0,sizeof rnd); no_map=true; startup(); need(mixed==3 && !strcmp(rnd.error,"no mapping") && when>now);
    no_map=false; no_call=true; memset(&rnd,0,sizeof rnd); startup(); need(mixed==4);
    puts("64 bytes at the start and every half an hour, nothing from a broken block");
    return 0;
}
