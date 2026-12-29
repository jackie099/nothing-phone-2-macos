/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * What the CPU clocks do while the cores rest (kern.pong_clock_idle). The control processor of the CPUs ("rimps") lowers the clocks of all
 * three groups as soon as every core has waited for 54 us, and needs 100 to 200 us to bring them back: a core that wakes up works at a quarter
 * of its speed until then. Qualcomm calls it C1 DCVS. It is on after a reset; Android can switch it, with messages (SCMI, protocol 0x87).
 * This sends the same messages, and asks for StartDelay when the kernel starts: a wait for the flash or for another thread is shorter, and so
 * is the gap between two frames. An idle desktop needs the same power with 54 us, 2 ms and 20 ms (1.55 W).
 * The channel is a shared memory and a doorbell. The answer is polled, as the standard allows, so nothing here goes near the block of the
 * answer's interrupt, 0x17d90000, which also holds the clock of the L3 cache: reading that one resets the phone. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/startup.h>
#include <mach/vm_prot.h>
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern void IODelay(unsigned microseconds);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         // Nonzero: the bus refused it, and the kernel goes on
extern int pong_gpu_st32(uintptr_t,uint32_t);

enum { ChannelPage=0x17d08000,Channel=0x1400,ChannelSize=0x400,    // Shared memory, 0x17d09400
    BellPage=0x17400000,Bell=0xc,BellValue=1<<28,Page=0x4000,
    Status=0x04,Flags=0x10,Length=0x14,Header=0x18,Payload=0x1c,Free=1,Failed=2,MostWords=32,
    StartDelay=20000 };                                // us
enum { Base=0x10,Clocks=0x87,Version=0,Vendor=3 };                 // Protocols; messages that every protocol or Base has
enum { SetOn=11,GetOn,SetTrace,GetTrace,SetWork,GetWork,SetSpeed,GetSpeed,SetDelay,GetDelay };     // Messages of Clocks
static LCK_GRP_DECLARE(rest_group,"pong clock idle");
static LCK_MTX_DECLARE(rest_lock,&rest_group);
static struct {
    vm_offset_t channel,bell;
    uint32_t token,sent;
    const char *error;                                  // For good: nothing is sent any more
} rest;

uint32_t pong_clock_idle_sent(void) {return __atomic_load_n(&rest.sent,__ATOMIC_RELAXED);}

static bool ld(uint32_t at,uint32_t *v) {
    if(at>=ChannelSize || pong_gpu_ld32(rest.channel+Channel+at,v))rest.error="the bus refused a load";
    return !rest.error;
}
static bool st(uint32_t at,uint32_t v) {
    if(at>=ChannelSize || pong_gpu_st32(rest.channel+Channel+at,v))rest.error="the bus refused a store";
    return !rest.error;
}
// One message and its answer. Returns the number of words after the status, or -1: refused (*status), or see rest.error.
static int ask(uint32_t protocol,uint32_t message,const uint32_t *in,unsigned words,uint32_t *out,unsigned most,int32_t *status) {
    uint32_t v=0,length=0;
    *status=0;
    if(rest.error)return -1;
    if(!rest.channel && !(rest.channel=ml_io_map(ChannelPage,Page))) {rest.error="map";return -1;}
    if(!rest.bell && !(rest.bell=ml_io_map(BellPage,Page))) {rest.error="map";return -1;}
    if(!ld(Status,&v))return -1;
    if(!(v&Free)) {rest.error="the channel is not free";return -1;}
    const uint32_t header=message|protocol<<10|(++rest.token&0x3ff)<<18;
    if(!st(Status,0) || !st(Flags,0) || !st(Length,4+4*words) || !st(Header,header))return -1;
    for(unsigned i=0;i<words;i++)if(!st(Payload+4*i,in[i]))return -1;
    __asm__ volatile("dsb sy" ::: "memory");
    if(pong_gpu_st32(rest.bell+Bell,BellValue)) {rest.error="the bus refused the doorbell";return -1;}
    rest.sent++;
    for(unsigned i=0;;i++) {                            // Up to 20 ms; without an answer the channel stays the other side's
        if(!ld(Status,&v))return -1;
        if(v&(Free|Failed))break;
        if(i==400) {rest.error="no answer";return -1;}
        IODelay(50);
    }
    if(v&Failed) {rest.error="the channel failed";return -1;}
    if(!ld(Header,&v))return -1;
    if((v>>18&0x3ff)!=(header>>18&0x3ff)) {rest.error="the answer to something else";return -1;}
    if(!ld(Length,&length) || !ld(Payload,(uint32_t *)status))return -1;
    if(*status || length<8)return -1;
    const unsigned got=(length-8)/4<most?(length-8)/4:most;
    for(unsigned i=0;i<got;i++)if(!ld(Payload+4+4*i,&out[i]))return -1;
    return (int)got;
}
static int get(uint32_t message,uint32_t *out,unsigned most,int32_t *status) {
    const uint32_t none[2]={0,0};                       // As Qualcomm's driver asks
    return ask(Clocks,message,none,2,out,most,status);
}

