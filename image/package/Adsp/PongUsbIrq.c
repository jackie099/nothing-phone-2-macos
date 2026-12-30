// SPDX-License-Identifier: BSD-2-Clause-Patent
// The USB controller's event interrupt. Without it the USB worker reads the event counter, and the network worker its queue, every 2 ms.
//
// The controller (DWC3, usb_1) raises SPI 133 while its event buffer holds something and bit 31 of GEVNTSIZ is 0, as in Linux'
// drivers/usb/dwc3/gadget.c: the interrupt handler only sets the bit and wakes the worker, the worker takes the events and clears the
// bit when it goes to sleep. If something has come in between, the line goes up again at once.
//
// The worker also wakes up for a line in the RAM log (the console), for a frame to send, and every 50 ms for its own deadlines.
//
//   kern.pong_usbirq         1 sleep (default), 0 look every 2 ms. Root, at any time. The boot argument pong-usbirq=0 starts
//                            with 0, and then the interrupt is not touched before somebody writes 1.
//   kern.pong_usbirq_status  the interrupt, and the sleeps of both workers
//
// The USB console is our only window into a crash. So the worker starts polling. The interrupt is opened 20 s later, and the
// worker relies on it only after it has announced eight events in a row (PongBell.h). An event it does not announce is found within
// 50 ms, and sends the worker back to polling.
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
#include "PongUsbIrq.h"

extern int armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *);
extern int armcpu_spi_mask(uint32_t,bool);
extern void delay(int);

enum {Line=32+133};
#define MASKED (1u<<31)
enum {AgainLimit=64,EmptyLimit=64,SettleUs=50};         // interrupts although masked, interrupts without an event, both in a row

static struct pong_bell usb,net;
static unsigned frames_wanted,net_wanted;               // the worker sleeps, or is about to
static LCK_GRP_DECLARE(usb_group,"pong usb irq");
static LCK_MTX_DECLARE(usb_lock,&usb_group);            // opening, closing and kern.pong_usbirq
static struct {
    volatile uint32_t *reg;
    uint32_t bytes;
    unsigned tried,attached,opened;
    unsigned masked;                                    // bit 31 as we have written it last. The handler sets it, the worker clears it
    unsigned stopped;                                   // why the line is off for good
    unsigned irqs,again,run;                            // the handler's
    unsigned empty,hollow;                              // the worker's: announced, but nothing there; in a row
    unsigned readback,result,asked;
} dev;
static unsigned allowed=1;
enum {Stuck=1,Hollow,Refused,Halted};
static const char *const reasons[]={"no","stuck","empty","refused","halted"};

#define LOOK(x) __atomic_load_n(&(x),__ATOMIC_ACQUIRE)
#define PUT(x,v) __atomic_store_n(&(x),(v),__ATOMIC_RELEASE)
static void program(uint32_t v)
{
    __builtin_arm_dsb(0xf);                             // what we did with the event buffer comes first
    *dev.reg=v;
    (void)*dev.reg;                                     // the write has arrived
    __builtin_arm_dsb(0xf);
}
static uint64_t now_ms(void)
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/NSEC_PER_MSEC;
}
static void give_up(unsigned why)
{
    armcpu_spi_mask(Line,true);
    PUT(dev.stopped,why);
    pong_bell_ring(&usb);
}
// Primary interrupt context, one at a time.
static void interrupt(void *unused)
{
#pragma unused(unused)
    dev.irqs++;
    if (LOOK(dev.stopped)) {armcpu_spi_mask(Line,true);return;}
    if (LOOK(dev.masked)) {                             // the line has not gone down yet
        dev.again++;
        if (++dev.run>=AgainLimit) give_up(Stuck);
        return;
    }
    dev.run=0;
    program(dev.bytes|MASKED);
    PUT(dev.masked,1);
    __atomic_fetch_add(&usb.heard,1u,__ATOMIC_RELEASE);
    pong_bell_ring(&usb);
}

static void start(void)                                 // with usb_lock
{
    if (!dev.reg || dev.tried || !allowed || LOOK(dev.stopped)) return;
    dev.tried=1;
    // Bit 31 is still set, as startDevice() has left it. Only the worker clears it, on its way to sleep.
    PUT(dev.masked,1);
    uint64_t route=0;
    if (*dev.reg!=(dev.bytes|MASKED)) PUT(dev.stopped,Refused);
    else {
        dev.result=(unsigned)armcpu_spi_attach(Line,false,interrupt,NULL,&dev.readback,&route);
        dev.attached=!dev.result;
        if (dev.attached) PUT(dev.opened,1);
    }
    printf("pong-usbirq: events %s, attach=0x%x readback=0x%x off=%s\n",LOOK(dev.opened) ? "ring" : "are polled",dev.result,
        dev.readback,reasons[LOOK(dev.stopped)]);
}
void pong_usbirq_open(volatile uint32_t *size_register,uint32_t bytes)
{
    unsigned value;
    lck_mtx_lock(&usb_lock);
    if (!dev.asked && PE_parse_boot_argn("pong-usbirq",&value,sizeof value) && !value) PUT(allowed,0);
    dev.asked=1;
    dev.bytes=bytes;
    dev.reg=size_register;
    pong_ramlog_listen(pong_usbirq_ring);
    start();
    lck_mtx_unlock(&usb_lock);
}
void pong_usbirq_close(void)
{
    lck_mtx_lock(&usb_lock);
    PUT(dev.stopped,Halted);
    if (dev.reg) {
        if (dev.attached) armcpu_spi_mask(Line,true);
        program(dev.bytes|MASKED);
    }
    lck_mtx_unlock(&usb_lock);
}

