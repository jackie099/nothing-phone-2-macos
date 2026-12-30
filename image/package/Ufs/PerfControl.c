// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
extern int pong_ufs_format(char *,size_t);
extern unsigned pong_ufs_depth(void);
extern int pong_ufs_select(unsigned);
extern unsigned pong_ufs_write(void);
extern int pong_ufs_write_select(unsigned);
extern unsigned pong_ufs_spin(void);
extern int pong_ufs_spin_select(unsigned);
extern int pong_ufs_wb_format(char *,size_t);
extern int pong_ufs_wb(void);
extern int pong_ufs_wb_set(int);
extern int pong_ufs_rest(void);
extern int pong_ufs_rest_set(int);
extern int pong_ufs_rest_format(char *,size_t);
static int sysctl_pong_ufs SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[2048];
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
static int sysctl_pong_ufs_write SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int v=(int)pong_ufs_write();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if (rc || !req->newptr) return rc;
    return pong_ufs_write_select((unsigned)v);
}
static int sysctl_pong_ufs_spin SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int v=(int)pong_ufs_spin();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if (rc || !req->newptr) return rc;
    return pong_ufs_spin_select((unsigned)v);
}
static int sysctl_pong_ufs_wb SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[2048];
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof(line));
    int n=pong_ufs_wb_format(line,sizeof(line));
    if (n<0 || (size_t)n>=sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req,line,(size_t)n+1);
}
static int sysctl_pong_ufs_wb_on SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int v=pong_ufs_wb();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if (rc || !req->newptr) return rc;
    return pong_ufs_wb_set(v);
}
static int sysctl_pong_ufs_rest SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int v=pong_ufs_rest();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if (rc || !req->newptr) return rc;
    return pong_ufs_rest_set(v);
}
static int sysctl_pong_ufs_rest_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[256];
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof(line));
    int n=pong_ufs_rest_format(line,sizeof(line));
    if (n<0 || (size_t)n>=sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req,line,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs,"A","Inherited UFS link and timing in nanoseconds");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_depth,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_depth,"I","0 one command after the other, 1, 8 or 32 commands at once");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_write,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_write,"I","0 one sector per write command, 1 to 8 large writes with that many commands at once");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_spin,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_spin,"I","Microseconds a flash request asks for its end before it sleeps until the interrupt");
// Masked: it sends queries to the chip, so `sysctl -a` must not read it by the way.
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_wb,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_MASKED,
            NULL,0,sysctl_pong_ufs_wb,"A","WriteBooster of the UFS chip, asked now");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_wb_on,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_wb_on,"I","WriteBooster: 1 on, 0 off, reads -1 while the flags are as the boot firmware left them");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_rest,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_rest,"I","Milliseconds without a request until the link to the flash sleeps, 0 never, reads -1 before the first switch");
SYSCTL_PROC(_kern,OID_AUTO,pong_ufs_rest_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
            NULL,0,sysctl_pong_ufs_rest_stats,"A","Sleeps of the link to the flash, counted by its controller");
