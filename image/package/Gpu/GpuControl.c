/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
extern unsigned pong_gpu_state(void);
extern int pong_gpu_request(unsigned);
static int
sysctl_pong_gpu SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_gpu_state();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    // XNU repeats a sysctl that answers EAGAIN, for ever and deaf to signals
    error = pong_gpu_request((unsigned)value);
    return error==EAGAIN ? EBUSY : error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu, "I", "Pong A730 1 preflight 2 cold CP test 3 offscreen hold 0 cancel");

extern volatile uint32_t pong_nmetal_stats[8], pong_gpu_metal[4];
extern volatile uint64_t native_adreno_import_clean;
static int
sysctl_pong_nmetal SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    volatile uint32_t *s=pong_nmetal_stats;
    char msg[256];
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof(msg));
    int n=snprintf(msg,sizeof msg,
        "v2=%u stage=%u ws_pid=%u ok=%u flex=%u sent=%u retired=%u rc=0x%x errors=%u impclean=%llu boot=%u",
        s[0],pong_gpu_metal[0],s[1],s[2],s[3],s[4],s[5],s[6],s[7],
        (unsigned long long)native_adreno_import_clean,pong_gpu_metal[3]);
    if (n<0 || (size_t)n>=sizeof msg) return EOVERFLOW;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_nmetal, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_nmetal, "A", "Pong Metal selection and WindowServer submissions");

extern volatile uint32_t pong_gpu_guest;
static int
sysctl_pong_gpu_guest SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_gpu_guest;
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 1024) return EINVAL;
    pong_gpu_guest = (uint32_t)value;
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_guest, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_guest, "I", "GPU clients beside WindowServer: 0 none, 1 one root pong-gpu-oracle, N up to N apps");

/* kern.pong_gpu_ttbr: who switches between the apps' page tables. Write 2 (the GPU, in its ring) or 1 (the CPU, with the GPU empty). */
extern int native_adreno_table_mode(unsigned,unsigned *,unsigned);
static int
sysctl_pong_gpu_ttbr SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    unsigned v[20]={0};
    char text[8]={0},msg[384];
    if (req->newptr) {
        if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
        if (req->newlen==0 || req->newlen>=sizeof text) return EINVAL;
        const int error=SYSCTL_IN(req,text,req->newlen);
        if (error) return error;
        if ((text[0]!='1' && text[0]!='2') || (text[1] && text[1]!='\n')) return EINVAL;
        if (native_adreno_table_mode((unsigned)(text[0]-'0'),v,20)) return EIO;
        return 0;
    }
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof msg);
    if (native_adreno_table_mode(0,v,20)) return ENXIO;
    const int n=snprintf(msg,sizeof msg,"%u by=%s switches gpu=%u cpu=%u vms=%u peak=%u made=%u freed=%u err=%x step=%x aperture=%x/%x check=%x steps=%x/%x/%x/%x/%x tcr=%x ttbr1=%08x%08x",
        v[0],v[0]==2?"gpu":"cpu",v[1],v[2],v[5],v[6],v[3],v[4],v[7],v[8],v[9],v[10],v[11],v[12],v[13],v[14],v[15],v[16],v[17],v[18],v[19]);
    if (n<0 || (size_t)n>=sizeof msg) return EIO;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_ttbr, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_ttbr, "A", "Who switches the GPU's page tables: 2 the GPU, 1 the CPU");

extern int pong_hang_read(const void **,size_t *);
extern void pong_hang_done(void);
extern volatile uint32_t native_adreno_recovery[8];
static int
sysctl_pong_gpu_hang SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    const void *data=NULL;
    size_t size=0;
    int rc=pong_hang_read(&data,&size);
    if (rc) return rc;
    if (size) rc=SYSCTL_OUT(req,req->oldptr?data:NULL,size);
    pong_hang_done();
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_hang, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_hang, "S,pong_gpu_hang", "Pong GPU latest stall ring and command buffers");
static int
sysctl_pong_gpu_recovery SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    volatile uint32_t *s=native_adreno_recovery;
    char msg[208];
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof msg);
    int n=snprintf(msg,sizeof msg,
        "hangs=%u resets=%u failed=%u fence=%u rc=0x%x replayed=%u guilty=%u kernel=%u",
        s[0],s[1],s[2],s[3],s[4],s[5],s[6],s[7]);
    if (n<0 || (size_t)n>=sizeof msg) return EOVERFLOW;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_recovery, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_recovery, "A", "Pong GPU hang and restart counters");

