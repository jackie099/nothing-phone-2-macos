// SPDX-License-Identifier: BSD-2-Clause-Patent
// PongBell.h with real threads, under ThreadSanitizer. The kernel's wait queue is modelled as it works: one lock per event, a waiter is
// on the queue from assert_wait() on, a wake-up finds only who is on it. Ringers write into a ring and ring, some of them "from the
// interrupt" (heard), some as software requests. The worker's sleeps have a limit of a minute, so a single lost wake-up stops the test.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <stdint.h>
#include <stdbool.h>

// ---- The kernel ----
typedef void *event_t;
typedef struct {pthread_cond_t go;event_t on;bool woken;} *thread_t;
enum {THREAD_UNINT,TIMEOUT_URGENCY_SYS_NORMAL,THREAD_AWAKENED,NSEC_PER_MSEC=1000000};
#define THREAD_CONTINUE_NULL 0
static pthread_mutex_t queue=PTHREAD_MUTEX_INITIALIZER;
static struct {pthread_cond_t go;event_t on;bool woken;} self={PTHREAD_COND_INITIALIZER,0,false};    // the only one that waits
static struct timespec until;
static atomic_uint timeouts;
static thread_t current_thread(void) {return (thread_t)&self;}
static void thread_wakeup(event_t e)
{
    pthread_mutex_lock(&queue);
    if (self.on==e) {self.on=0;self.woken=true;pthread_cond_signal(&self.go);}
    pthread_mutex_unlock(&queue);
}
static void clear_wait(thread_t t,int why)
{
    (void)t;(void)why;
    pthread_mutex_lock(&queue);
    if (self.on) {self.on=0;self.woken=true;}
    pthread_mutex_unlock(&queue);
}
static void assert_wait_timeout_with_leeway(event_t e,int i,int u,uint32_t n,uint32_t leeway,uint32_t scale)
{
    (void)i;(void)u;(void)leeway;
    pthread_mutex_lock(&queue);
    clock_gettime(CLOCK_REALTIME,&until);
    const uint64_t ns=(uint64_t)until.tv_nsec+(uint64_t)n*scale;
    until.tv_sec+=ns/1000000000;until.tv_nsec=ns%1000000000;
    self.on=e;self.woken=false;
    pthread_mutex_unlock(&queue);
}
static void thread_block(int c)
{
    (void)c;
    pthread_mutex_lock(&queue);
    while (!self.woken)
        if (pthread_cond_timedwait(&self.go,&queue,&until)) {self.on=0;atomic_fetch_add(&timeouts,1);break;}
    pthread_mutex_unlock(&queue);
}
#define _KERN_THREAD_H_
#include "bell-host.h"          // PongBell.h without its kernel includes, made by run.sh

// ---- The test ----
#ifndef LIMIT
#define LIMIT 60000
#endif
static struct pong_bell bell;
static atomic_uint wrote[3];
static void pause_ns(unsigned ns) {if (ns) nanosleep(&(struct timespec){.tv_nsec=ns},NULL);}
static void *ringer(void *arg)
{
    const unsigned me=(unsigned)(uintptr_t)arg;
    unsigned s=me*77+1;
    for (unsigned n=0;n<60000;n++) {
        atomic_fetch_add_explicit(&wrote[me],1,memory_order_release);           // the work,
        if (me<2) __atomic_fetch_add(&bell.heard,1u,__ATOMIC_RELEASE);          // and then the bell
        pong_bell_ring(&bell);
        s=s*1103515245u+12345u;
        if (!(s>>16&15)) pause_ns((s>>20&0xfff)*8);
    }
    return NULL;
}
static uint64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC,&t);
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static int race(void)
{
    pthread_t t[3];
    unsigned got[3]={0},looks=0;
    const uint64_t from=now_ms();
    bell.trust=PongBellProof;
    for (unsigned i=0;i<3;i++) atomic_store(&wrote[i],0);
    atomic_store(&timeouts,0);
    for (unsigned i=0;i<3;i++) pthread_create(&t[i],NULL,ringer,(void *)(uintptr_t)i);
    while (got[0]+got[1]+got[2]<180000) {
        const unsigned seen=pong_bell_seen(&bell);
        for (unsigned i=0;i<3;i++) got[i]=atomic_load_explicit(&wrote[i],memory_order_acquire);
        looks++;
        if (got[0]+got[1]+got[2]<180000) pong_bell_rest(&bell,seen,LIMIT);
    }
    for (unsigned i=0;i<3;i++) pthread_join(t[i],NULL);
    printf("race: 180000 rings, %u looks, %u timeouts, %llu ms\n",looks,atomic_load(&timeouts),(unsigned long long)(now_ms()-from));
    return atomic_load(&timeouts)!=0;
}