void pong_usbirq_again(void)
{
    lck_mtx_lock(&usb_lock);
    if (dev.reg && dev.attached && LOOK(dev.stopped)==Halted) {
        dev.run=dev.hollow=0;
        PUT(dev.masked,1);
        PUT(dev.stopped,0);
        armcpu_spi_mask(Line,false);
    }
    lck_mtx_unlock(&usb_lock);
}

static bool usable(void) {return LOOK(dev.opened) && LOOK(allowed) && !LOOK(dev.stopped);}
bool pong_usbirq_sleeps(void) {return usable() && pong_bell_trusted(&usb);}
unsigned pong_usbirq_seen(void) {return pong_bell_seen(&usb);}
void pong_usbirq_ring(void) {pong_bell_ring(&usb);}
// Taking the event away takes the line down. If the interrupt is still on its way it would then never come, and look lost.
void pong_usbirq_event(void)
{
    if (!usable() || usb.late>=PongBellTooLate) return;
    for (unsigned i=0;i<SettleUs && !LOOK(dev.masked);i++) delay(1);
}
void pong_usbirq_rest(unsigned seen,bool found,unsigned poll,unsigned nap)
{
    const bool good=usable(),before=pong_bell_trusted(&usb);
    bool lost=false;
    if (good) {
        if (found) dev.hollow=0;
        else if (LOOK(dev.masked)) {
            // Once is no sign of trouble: the interrupt may have come just now, after the look.
            if (++dev.hollow>1) dev.empty++;
            if (dev.hollow>=EmptyLimit) give_up(Hollow);
        }
    } else {
        pong_bell_distrust(&usb);
        found=false;
    }
    unsigned ms=pong_bell_nap(&usb,found,now_ms(),poll,nap,&lost);
    // In this round nobody was asked to ring yet: see want_frames().
    if (!before && ms>poll) ms=poll;
    if (good && !LOOK(dev.stopped) && (lost || LOOK(dev.masked))) {
        PUT(dev.masked,0);
        program(dev.bytes);
    }
    pong_bell_rest(&usb,seen,ms);
}

// One ring per sleep, not one per frame. The waiter raises its flag and then looks again. The other side queues its frame and then looks
// at the flag. With a full barrier on both sides at least one of them sees the other.
static void raise(unsigned *flag)
{
    __atomic_store_n(flag,1u,__ATOMIC_SEQ_CST);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static void ring_if(unsigned *flag,struct pong_bell *b)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (__atomic_load_n(flag,__ATOMIC_RELAXED) && __atomic_exchange_n(flag,0u,__ATOMIC_SEQ_CST)) pong_bell_ring(b);
}
bool pong_usbirq_want_frames(void)
{
    if (!pong_usbirq_sleeps()) return false;
    raise(&frames_wanted);
    return true;
}
void pong_usbirq_frame(void) {ring_if(&frames_wanted,&usb);}

unsigned pong_usbnet_seen(void) {return pong_bell_seen(&net);}
bool pong_usbnet_want(void)
{
    if (!LOOK(allowed)) return false;
    raise(&net_wanted);
    return true;
}
void pong_usbnet_frame(void) {ring_if(&net_wanted,&net);}
void pong_usbnet_ring(void) {pong_bell_ring(&net);}
void pong_usbnet_rest(unsigned seen,unsigned poll,unsigned nap)
{
    const bool good=LOOK(allowed);
    if (good) net.naps++;
    else net.polls++;
    pong_bell_rest(&net,seen,good ? nap : poll);
}

static int usbirq_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)LOOK(allowed);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>1) return EINVAL;
    lck_mtx_lock(&usb_lock);
    if (value!=(int)allowed) {
        PUT(usb.late,0);                                // A new start. A line that is off for good stays off.
        PUT(allowed,(unsigned)value);
        if (dev.attached && !LOOK(dev.stopped)) armcpu_spi_mask(Line,!value);
        start();
        pong_bell_ring(&usb);
        pong_bell_ring(&net);
    }
    lck_mtx_unlock(&usb_lock);
    return 0;
}
static int usbirq_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[384];
    snprintf(text,sizeof text,"allowed=%u attached=%u off=%s irqs=%u again=%u empty=%u readback=0x%x | usb %s bells=%u naps=%u polls=%u "
        "late=%u | net naps=%u polls=%u",LOOK(allowed),dev.attached,reasons[LOOK(dev.stopped)],dev.irqs,dev.again,dev.empty,dev.readback,
        pong_usbirq_sleeps() ? "sleeps" : "polls",LOOK(usb.heard),usb.naps,usb.polls,usb.late,net.naps,net.polls);
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_usbirq,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,usbirq_control,"I",
    "Pong USB: 1 sleep until the controller rings 0 poll");
SYSCTL_PROC(_kern,OID_AUTO,pong_usbirq_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,usbirq_status,"A","Pong USB interrupt");
