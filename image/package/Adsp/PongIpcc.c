// SPDX-License-Identifier: BSD-2-Clause-Patent
// Doorbells of the DSPs, after Linux' drivers/mailbox/qcom-ipcc.c. Before this file the workers of both links looked into shared
// memory up to 1000 times a second, also while nobody had written anything.
//
// The block at 0xed18000 belongs to the application processor. A peer rings by writing client and signal into its own block, the bit
// becomes pending here, and the interrupt line stays up until it is cleared. Sending was always done by the links themselves
// (Adsp.cpp, Slpi.cpp write SEND_ID), and still is. Here: the interrupt, and four signals, SMP2P and GLINK of the two DSPs.
// Anything else that turns up is cleared, switched off and counted, never handled.
//
//   kern.pong_ipcc          1 sleep until the doorbell rings (default), 0 look as often as before. Root, at any time. The boot argument
//                           pong-ipcc=0 starts with 0, and then nothing here is touched before somebody writes 1.
//   kern.pong_ipcc_status   the interrupt, and for each link: doorbells, sleeps, doorbells that did not come
//
// If the hypervisor does not let the interrupt through, nothing changes for the links: see PongBell.h about trust.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "PongBell.h"
#include "PongIpcc.h"

extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         // Nonzero: the bus refused it, and the kernel goes on
extern int pong_gpu_st32(uintptr_t,uint32_t);
extern int armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *);
extern int armcpu_spi_mask(uint32_t,bool);

enum {Phys=0xed18000,Bytes=0x1000,Line=32+229};
enum {Config=0x8,SendId=0xc,RecvId=0x10,Enable=0x14,Disable=0x18,Clear=0x1c};
enum {ClearOnRead=1,Nothing=~0u};
enum {Glink=0,Smp2p=2};
#define ID(client,signal) ((uint32_t)(client)<<16|(signal))
enum {PingId=ID(8,Smp2p)};                              // ourselves, as the self test in the stock device tree
enum {PerLook=32,EmptyLimit=64,RateLimit=20000};        // signals in one interrupt, interrupts without one in a row, interrupts in a second

static const struct {unsigned client;const char *name;} peers[PongIpccPeers]={{3,"adsp"},{4,"slpi"}};
static struct pong_bell bells[PongIpccPeers];
static LCK_GRP_DECLARE(ipcc_group,"pong ipcc");
static LCK_MTX_DECLARE(ipcc_lock,&ipcc_group);          // opening and kern.pong_ipcc
static struct {
    uintptr_t base;
    unsigned tried,attached,wanted[PongIpccPeers],opened[PongIpccPeers];
    unsigned stopped;                                   // why the line is off for good: 1 a refused access, 2 empty interrupts, 3 too many
    unsigned irqs,empty,strange,last,run,pings;
    unsigned readback,result,ping_us,asked;
    uint64_t window,second;unsigned inside;
    struct pong_bell ping;
} ipcc;
static unsigned allowed=1;
static const char *const reasons[]={"no","refused","empty","storm"};

#define LOOK(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
#define PUT(x,v) __atomic_store_n(&(x),(v),__ATOMIC_RELEASE)
static bool rd(unsigned at,uint32_t *v) {return !pong_gpu_ld32(ipcc.base+at,v);}
static bool wr(unsigned at,uint32_t v) {return !pong_gpu_st32(ipcc.base+at,v);}
static uint64_t now_ms(void)
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/NSEC_PER_MSEC;
}

// The workers notice at their next look: usable() is false.
static void give_up(unsigned why)
{
    armcpu_spi_mask(Line,true);
    PUT(ipcc.stopped,why);
    for (unsigned p=0;p<PongIpccPeers;p++) pong_bell_ring(&bells[p]);
}
static void handle(uint32_t id)
{
    for (unsigned p=0;p<PongIpccPeers;p++) {
        if (id!=ID(peers[p].client,Glink) && id!=ID(peers[p].client,Smp2p)) continue;
        __atomic_fetch_add(&bells[p].heard,1u,__ATOMIC_RELEASE);
        pong_bell_ring(&bells[p]);
        return;
    }
    if (id==PingId) {
        __atomic_fetch_add(&ipcc.pings,1u,__ATOMIC_RELEASE);
        pong_bell_ring(&ipcc.ping);
        return;
    }
    wr(Disable,id);
    ipcc.strange++;
    ipcc.last=id;
}
// Primary interrupt context, one at a time. The line is level triggered, so every signal has to be cleared here.
static void interrupt(void *unused)
{
#pragma unused(unused)
    if (LOOK(ipcc.stopped)) {armcpu_spi_mask(Line,true);return;}
    unsigned n=0;
    ipcc.irqs++;
    for (;n<PerLook;n++) {
        uint32_t id;
        if (!rd(RecvId,&id)) {give_up(1);return;}
        if (id==Nothing) break;
        // First cleared, then handled: what the peer writes from here on rings again.
        if (!wr(Clear,id)) {give_up(1);return;}
        handle(id);
    }
    if (n) ipcc.run=0;
    else {
        ipcc.empty++;
        if (++ipcc.run>=EmptyLimit) {give_up(2);return;}
    }
    const uint64_t t=mach_absolute_time();
    if (t-ipcc.window>ipcc.second) {ipcc.window=t;ipcc.inside=0;}
    if (++ipcc.inside>RateLimit) give_up(3);
}