// Every ring counts: the next one comes only when the worker has taken the last, so one that is lost is never made good by a later one.
static atomic_uint taken;
static void *lockstep(void *unused)
{
    (void)unused;
    unsigned s=5;
    for (unsigned n=1;n<=300000;n++) {
        for (volatile unsigned i=0;i<(s>>16&127);i++) {}
        s=s*1103515245u+12345u;
        atomic_store_explicit(&wrote[0],n,memory_order_release);
        pong_bell_ring(&bell);
        while (atomic_load_explicit(&taken,memory_order_acquire)!=n) {}
    }
    return NULL;
}
static int single(void)
{
    pthread_t t;
    unsigned got=0,looks=0;
    atomic_store(&wrote[0],0);atomic_store(&timeouts,0);
    pthread_create(&t,NULL,lockstep,NULL);
    while (got<300000 && atomic_load(&timeouts)<20) {
        const unsigned seen=pong_bell_seen(&bell);
        got=atomic_load_explicit(&wrote[0],memory_order_acquire);
        atomic_store_explicit(&taken,got,memory_order_release);
        looks++;
        if (got<300000) pong_bell_rest(&bell,seen,LIMIT);
    }
    const unsigned lost=atomic_load(&timeouts);
    printf("one at a time: 300000 rings, %u looks, %u timeouts\n",looks,lost);
    if (lost) exit(1);
    pthread_join(t,NULL);
    return 0;
}

// The whole cycle, as in PongIpcc.c, with an interrupt that always works: whatever the timing, none may be called lost.
static void send(void)
{
    atomic_fetch_add_explicit(&wrote[0],1,memory_order_release);
    __atomic_fetch_add(&bell.heard,1u,__ATOMIC_RELEASE);
    pong_bell_ring(&bell);
}
enum {Messages=200000,Exact=40};
static atomic_uint gap;
static void *sender(void *unused)
{
    (void)unused;
    unsigned s=11;
    // Exactly between a look and its nap, and then nothing for longer than the grace, 40 times.
    for (unsigned n=0;n<Exact;n++) {
        atomic_store(&gap,1);
        while (atomic_load(&gap)!=2) {}
        send();
        atomic_store(&gap,3);
        pause_ns(60000000);
    }
    for (unsigned n=Exact;n<Messages;n++) {
        s=s*1103515245u+12345u;
        send();
        for (volatile unsigned i=0;i<(s>>16&511);i++) {}
        if (!(s>>16&63)) pause_ns((s>>20&0xfff)*8);
    }
    return NULL;
}
static int cycle(void)
{
    pthread_t t;
    unsigned got=0,looks=0,between=0;
    bell=(struct pong_bell){.rung=bell.rung};
    atomic_store(&wrote[0],0);atomic_store(&timeouts,0);
    pthread_create(&t,NULL,sender,NULL);
    while (got<Messages) {
        bool lost=false;
        const unsigned seen=pong_bell_seen(&bell),now=atomic_load_explicit(&wrote[0],memory_order_acquire);
        const bool found=now!=got;
        got=now;
        looks++;
        for (volatile unsigned i=0;i<(looks&255);i++) {}        // the work with it
        if (!found && atomic_load(&gap)==1) {
            atomic_store(&gap,2);
            while (atomic_load(&gap)!=3) {}
        }
        if (!found && __atomic_load_n(&bell.heard,__ATOMIC_ACQUIRE)!=bell.start) between++;
        // A tenth of the real time: the test machine may stop the sender between the message and the interrupt.
        const unsigned ms=pong_bell_nap(&bell,found,now_ms()/10,1,20,&lost);
        if (got<Messages) pong_bell_rest(&bell,seen,ms);
    }
    pthread_join(t,NULL);
    printf("cycle: %u messages, %u looks, %u interrupts between look and nap, late %u, trust %u\n",Messages,looks,between,bell.late,bell.trust);
    return bell.late || !pong_bell_trusted(&bell) || between<Exact;
}

