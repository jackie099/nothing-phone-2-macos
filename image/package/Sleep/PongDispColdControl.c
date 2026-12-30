// SPDX-License-Identifier: BSD-2-Clause-Patent
// The switches of PongDispCold.cpp. kern.pong_dispcold, only with a dark screen but for the last one:
//   1 the registers are read, 2 and everything is switched off and built again at once, 3 it stays off, 0 it is built again,
//   b7 only the registers of block 7 are read, also with the screen on (b0 to the last one, which the answer names)
// Reading it shows what happened last. kern.pong_sleep_display: 1 every system sleep does 3 and every wake 0.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include "PongDispCold.h"

int pong_sleep_display(int set,int on);   // PongSleep.cpp
static LCK_GRP_DECLARE(cold_group,"pong display");
static LCK_MTX_DECLARE(cold_lock,&cold_group);

static int cold SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    static char block[240];
    char text[1100],order[8]={0};
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int n=pong_dispcold_line(text,sizeof text);
    lck_mtx_lock(&cold_lock);
    if (block[0]) n+=scnprintf(text+n,sizeof text-(size_t)n,"; %s",block);
    lck_mtx_unlock(&cold_lock);
    int error=SYSCTL_OUT(req,text,(size_t)n+1);
    if (error || !req->newptr) return error;
    if (!req->newlen || req->newlen>=sizeof order) return EINVAL;
    if ((error=SYSCTL_IN(req,order,req->newlen))) return error;
    unsigned which=0;
    if (order[0]=='b' && order[1]) {
        for (const char *c=order+1;*c;c++) {
            if (*c<'0' || *c>'9') return EINVAL;
            which=which*10+(unsigned)(*c-'0');
        }
    } else if (order[0]<'0' || order[0]>'3' || order[1]) return EINVAL;
    int rc;
    lck_mtx_lock(&cold_lock);
    switch (order[0]) {
    case 'b': rc=pong_dispcold_block(which,block,sizeof block); break;
    case '0': rc=pong_dispcold_restore(); break;
    case '1': rc=pong_dispcold_store(); break;
    default: rc=pong_dispcold_save();
        if (!rc && order[0]=='2') rc=pong_dispcold_restore();
    }
    lck_mtx_unlock(&cold_lock);
    return rc>=0 ? 0 : rc==-1 && order[0]=='b' ? ERANGE : rc==-2 ? EBUSY : EIO;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_dispcold,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_MASKED,NULL,0,cold,"A",
    "The display side with a dark screen: 1 store, 2 store, off and on again, 3 store and off, 0 on again, bN read block N");

static int with_sleep SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=pong_sleep_display(0,0);
    int error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want>>1) return EINVAL;
    (void)pong_sleep_display(1,want);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_sleep_display,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,with_sleep,"I","1: a system sleep switches the display side off");
