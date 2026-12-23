// SPDX-License-Identifier: BSD-2-Clause-Patent
// The GPU's clock governor looks at the load every 8 ms and the panel worker at its wishes every 16 ms, also when the phone does
// nothing. Both know what they are waiting for: work for the GPU, a finger, a new brightness, a key. So with nothing under way they
// sleep on, up to 100 ms, and whoever brings something wakes them.
//
//   kern.pong_quiet         1 sleep on (default), 0 look as often as before. Root, at any time. Boot argument pong-quiet-work=0.
//   kern.pong_quiet_status  for each worker: rings, naps, and how many of the naps a ring has ended or prevented
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
#include <pexpert/pexpert.h>
#include "PongQuiet.h"

static const char *const names[PongQuietWorkers]={"gpu","panel"};
static struct quiet {
    unsigned rung,sleeps;               // rings so far; the worker sleeps, or is about to
    unsigned naps,ended;                // written by the worker alone
} workers[PongQuietWorkers];
static unsigned allowed=1,asked;

static bool on(void)
{
    unsigned value;
    if (!__atomic_load_n(&asked,__ATOMIC_ACQUIRE)) {
        if (PE_parse_boot_argn("pong-quiet-work",&value,sizeof value) && !value) __atomic_store_n(&allowed,0u,__ATOMIC_RELEASE);
        __atomic_store_n(&asked,1u,__ATOMIC_RELEASE);
    }
    return __atomic_load_n(&allowed,__ATOMIC_ACQUIRE);
}
unsigned pong_quiet_seen(unsigned who) {return __atomic_load_n(&workers[who].rung,__ATOMIC_SEQ_CST);}
// The ringer counts and then looks whether somebody sleeps. The worker says that it sleeps and then looks at the count. With a full
// barrier in between on both sides at least one of them sees the other.
void pong_quiet_ring(unsigned who)
{
    struct quiet *w=&workers[who];
    __atomic_fetch_add(&w->rung,1u,__ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(&w->sleeps,__ATOMIC_SEQ_CST)) thread_wakeup((event_t)&w->rung);
}
void pong_quiet_nap(unsigned who,unsigned seen,unsigned ms)
{
    struct quiet *w=&workers[who];
    if (!on()) return;
    w->naps++;
    // On the queue first: a ringer that sees `sleeps` has to find the worker there.
    assert_wait_timeout_with_leeway((event_t)&w->rung,THREAD_UNINT,TIMEOUT_URGENCY_SYS_NORMAL,ms,ms/8,NSEC_PER_MSEC);
    __atomic_store_n(&w->sleeps,1u,__ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (pong_quiet_seen(who)!=seen) clear_wait(current_thread(),THREAD_AWAKENED);
    thread_block(THREAD_CONTINUE_NULL);
    __atomic_store_n(&w->sleeps,0u,__ATOMIC_RELEASE);
    if (pong_quiet_seen(who)!=seen) w->ended++;
}

static int quiet_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=on();
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>1) return EINVAL;
    __atomic_store_n(&allowed,(unsigned)value,__ATOMIC_RELEASE);
    for (unsigned who=0;who<PongQuietWorkers;who++) pong_quiet_ring(who);
    return 0;
}
static int quiet_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[192];
    snprintf(text,sizeof text,"allowed=%u",on());
    for (unsigned who=0;who<PongQuietWorkers;who++) {
        const size_t at=strlen(text);
        snprintf(text+at,sizeof text-at," | %s rings=%u naps=%u ended=%u",names[who],pong_quiet_seen(who),workers[who].naps,workers[who].ended);
    }
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_quiet,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,quiet_control,"I",
    "Pong GPU clock and panel workers: 1 sleep on while nothing is under way 0 poll");
SYSCTL_PROC(_kern,OID_AUTO,pong_quiet_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,quiet_status,"A","Pong quiet workers");