/* kern.pong_gpu_park: the GPU without power (PongGpuPark.inc). 1 off, 0 on again, N > 1 off for N seconds. While it is off, who draws waits,
 * WindowServer too: for a try with the screen on, seconds are the way, and few of them. */
extern int pong_gpu_park(int,uint32_t),pong_gpu_park_for(uint32_t,uint32_t),pong_gpu_park_text(char *,size_t);
static int
sysctl_pong_gpu_park SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char text[8]={0},msg[500];
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) {
        if (req->newlen==0 || req->newlen>=sizeof text) return EINVAL;
        const int error=SYSCTL_IN(req,text,req->newlen);
        if (error) return error;
        unsigned want=0;
        for (const char *c=text;*c && *c!='\n';++c) {
            if (*c<'0' || *c>'9') return EINVAL;
            want=want*10+(unsigned)(*c-'0');
        }
        if (want>600 || text[0]<'0') return EINVAL;
        const int rc=want>1 ? pong_gpu_park_for(500,want*1000) : pong_gpu_park((int)want,want ? 500 : 3000);
        return rc>0 ? ENXIO : rc ? EBUSY : 0;
    }
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof msg);
    const int n=pong_gpu_park_text(msg,sizeof msg);
    if (n<0 || (size_t)n>=sizeof msg) return EOVERFLOW;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_park, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_park, "A", "Turns the GPU off: 1 off, 0 on again, N off for N seconds; reading says how it went");

#include "PongGpuFreq.h"
static int
sysctl_pong_gpu_freq SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    char msg[640];
    if (req->newptr) return EPERM;
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof msg);
    PongFreqStatus r;
    pong_gpu_freq_snapshot(&r);
    const PongPowerLevel *p=r.level?&PongAdrenoPowerLevels[13-r.level]:NULL;
    int n=snprintf(msg,sizeof msg,
        "current=%u min=%u max=%u level=%u transitions=%u up=%u down=%u "
        "ddr=%u kBps=%u active=%u pin=%d busy_pct=%u measured_mhz=%u "
        "samples=%u peak=%u throttles=%u reason=0x%x hold_ms=%u "
        "error=%u transport=%u skipped=%u rollback=%u faults=%u "
        "sampleErrors=%u lastSampleCheck=%s lastSampleValue=0x%llx",
        p?p->hz/1000000:0,r.active?220u:(p?285u:0u),r.active?900u:(p?285u:0u),
        r.level,r.transitions,r.up,r.down,p?p->bus:0,
        p?PongAdrenoDdrBandwidth[p->bus]:0,r.active,r.pin,r.busy,r.measured,
        r.samples,r.peak,r.throttles,r.reason,r.hold_ms,
        r.error,r.transport,r.skipped,r.rollback,pong_gpu_fault_count(),
        r.sampleErrors,r.lastSampleCheck?r.lastSampleCheck:"none",(unsigned long long)r.lastSampleValue);
    if(n<0 || (size_t)n>=sizeof msg)return EOVERFLOW;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_freq, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_freq, "A", "Pong GMU acknowledged MHz, HFI level and governor statistics");

static int
sysctl_pong_gpu_pin SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    PongFreqStatus r;
    pong_gpu_freq_snapshot(&r);
    int value=r.pin;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if(error || !req->newptr)return error;
    return pong_gpu_pin(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_pin, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_pin, "I", "Pong HFI level 1..13, -1 automatic, throttle overrides pin");

/* kern.pong_gpu_preempt: which jobs run on the second ring, where the desktop's go first. 0 none, 1 those of low priority (UniXNU's
 * rule), 2 every app's, 3 those of apps whose jobs take long and draw nothing for others. +4: the CP leaves a job only at its end. */
extern int native_adreno_preempt_mode(int);
extern bool native_adreno_preempt_stats(uint32_t *);
extern uint32_t pong_gx_waits(void);
extern volatile uint32_t native_adreno_switch_log[16][34], native_adreno_switch_count;
static int
sysctl_pong_gpu_preempt SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=native_adreno_preempt_mode(-1);
    if(value<0)return ENXIO;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if(error || !req->newptr)return error;
    if(value<0 || value>7)return EINVAL;
    value=native_adreno_preempt_mode(value);
    return value>=0?0:value==-2?EBUSY:ENXIO;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_preempt, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_preempt, "I", "Jobs that let the desktop go first: 0 none, 1 low priority, 2 all apps, 3 long ones that draw nothing for others; +4 only between jobs");