static void clock_idle_start(void) {
    const uint32_t delay=StartDelay;
    uint32_t none;
    int32_t status;
    lck_mtx_lock(&rest_lock);
    (void)ask(Clocks,SetDelay,&delay,1,&none,1,&status);
    lck_mtx_unlock(&rest_lock);
}
STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, clock_idle_start);

// arg2: the message that sets; the next one reads. 0/1, or a time.
static int sysctl_pong_clock_idle SYSCTL_HANDLER_ARGS {
#pragma unused(arg1)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    uint32_t now=0;
    int32_t status;
    lck_mtx_lock(&rest_lock);
    const int got=get((uint32_t)arg2+1,&now,1,&status);
    lck_mtx_unlock(&rest_lock);
    if(got<1)return EIO;
    int value=(int)now,rc=sysctl_handle_int(oidp,&value,0,req);
    if(rc || !req->newptr)return rc;
    if(value<0 || (arg2==SetOn && value>1))return EINVAL;
    const uint32_t in=(uint32_t)value;
    lck_mtx_lock(&rest_lock);
    if(ask(Clocks,(uint32_t)arg2,&in,1,&now,1,&status)<0)rc=EIO;
    lck_mtx_unlock(&rest_lock);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_clock_idle, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, SetOn, sysctl_pong_clock_idle, "I", "CPU clocks fall while all cores rest: 1 yes (after a reset), 0 no");
SYSCTL_PROC(_kern, OID_AUTO, pong_clock_idle_delay, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, SetDelay, sysctl_pong_clock_idle, "I", "How long all cores must rest before the clocks fall, in us");

static int sysctl_pong_clock_idle_stats SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    enum { size=2048 };
    static const struct { const char *name; uint32_t protocol,message; } look[]={
        {"scmi",Base,Version},{"vendor",Base,Vendor},{"version",Clocks,Version},{"on",Clocks,GetOn},{"trace",Clocks,GetTrace},{"work",Clocks,GetWork},
        {"speed",Clocks,GetSpeed},{"delay",Clocks,GetDelay} };
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->newptr)return EPERM;
    if(!req->oldptr)return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if(!text)return ENOMEM;
    size_t used=0;
    lck_mtx_lock(&rest_lock);
    for(unsigned i=0;i<sizeof look/sizeof look[0] && !rest.error;i++) {
        uint32_t out[MostWords]={0};
        const uint32_t none[2]={0,0};
        int32_t status=0;
        const int got=ask(look[i].protocol,look[i].message,none,look[i].protocol==Base?0:2,out,MostWords,&status);
        used+=scnprintf(text+used,size-used,"%s:",look[i].name);
        if(got<0)used+=scnprintf(text+used,size-used," refused (%d)",status);
        for(int w=0;w<got && w<8;w++)used+=scnprintf(text+used,size-used,out[w]>0xfffff?" 0x%x":" %u",out[w]);
        used+=scnprintf(text+used,size-used,"\n");
    }
    used+=scnprintf(text+used,size-used,"sent: %u, error: %s\n",rest.sent,rest.error?rest.error:"none");
    lck_mtx_unlock(&rest_lock);
    const int rc=SYSCTL_OUT(req,text,used+1);
    kfree_data(text,size);
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_clock_idle_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_clock_idle_stats, "A", "What the control processor of the CPUs says about it; asks it anew each time");
