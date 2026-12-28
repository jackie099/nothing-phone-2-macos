// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <pthread.h>
#include <time.h>
#include "kernel.h"
struct waiter {pthread_cond_t go;event_t on;bool woken;struct timespec until;struct waiter *next;bool known;};
static pthread_mutex_t queue=PTHREAD_MUTEX_INITIALIZER;
static struct waiter *all;
static _Thread_local struct waiter self;
thread_t current_thread(void) {return &self;}
void thread_wakeup(event_t e)
{
    pthread_mutex_lock(&queue);
    for (struct waiter *w=all;w;w=w->next) if (w->on==e) {w->on=0;w->woken=true;pthread_cond_signal(&w->go);}
    pthread_mutex_unlock(&queue);
}
void clear_wait(thread_t w,int why)
{
    (void)why;
    pthread_mutex_lock(&queue);
    if (w->on) {w->on=0;w->woken=true;}
    pthread_mutex_unlock(&queue);
}
void assert_wait_timeout_with_leeway(event_t e,int i,int u,uint32_t n,uint32_t leeway,uint32_t scale)
{
    (void)i;(void)u;(void)leeway;
    pthread_mutex_lock(&queue);
    if (!self.known) {self.known=true;pthread_cond_init(&self.go,NULL);self.next=all;all=&self;}
    clock_gettime(CLOCK_REALTIME,&self.until);
    const uint64_t ns=(uint64_t)self.until.tv_nsec+(uint64_t)n*scale;
    self.until.tv_sec+=ns/1000000000;self.until.tv_nsec=ns%1000000000;
    self.on=e;self.woken=false;
    pthread_mutex_unlock(&queue);
}
void thread_block(int c)
{
    (void)c;
    pthread_mutex_lock(&queue);
    while (!self.woken) if (pthread_cond_timedwait(&self.go,&queue,&self.until)) {self.on=0;break;}
    pthread_mutex_unlock(&queue);
}
uint64_t mach_absolute_time(void) {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);}
void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns) {*ns=t;}
void delay(int us) {const uint64_t end=mach_absolute_time()+(uint64_t)us*1000;while (mach_absolute_time()<end) {}}