// ---- The trust, step by step, without threads ----
#define CHECK(x) do {if (!(x)) {printf("line %d: %s\n",__LINE__,#x);return 1;}} while (0)
static struct pong_bell b;
static bool lost;
static uint64_t t;
enum When {No,Before,During};                                   // the interrupt, and the look
static unsigned look(enum When interrupt,bool found,unsigned ms)     // `ms` after the last one
{
    t+=ms;
    if (interrupt==Before) b.heard++;
    (void)pong_bell_seen(&b);
    if (interrupt==During) b.heard++;
    lost=false;
    return pong_bell_nap(&b,found,t,1,1000,&lost);
}
static int trust(void)
{
    b=(struct pong_bell){0};
    // Nothing is believed before eight announced finds, and until then the old rhythm stays.
    for (unsigned i=0;i<7;i++) CHECK(look(Before,true,10)==1);
    CHECK(look(Before,false,10)==1);                              // a doorbell for something else proves nothing
    CHECK(look(Before,true,10)==1000);
    CHECK(look(No,false,1000)==1000 && !b.late);             // quiet
    CHECK(look(Before,false,5)==1000);
    // The worker found it a moment before the interrupt came: no harm, only a short sleep.
    CHECK(look(No,true,50)==PongBellGraceMs && !lost);
    CHECK(look(Before,false,1)==1000 && !b.late && !lost);
    // Written and announced after the look, but before the nap: the next look finds it, and it was announced.
    for (unsigned i=0;i<100;i++) {
        CHECK(look(During,false,50)==1000);
        CHECK(look(No,true,0)==1000 && !b.late && !b.open);
    }
    // The same during a look that finds another one.
    for (unsigned i=0;i<100;i++) {
        CHECK(look(During,true,50)==1000);
        CHECK(look(No,true,0)==1000 && !b.late && !b.open);
        CHECK(look(No,false,0)==1000);
    }
    // Two finds in a row, one interrupt behind.
    CHECK(look(No,true,50)==PongBellGraceMs);
    CHECK(look(No,true,1)==PongBellGraceMs && !lost);
    CHECK(look(Before,true,1)==1000 && !b.late);
    // One that never came: the old rhythm again, and the caller hears of it once.
    CHECK(look(No,true,500)==PongBellGraceMs && !lost);
    CHECK(look(No,false,PongBellGraceMs)==1 && lost && b.late==1);
    CHECK(look(No,false,1)==1 && !lost && b.late==1);
    for (unsigned i=0;i<7;i++) CHECK(look(Before,true,10)==1);
    CHECK(look(Before,true,10)==1000);                            // earned again
    // An interrupt that never comes at all: always the old rhythm.
    b=(struct pong_bell){0};
    for (unsigned i=0;i<10000;i++) CHECK(look(No,i%3==0,1)==1);
    CHECK(!b.naps && b.late>=PongBellTooLate);
    // Sixteen lost ones, each after a time of trust, and it stays off, whatever comes.
    b=(struct pong_bell){0};
    for (unsigned k=0;k<PongBellTooLate;k++) {
        for (unsigned i=0;i<8;i++) look(Before,true,10);
        CHECK(pong_bell_trusted(&b));
        look(No,true,10);look(No,false,5);
        CHECK(b.late==k+1 && !pong_bell_trusted(&b));
    }
    for (unsigned i=0;i<3000;i++) CHECK(look(Before,true,10)==1);
    // One lost in 1500 is forgiven, one in 500 is not.
    for (unsigned every=500;every<=1500;every+=1000) {
        b=(struct pong_bell){0};
        for (unsigned k=0;k<100;k++) {
            for (unsigned i=0;i<every;i++) look(Before,true,10);
            look(No,true,10);look(No,false,5);
        }
        CHECK(every==500 ? b.late==PongBellTooLate || b.late>PongBellTooLate : b.late<=1);
    }
    // Nothing to do later than now: no sleep with trust, the old rhythm without.
    lost=false;b=(struct pong_bell){.trust=PongBellProof};
    CHECK(pong_bell_nap(&b,false,t,5,0,&lost)==0 && !b.naps);
    b.trust=0;
    CHECK(pong_bell_nap(&b,false,t,5,0,&lost)==5 && b.polls==1);
    printf("trust: all steps\n");
    return 0;
}
#ifdef NOTRUST
#define STEPS() ((void)trust,0)     // run.sh: only what the threads show
#else
#define STEPS trust
#endif
int main(void) {return STEPS() || single() || cycle() || race();}
