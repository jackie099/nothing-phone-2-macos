// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
extern int pong_ufs_format(char *,size_t);
extern unsigned pong_ufs_depth(void);
extern int pong_ufs_select(unsigned);
static int sysctl_pong_ufs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[1536];
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof(line));
    int n=pong_ufs_format(line,sizeof(line));
    if (n<0 || (size_t)n>=sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req,line,(size_t)n+1);
}
static int sysctl_pong_ufs_depth SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int v=(int)pong_ufs_depth();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if (rc || !req->newptr) return rc;
    if (v!=0 && v!=1 && v!=8 && v!=32) return EINVAL;
    return pong_ufs_select((unsigned)v);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs,"A","Inherited UFS link and timing in nanoseconds");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_depth,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_depth,"I","0 legacy, 1 large reads, 8 or 32 read slots");