static bool enable(unsigned peer) {return wr(Enable,ID(peers[peer].client,Smp2p)) && wr(Enable,ID(peers[peer].client,Glink));}
// Does an interrupt get through the hypervisor at all? Only for the status line. The workers rely on the peers' own doorbells.
static void ping(void)
{
    if (!wr(Enable,PingId)) return;
    const uint64_t from=mach_absolute_time();
    if (wr(SendId,PingId))
        for (unsigned i=0;i<10 && !LOOK(ipcc.pings);i++) {
            const unsigned seen=pong_bell_seen(&ipcc.ping);
            if (!LOOK(ipcc.pings)) pong_bell_rest(&ipcc.ping,seen,2);
        }
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time()-from,&ns);
    if (LOOK(ipcc.pings)) ipcc.ping_us=(unsigned)(ns/1000)+1;
    wr(Disable,PingId);
    wr(Clear,PingId);
}
static bool attach(void)
{
    if (ipcc.tried) return ipcc.attached;
    ipcc.tried=1;
    uint32_t config;
    if (!(ipcc.base=ml_io_map(Phys,Bytes)) || !rd(Config,&config)) {ipcc.stopped=1;return false;}
    // Linux does the same: a read of RECV_ID must not clear.
    if ((config&ClearOnRead) && !wr(Config,config&~(uint32_t)ClearOnRead)) {ipcc.stopped=1;return false;}
    nanoseconds_to_absolutetime(NSEC_PER_SEC,&ipcc.second);
    uint64_t route=0;
    ipcc.result=(unsigned)armcpu_spi_attach(Line,false,interrupt,NULL,&ipcc.readback,&route);
    ipcc.attached=!ipcc.result;
    if (ipcc.attached) ping();
    return ipcc.attached;
}
static void start(unsigned peer)                        // with ipcc_lock
{
    if (!ipcc.wanted[peer] || ipcc.opened[peer] || !allowed) return;
    const bool good=attach() && !LOOK(ipcc.stopped) && enable(peer);
    if (good) PUT(ipcc.opened[peer],1);
    printf("pong-ipcc: %s %s, attach=0x%x readback=0x%x ping=%u us off=%s\n",peers[peer].name,good ? "rings" : "polls",
        ipcc.result,ipcc.readback,ipcc.ping_us,reasons[LOOK(ipcc.stopped)&3]);
}
void pong_ipcc_open(unsigned peer)
{
    unsigned value;
    lck_mtx_lock(&ipcc_lock);
    if (!ipcc.asked && PE_parse_boot_argn("pong-ipcc",&value,sizeof value) && !value) PUT(allowed,0);
    ipcc.asked=1;
    ipcc.wanted[peer]=1;
    start(peer);
    lck_mtx_unlock(&ipcc_lock);
}
static bool usable(unsigned peer) {return LOOK(ipcc.opened[peer]) && LOOK(allowed) && !LOOK(ipcc.stopped);}
unsigned pong_ipcc_seen(unsigned peer) {return pong_bell_seen(&bells[peer]);}
void pong_ipcc_ring(unsigned peer) {pong_bell_ring(&bells[peer]);}
void pong_ipcc_rest(unsigned peer,unsigned seen,bool found,unsigned poll,unsigned nap)
{
    struct pong_bell *b=&bells[peer];
    bool lost=false;
    if (!usable(peer)) {
        pong_bell_distrust(b);
        found=false;
    }
    const unsigned ms=pong_bell_nap(b,found,now_ms(),poll,nap,&lost);
    if (lost) enable(peer);                             // in case the block has forgotten it
    pong_bell_rest(b,seen,ms);
}
void pong_ipcc_counts(unsigned peer,struct pong_ipcc_count *out)
{
    const struct pong_bell *b=&bells[peer];
    *out=(struct pong_ipcc_count){.heard=LOOK(b->heard),.naps=b->naps,.polls=b->polls,.late=b->late,
        .trusted=usable(peer) && pong_bell_trusted(b)};
}

static int ipcc_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)LOOK(allowed);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>1) return EINVAL;
    lck_mtx_lock(&ipcc_lock);
    if (value!=(int)allowed) {
        // A new start: what went wrong before no longer counts. A line that is off for good stays off.
        for (unsigned p=0;p<PongIpccPeers;p++) PUT(bells[p].late,0);
        PUT(allowed,(unsigned)value);
        if (ipcc.attached && !LOOK(ipcc.stopped)) armcpu_spi_mask(Line,!value);
        for (unsigned p=0;p<PongIpccPeers;p++) {
            start(p);
            pong_bell_ring(&bells[p]);
        }
    }
    lck_mtx_unlock(&ipcc_lock);
    return 0;
}
static int ipcc_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[512];
    snprintf(text,sizeof text,"allowed=%u attached=%u off=%s irqs=%u empty=%u strange=%u last=0x%x ping_us=%u readback=0x%x",
        LOOK(allowed),ipcc.attached,reasons[LOOK(ipcc.stopped)&3],ipcc.irqs,ipcc.empty,ipcc.strange,ipcc.last,ipcc.ping_us,ipcc.readback);
    for (unsigned p=0;p<PongIpccPeers;p++) {
        struct pong_ipcc_count c;
        pong_ipcc_counts(p,&c);
        const size_t at=strlen(text);
        snprintf(text+at,sizeof text-at," | %s %s bells=%u naps=%u polls=%u late=%u",peers[p].name,
            c.trusted ? "sleeps" : "polls",c.heard,c.naps,c.polls,c.late);
    }
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_ipcc,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,ipcc_control,"I",
    "Pong DSP links: 1 sleep until the doorbell rings 0 poll");
SYSCTL_PROC(_kern,OID_AUTO,pong_ipcc_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,ipcc_status,"A","Pong DSP doorbells");
