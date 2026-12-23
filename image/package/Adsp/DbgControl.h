// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <pexpert/pexpert.h>
#include "DbgWire.h"
extern int pong_dbg_wait(DbgReply *);
// Require exactly one literal assignment. Numeric parsing also recognizes
// bare flags and suffixes, neither of which should arm device access.
static bool dbg_enabled(const char *p){
    bool enabled=false;
    while(p && *p){
        while(*p==' ' || *p=='\t')++p;
        const char *start=p;
        while(*p && *p!=' ' && *p!='\t')++p;
        size_t n=(size_t)(p-start);
        if(n>=8 && !memcmp(start,"pong-dbg",8) && (n==8 || start[8]=='=')){
            if(enabled || n!=10 || memcmp(start,"pong-dbg=1",10))return false;
            enabled=true;
        }
    }
    return enabled;
}
extern int pong_dbg_execute(char *,unsigned,bool,unsigned,DbgReply *);
static int dbg_refused(int rc){
    printf("pong-dbg: refused request errno=%d\n",rc);
    return rc;
}
static int dbg_sysctl SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    int enabled=dbg_enabled(PE_boot_args());
    int rc=dbg_gate(root(),enabled,req->oldptr && req->newptr &&
        req->oldlen>=sizeof(DbgReply) && !req->oldidx && !req->newidx,req->newlen);
    if(rc)return dbg_refused(rc);
    // One bounded wire buffer. Do not block the device owner on user copy.
    static unsigned busyDbg;
    static char input[DBG_BYTES+1];
    static DbgReply reply;
    if(__atomic_exchange_n(&busyDbg,1u,__ATOMIC_ACQUIRE))return dbg_refused(EBUSY);
    rc=SYSCTL_IN(req,input,req->newlen);
    if(!rc){
        if(!take())rc=EBUSY;
        else {
            memset(&reply,0,sizeof(reply));
            rc=pong_dbg_execute(input,(unsigned)req->newlen,current()==Live,pong_audio_value(),&reply);
            drop();
        }
        if(rc==EINPROGRESS)rc=pong_dbg_wait(&reply);
        if(!rc)rc=SYSCTL_OUT(req,&reply,sizeof(reply));
    }
    __atomic_store_n(&busyDbg,0u,__ATOMIC_RELEASE);
    return rc?dbg_refused(rc):0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_dbg,CTLTYPE_OPAQUE|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,dbg_sysctl,"S,DbgReply","Pong bounded device diagnostics");
