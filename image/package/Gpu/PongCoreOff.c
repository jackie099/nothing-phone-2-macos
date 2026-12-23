// SPDX-License-Identifier: BSD-2-Clause-Patent
// Switch and counters for powering off idle cores (notes/idlepower). The work is done in ArmCpu.cpp (psciIdleEnter) and osfmk/arm64/cpu.c.
#include <sys/types.h>
#include <sys/param.h>
#include <sys/kauth.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <kern/kalloc.h>
#include <libkern/libkern.h>

extern int armcpu_psci_idle_control(int set,int value);
extern unsigned armcpu_stats_row(unsigned index,char *row,unsigned size);

/* What may slow down while nothing happens: 1 the display clock (PongVsync.inc), 2 the power and volume keys (PowerKey.h). */
int pong_rest=3;
SYSCTL_INT(_kern, OID_AUTO, pong_rest, CTLFLAG_RW | CTLFLAG_LOCKED, &pong_rest, 0, "While nothing happens, look less often: 1 display clock, 2 keys");

static int sysctl_pong_core_off SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int mode=armcpu_psci_idle_control(0,0),rc=sysctl_handle_int(oidp,&mode,0,req);
    if(rc || !req->newptr)return rc;
    return armcpu_psci_idle_control(1,mode)<0 ? EINVAL : 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_core_off, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_core_off, "I", "Power off idle cores: 0 never, 1 while the screen is off, 2 also while it is on, 3 only core 2 while it is off; -1 not in this start");

static int sysctl_pong_core_off_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=8192 };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    size_t used=0;
    for(unsigned i=0;i<24 && used+2<size;i++) {
        const unsigned n=armcpu_stats_row(i,text+used,(unsigned)(size-used-1));
        if(!n)break;
        used+=strnlen(text+used,size-used-1);
        text[used++]='\n';
    }
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_core_off_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_core_off_stats, "A", "Idle cores: how often powered off, and what woke them");
