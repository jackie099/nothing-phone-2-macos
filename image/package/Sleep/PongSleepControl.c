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
void pong_sleep_longest(uint32_t most);
int pong_sleep_deep(int set,uint32_t state), pong_sleep_osi(int set,int value), pong_sleep_dog(int set,int runs), pong_sleep_flash(int set,int how), pong_sleep_gpu(int set,int rests), pong_sleep_ring(uint32_t after);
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

static int sleep_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[1100];
    struct pong_sleep_status s;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    pong_sleep_get(&s);
    int n=scnprintf(text,sizeof text,"state %d, slept %u, woke %u, last by %s after %llu ms of %u s; cores: phase %u waits %u spurious %u last %u masked %u ticks %u unarmed %u "
        "not off %u; key: channel %u pdc %x interrupts %u of others %u looks %u blind %u, woke us %u, until then %u s at most\n",s.state,s.sleeps,s.wakes,pong_sleep_woke_by(s.reason,s.source),s.ms,s.alarm,s.phase,s.entries,
        s.spurious,s.intid,s.masked,s.ticks,s.unarmed,s.failures,s.channel,s.pdc,s.interrupts,s.foreign,s.looks,s.blind,s.keyed,s.longest);
    n+=scnprintf(text+n,sizeof text-(size_t)n,"deep: state %x tries %u powered down %u came straight back %u errors %u last answer %x ordinary instead %u+%u source %u gic %x restored %u; "
        "psci %x suspend %x set mode %x; mode %d answer %d calls %d; clock chip %d rings %u; watchdog %s, started again %d; GPU %s, answer %d; votes %d, at work %x; flash %d parked %d back %d\n",s.deep[0],s.deep[1],s.deep[2],s.deep[3],s.deep[4],s.deep[5],
        s.deep[6],s.refused,s.deep[7],s.gic[0],s.gic[1],s.psci[0],s.psci[1],s.psci[2],s.osi[0],s.osi[1],s.osi[2],s.canRing,s.rings,s.dogRests?"rests":"runs",s.dogBack,s.gpuRests?"rests":"runs",s.gpuAnswer,s.votes,s.busy,s.flash,s.parked,s.unparked);
    return SYSCTL_OUT(req,text,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_MASKED,NULL,0,sleep_status,"A","System sleep: what happened so far (read only)");

static int sleep_deep SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    const int now=pong_sleep_deep(0,0);
    if (now==-1) return ENXIO;
    unsigned want=(unsigned)now;
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want && !pong_sleep_deep_state(want)) return EINVAL;
    lck_mtx_lock(&sleep_lock);
    error=pong_sleep_deep(1,want) ? ENXIO : 0;
    lck_mtx_unlock(&sleep_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_deep,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_deep,"IU",
    "The PSCI power state the last core sleeps in: 0 an ordinary wait, 0x40000004 the core off, 0x41000044 the cluster, 0x4100c344 the system cache too");
static int sleep_osi SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=pong_sleep_osi(0,0);
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    (void)pong_sleep_osi(1,want);   // refused while the other cores run; ArmCpu asks again when they are off
    return want>>1 ? EINVAL : 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_osi,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_osi,"I","1: the last core decides for the cluster (PSCI OSI mode), as Linux does it");
static int sleep_dog SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=pong_sleep_dog(0,0);
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want>>1) return EINVAL;
    (void)pong_sleep_dog(1,want);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_dog,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_dog,"I","1: the watchdog runs during a deep sleep, which then lasts 25 s at most; 0: it rests");
static int sleep_flash SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=pong_sleep_flash(0,0);
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want<0 || want>2) return EINVAL;
    lck_mtx_lock(&sleep_lock);
    error=pong_sleep_flash(1,want)<0 ? ENXIO : 0;
    lck_mtx_unlock(&sleep_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_ufs,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_flash,"I",
    "The flash in a deep sleep: 0 left alone 1 its link sleeps 2 its controller's clocks stop too. Without 2 the rails stay on, whatever kern.pong_sleep_votes says");
static int sleep_gpu SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=pong_sleep_gpu(0,0);
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want>>1) return EINVAL;
    (void)pong_sleep_gpu(1,want);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_gpu,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_gpu,"I","1: a system sleep turns the GPU off too (kern.pong_gpu_park); 0: it only idles");
static int sleep_ring SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=0;
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want<0 || want>3600) return EINVAL;
    lck_mtx_lock(&sleep_lock);
    error=pong_sleep_ring((unsigned)want) ? EIO : 0;
    lck_mtx_unlock(&sleep_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_ring,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_ring,"I","For tests: the power chip's clock rings after so many seconds, 0 never");

static int sleep_longest SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    struct pong_sleep_status s;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    pong_sleep_get(&s);
    int want=(int)s.longest;
    const int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want<0 || want>86400) return EINVAL;
    pong_sleep_longest((uint32_t)want);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_longest,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,sleep_longest,"I",
    "As long as the power key has not ended a sleep of this start: after so many seconds the phone wakes by itself (macOS, not the screen), 0 not. It can never get stuck then");
