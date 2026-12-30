/* PongMemVote.c with real threads: many disk threads and the worker on a made-up voting block that takes a moment for each vote. No request may
 * be under way while the vote in force is below the disk's. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>
#define STUB_KERNEL_H
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t; typedef int vm_prot_t,kern_return_t,wait_result_t; typedef void *event_t,*thread_t;
enum { VM_PROT_READ=1,KERN_SUCCESS=0,THREAD_UNINT=0,THREAD_AWAKENED=0,Z_WAITOK=0,Z_ZERO=0,NSEC_PER_MSEC=1000000 };
#define THREAD_CONTINUE_NULL NULL
#define LCK_GRP_DECLARE(n,s) int n __attribute__((unused))
#define LCK_MTX_DECLARE(n,g) pthread_mutex_t n=PTHREAD_MUTEX_INITIALIZER
#define lck_mtx_lock pthread_mutex_lock
#define lck_mtx_unlock pthread_mutex_unlock
static size_t scnprintf(char *b,size_t n,const char *f,...) {va_list a;va_start(a,f);int r=vsnprintf(b,n,f,a);va_end(a);return (size_t)r<n?(size_t)r:n-1;}
#define kalloc_data(n,f) calloc(1,n)
#define kfree_data(p,n) free(p)
#define kauth_cred_get() 0
#define kauth_cred_issuser(c) 1
struct sysctl_req { const void *oldptr;const void *newptr; };
struct sysctl_oid { int x; };
#define SYSCTL_HANDLER_ARGS (struct sysctl_oid *oidp,void *arg1,int arg2,struct sysctl_req *req)
#define SYSCTL_PROC(...) struct unused_oid
static int SYSCTL_OUT(struct sysctl_req *r,const void *p,size_t n) {(void)r;(void)n;if(p)puts(p);return 0;}
static int sysctl_handle_int(struct sysctl_oid *o,int *v,int a,struct sysctl_req *r) {(void)o;(void)a;if(r->newptr)memcpy(v,r->newptr,4);return 0;}
/* The clock runs 20 times as fast as the wall: 500 ms are 25 */
static uint64_t mach_absolute_time(void) {return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW)*20*12/625;}
static uint64_t mach_continuous_time(void) {return mach_absolute_time();}
static void nanoseconds_to_absolutetime(uint64_t n,uint64_t *t) {*t=n*12/625;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n) {*n=t*625/12;}
/* One waiting room for all events, as strict as the kernel's: a wakeup between assert_wait and thread_block is not lost */
static pthread_mutex_t room=PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t bell=PTHREAD_COND_INITIALIZER;
static struct { event_t on; bool up; } seat[16]; static _Thread_local int self=-1; static atomic_int seats; static _Thread_local unsigned limit;
static int sit(void) {if(self<0)self=seats++;return self;}
static int assert_wait_timeout(event_t e,int i,unsigned ms,unsigned s) {(void)i;(void)s;pthread_mutex_lock(&room);assert(!seat[sit()].on);seat[self].on=e;seat[self].up=false;limit=ms;pthread_mutex_unlock(&room);return 0;}
static int assert_wait(event_t e,int i) {return assert_wait_timeout(e,i,0,0);}
#define current_thread() NULL
static void clear_wait(thread_t t,int r) {(void)t;(void)r;pthread_mutex_lock(&room);seat[self].on=NULL;pthread_mutex_unlock(&room);}
static void thread_block(void *c) {
    (void)c;pthread_mutex_lock(&room);
    struct timespec t;clock_gettime(CLOCK_REALTIME,&t);const uint64_t n=(uint64_t)t.tv_nsec+limit*1000000ull/20;t.tv_sec+=(time_t)(n/1000000000);t.tv_nsec=(long)(n%1000000000);
    while(!seat[self].up)if(!limit)pthread_cond_wait(&bell,&room);else if(pthread_cond_timedwait(&bell,&room,&t))break;
    seat[self].on=NULL;pthread_mutex_unlock(&room);
}
static void thread_wakeup(event_t e) {pthread_mutex_lock(&room);for(int i=0;i<16;i++)if(seat[i].on==e)seat[i].up=true;pthread_cond_broadcast(&bell);pthread_mutex_unlock(&room);}
struct start { void (*f)(void *,wait_result_t); };
static void *begin(void *p) {((struct start *)p)->f(NULL,0);return NULL;}
static int kernel_thread_start(void (*f)(void *,wait_result_t),void *a,thread_t *t) {(void)a;static struct start s;s.f=f;pthread_t p;pthread_create(&p,NULL,begin,&s);*t=(void *)1;return 0;}
#define vote gpu_vote
#include "PongAdrenoPower.c"
#undef vote
/* The hardware's side is not the question here: the driver's lease goes straight to this */
static atomic_uint in_force; static atomic_uint votes_sent,slower; static const char *fake_lease(const uint32_t *,unsigned);
#include "PongMemVote.c"
int main(void);
uint64_t pong_gpu_touch_at; uint32_t pong_edge_frames;
bool pong_panel_dark(void) {return false;} unsigned pong_gpu_state(void) {return 5;} unsigned pong_touch_state(void) {return 208;}
uint32_t pong_cpufreq_khz(unsigned d) {(void)d;return 0;} unsigned pong_heat_cap(unsigned g,const uint32_t *c,unsigned top) {(void)g;(void)c;return top;}
bool pong_adsp_take_tcs(void) {return true;} bool pong_adsp_try_tcs(void) {return true;} void pong_adsp_drop_tcs(void) {} void IODelay(unsigned us) {(void)us;} void IOSleep(unsigned ms) {(void)ms;}
uint64_t pong_cpu_idle_mach(int c) {(void)c;return mach_absolute_time();}
const PongPowerTables *pong_gpu_power_table(void) {return NULL;}
vm_offset_t ml_io_map(vm_offset_t p,vm_size_t n) {(void)n;return p;} vm_offset_t ml_io_map_with_prot(vm_offset_t p,vm_size_t n,vm_prot_t q) {(void)n;(void)q;return p;}
int pong_gpu_ld32(uintptr_t a,uint32_t *v) {(void)a;*v=0;return 0;} int pong_gpu_st32(uintptr_t a,uint32_t v) {(void)a;(void)v;return 0;}
static const char *fake_lease(const uint32_t *data,unsigned n) {
    assert(n==3);
    const unsigned peak=pong_mem_peak(data[1]&~PONG_MEM_COMMIT),was=in_force;
    if(peak<was)in_force=peak;                          // down at once, up only at the end
    if(slower)usleep(arc4random_uniform(slower));
    in_force=peak;votes_sent++;
    return NULL;
}
static atomic_bool over; static atomic_ullong requests,cold; static unsigned need,low;
static void *client(void *p) {
    const unsigned me=(unsigned)(uintptr_t)p;
    while(!over) {
        const unsigned was=in_force;
        if(pong_memvote_disk()) {
            for(unsigned i=arc4random_uniform(me==1?40:4)+1;i--;) {
                assert(in_force>=need || !floor_low || !mv.on);        // fast from the first command to the last
                if(me<4)usleep(arc4random_uniform(me==2?3000:100));
            }
            assert(in_force>=need || !floor_low || !mv.on);
        } else assert(!floor_low || disk_late);
        pong_memvote_ufs_done();
        requests++;if(was<need)cold++;
        usleep(arc4random_uniform(me&1?400000:200000));    // after 25 ms without any of them the memory slows down
    }
    return NULL;
}
static int call(int (*f) SYSCTL_HANDLER_ARGS,int v) {struct sysctl_oid o; struct sysctl_req r={NULL,&v};return f(&o,NULL,0,&r);}
int main(void) {
    mv.ready=true;
    for(unsigned i=0;i<3;i++)mv.bcm[i]=(struct pong_mem_bcm){.address=0x50000+4*i,.unit=i==1?762939:600000,.width=i==1?4:16,.vcd=(uint8_t)i};
    const struct pong_mem_want lowest[PongMemClients]={[PongMemTest]={0,1761718,1761718}},firm[PongMemClients]={[PongMemTest]=pong_mem_level[4]};
    const uint32_t none[3]={0,0,0};
    pong_mem_aggregate(mv.bcm,lowest,none,mv.floor);pong_mem_aggregate(mv.bcm,firm,mv.floor,mv.base);
    need=pong_mem_units(&mv.bcm[1],PongMemDiskPeak,4);low=pong_mem_peak(mv.floor[1]);in_force=pong_mem_peak(mv.base[1]);
    slower=300;assert(!call(sysctl_pong_memvote,1));
    pthread_t t[6];for(unsigned i=0;i<6;i++)pthread_create(&t[i],NULL,client,(void *)(uintptr_t)i);
    unsigned lows=0;
    for(unsigned i=0;i<4000;i++) {usleep(2000);lows+=in_force==low;}
    over=true;for(unsigned i=0;i<6;i++)pthread_join(t[i],NULL);
    if(disk_late || disk_busy || cold<=20 || lows<=20) {printf("FAIL late=%u busy=%u cold=%llu lows=%u\n",disk_late,disk_busy,(unsigned long long)cold,lows);abort();}
    printf("PASS threads: %llu requests, %llu of them found slow memory, %u waits, %u votes, slow in %u of 4000 looks\n",requests,cold,disk_waits,votes_sent,lows);
    return 0;
}