static int
sysctl_pong_gpu_preempt_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    uint32_t v[26]={0};
    char msg[1400];
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,sizeof msg);
    if(!native_adreno_preempt_stats(v))return EBUSY;
    int n=snprintf(msg,sizeof msg,"switches=%u done=%u refused=%u failed=%u last=%uus ring=%u flight=%u cntl=%x dead=%u rescues=%u clock waits=%u | "
        "record 0: rptr=%x wptr=%x errno=%x info=%x, 1: rptr=%x wptr=%x errno=%x info=%x",
        v[0],v[1],v[2],v[3],v[6],v[7],v[8],v[9],v[16],v[17],pong_gx_waits(),v[18],v[19],v[20],v[21],v[22],v[23],v[24],v[25]);
    /* The last sixteen: from>to, microseconds since the one before was done, and what it took. */
    const uint32_t last=native_adreno_switch_count;
    uint64_t before=0;
    for(uint32_t i=last>16?last-16:0;i!=last && n>0 && (size_t)n<sizeof msg;++i) {
        const volatile uint32_t *row=native_adreno_switch_log[i&15];
        const uint64_t from=row[1]|(uint64_t)row[2]<<32,to=row[3]|(uint64_t)row[4]<<32;
        n+=snprintf(msg+n,sizeof msg-(size_t)n,"\n%u>%u after %llu took %lld%s",row[5]&0xff,row[5]>>8&0xff,before?from-before:0ull,
            to?(long long)(to-from):-1ll,(row[5]>>16)==1?"":" failed");
        before=to;
    }
    if(n<0 || (size_t)n>=sizeof msg)return EIO;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_preempt_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_preempt_stats, "A", "The GPU's switches between its two rings");

extern int pong_gpu_ifpc(void);
extern int pong_gpu_ifpc_set(int);
extern int pong_gpu_ifpc_text(char *,size_t);
static int
sysctl_pong_gpu_ifpc SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=pong_gpu_ifpc();
    int error=sysctl_handle_int(oidp,&value,0,req);
    if(error || !req->newptr)return error;
    return pong_gpu_ifpc_set(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_ifpc, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_ifpc, "I", "1: the GMU may turn the GPU's core off between jobs, 0: it stays on");
static int
sysctl_pong_gpu_ifpc_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    char msg[900];
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,sizeof msg);
    const int n=pong_gpu_ifpc_text(msg,sizeof msg);
    if(n<0)return ENXIO;
    if((size_t)n>=sizeof msg)return EOVERFLOW;
    return SYSCTL_OUT(req,msg,(size_t)n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_ifpc_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_ifpc_stats, "A", "How the GPU's core slept. Reading does not wake it");

extern unsigned pong_gpu_rule;
static int
sysctl_pong_gpu_rule SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value=(int)pong_gpu_rule;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if(error || !req->newptr)return error;
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(value<0 || (value && value<10) || value>84)return EINVAL;
    __atomic_store_n(&pong_gpu_rule,(unsigned)value,__ATOMIC_RELAXED);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_rule, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_rule, "I", "Clock follows the load every 8 ms and keeps the GPU at most this full, 10..84 percent; 0 = every 32 ms in steps");

/* Report resolved wire values from the immutable cold table. No MMIO. */
static int
sysctl_pong_gpu_table SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if(req->newptr)return EPERM;
    const PongPowerTables *t=pong_gpu_power_table();
    if(!t)return ENXIO;
    if(t->performance[0]>14)return EIO;
    char msg[1536];
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,sizeof msg);
    size_t used=0;
#define PONG_ROW(...) do { \
    int n=snprintf(msg+used,sizeof(msg)-used,__VA_ARGS__); \
    if(n<0 || (size_t)n>=sizeof(msg)-used)return EOVERFLOW; \
    used+=(size_t)n; \
} while(0)
    PONG_ROW("HFI:MHz:GX_MX:CX:DDR");
    for(unsigned i=1;i<t->performance[0];i++)
        PONG_ROW(" %u:%u:%x:%u:%u",i,t->performance[4+3*i]/1000,t->performance[2+3*i],
            t->performance[3+3*i],PongAdrenoPowerLevels[13-i].bus);
    PONG_ROW(" GMU_MHz:CX_MX 200:%x 500:%x CN0=%x/%x wait=%x DDR:SH0:MC0:ACV",
        t->performance[52],t->performance[54],t->bandwidth[11],t->bandwidth[17],t->bandwidth[4]);
    for(unsigned i=0;i<12;i++)
        PONG_ROW(" %u:%x:%x:%x",i,t->bandwidth[31+8*i],t->bandwidth[32+8*i],t->bandwidth[33+8*i]);
#undef PONG_ROW
    return SYSCTL_OUT(req,msg,used+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_gpu_table, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_gpu_table, "A", "Pong stock ARC and BCM votes");
