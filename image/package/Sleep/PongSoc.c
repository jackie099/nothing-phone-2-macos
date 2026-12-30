// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the whole chip does while the processor sleeps, as the power controller (AOP) keeps it. Reads only.
//   kern.pong_soc_sleep  how often and how long the clock (aosd), the logic rail (cxsd) and the memory (ddr) were off, Linux: qcom_stats.c; and who was
//                        against switching the rail off, second by second, Qualcomm: sys_pm_vx.c, qcom,sys-pm-violators
//   kern.pong_soc_watch  1 the power controller writes that list, 0 it stops
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include <kern/kalloc.h>
#include <mach/vm_prot.h>

extern int pong_gpu_ld32(uintptr_t,uint32_t *);   // not 0: the bus refused it, and the kernel goes on
extern vm_offset_t ml_io_map_with_prot(vm_offset_t,vm_size_t,vm_prot_t);
int slpi_qmp(const char *);
static LCK_GRP_DECLARE(soc_group,"pong soc");
static LCK_MTX_DECLARE(soc_lock,&soc_group);

enum {Counts=0xc3f0000, Against=0xc320000, Records=3, Record=0x20, FirstRecord=0x48, Table=0x400, Text=4096};
static const char *const owner[20]={"secure","hypervisor","processor","L3","secproc","audio","sensors","AOP","debug","GPU","display","compute","TME-sw","TME-hw","modem-sw",
    "modem-hw","wlan-rf","wlan-bb","ddr-aux","arc-cprf"};   // sm8475 ("cape")

static int soc_sleep SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    static uintptr_t counts,against;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,Text);
    char *text=kalloc_data(Text,Z_WAITOK|Z_ZERO);
    if (!text) return ENOMEM;
    int error=0,used;
    lck_mtx_lock(&soc_lock);
    if (!counts) counts=ml_io_map_with_prot(Counts,0x4000,VM_PROT_READ);
    if (!against) against=ml_io_map_with_prot(Against,0x4000,VM_PROT_READ);
    used=scnprintf(text,Text,"now=%llums",__builtin_arm_rsr64("CNTVCT_EL0")/19200);
    for (int i=0;i<Records && !error;i++) {
        uint32_t v[8];
        for (int j=0;j<8 && !error;j++) error=!counts || pong_gpu_ld32(counts+FirstRecord+(uintptr_t)(Record*i+4*j),&v[j]);
        if (!error) used+=scnprintf(text+used,(size_t)(Text-used),"\n%.4s times=%u off=%llums",(const char *)&v[0],v[1],(v[6]|(uint64_t)v[7]<<32)/19200);
    }
    uint32_t head[2]={0,0};
    if (!error) error=!against || pong_gpu_ld32(against,&head[0]) || pong_gpu_ld32(against+4,&head[1]);
    if (!error) {
        const unsigned lines=head[0]>>8&0xff,most=(Table-8)/24;
        used+=scnprintf(text+used,(size_t)(Text-used),"\nlist %08x %08x: mode %x, %u lines, one per %u ms",head[0],head[1],head[0]&0xff,lines,head[1]&0xffff);
        for (unsigned l=0;l<lines && l<most && !error;l++) {
            uint32_t v[6];
            for (int j=0;j<6 && !error;j++) error=pong_gpu_ld32(against+8+24*l+4*(uintptr_t)j,&v[j]);
            if (error || !v[0]) break;
            used+=scnprintf(text+used,(size_t)(Text-used),"\n%x:",v[0]);
            for (int o=0;o<20;o++) {
                const unsigned n=v[1+o/4]>>8*(o%4)&0xff;
                if (n) used+=scnprintf(text+used,(size_t)(Text-used)," %s=%u",owner[o],n);
            }
        }
    }
    lck_mtx_unlock(&soc_lock);
    if (error) used+=scnprintf(text+used,(size_t)(Text-used),"\nthe bus refused");
    error=SYSCTL_OUT(req,text,(size_t)used+1);
    kfree_data(text,Text);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_soc_sleep,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_MASKED,NULL,0,soc_sleep,"A","The whole chip's sleep, and who is against it (read only)");

static int soc_watch SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    static int on;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int want=on,error=sysctl_handle_int(oidp,&want,0,req);
    if (error || !req->newptr) return error;
    if (want>>1) return EINVAL;
    lck_mtx_lock(&soc_lock);
    // Qualcomm's own two messages, sys_pm_vx_send_msg().
    error=slpi_qmp(want ? "{class: lpm_mon, type: cxpc, dur: 1000, flush: 5, ts_adj: 1}" : "{class: lpm_mon, type: cxpc, dur: 1000, flush: 1, log_once: 1}");
    if (!error) on=want;
    lck_mtx_unlock(&soc_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_soc_watch,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,soc_watch,"I","1: the power controller lists who keeps the chip awake (kern.pong_soc_sleep)");
