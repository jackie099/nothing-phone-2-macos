// SPDX-License-Identifier: BSD-2-Clause-Patent
// The switches of system sleep (PongSleep.cpp).
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include "PongSleep.h"

int pong_sleep_start(void);
void pong_sleep_get(struct pong_sleep_status *);
unsigned armcpu_sleep_alarm(int set, unsigned seconds);   // Smp/ArmCpu.patch
static LCK_GRP_DECLARE(sleep_group,"pong sleep");
static LCK_MTX_DECLARE(sleep_lock,&sleep_group);

static int sleep_ready SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    struct pong_sleep_status s;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    pong_sleep_get(&s);
    int want=s.state;
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want!=1) return EINVAL;
    lck_mtx_lock(&sleep_lock);
    error=pong_sleep_start() ? ENXIO : 0;
    lck_mtx_unlock(&sleep_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_ready,"I",
    "System sleep: 1 the power key can wake the phone (write 1 to set it up), 0 not yet, negative: the step that failed");

static int sleep_alarm SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int seconds=(int)armcpu_sleep_alarm(0,0);
    int error=sysctl_handle_int(oidp,&seconds,0,req);
    if (error || !req->newptr) return error;
    if (seconds<0 || seconds>86400) return EINVAL;
    armcpu_sleep_alarm(1,(unsigned)seconds);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_alarm,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_alarm,"I",
    "System sleep: wake up after this many seconds, 0 never (for tests)");

static int sleep_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[400];
    struct pong_sleep_status s;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    pong_sleep_get(&s);
    const int n=scnprintf(text,sizeof text,"state %d, slept %u, woke %u, last by %s after %llu ms; cores: phase %u waits %u spurious %u last %u masked %u ticks %u unarmed %u "
        "not off %u; key: channel %u pdc %x interrupts %u of others %u\n",s.state,s.sleeps,s.wakes,pong_sleep_woke_by(s.reason,s.source),s.ms,s.phase,s.entries,
        s.spurious,s.intid,s.masked,s.ticks,s.unarmed,s.failures,s.channel,s.pdc,s.interrupts,s.foreign);
    return SYSCTL_OUT(req,text,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_MASKED,NULL,0,sleep_status,"A","System sleep: what happened so far (read only)");
