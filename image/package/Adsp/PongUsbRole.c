// SPDX-License-Identifier: BSD-2-Clause-Patent
// Lets the USB port serve a keyboard, a mouse or a stick (Usb/Host/PongHostRole.h). Off in two ways, because the console and the internet
// of this phone run over the same port as a device:
//
//   pong_usb_host=1            boot argument. Without it none of the host code runs. With it the connector is watched, and the port polls
//   pong-active=1              instead of using its interrupt. The second one is needed too: without I/O Kit's power management
//                              (patches/xnu-12377/pong-root.patch) Apple's controller never leaves its first power state.
//   kern.pong_usb_host         0 the port stays a device, or becomes one again (default). 1 it follows the connector: a host as long as a
//                              device is plugged in. 2 to 3600: the same for so many seconds. Root. Setting it again also allows
//                              another attempt after one that has failed.
//   kern.pong_usb_host_quirks  controller settings, see setCoreRole(). They count from the next time the port becomes a host. Default 0x1e, or
//                              the boot argument of the same name
//   kern.pong_usb_host_status  what the charger firmware says about the connector, and what the port does
//
// Ways back to device mode without a cable: unplug, kern.pong_usb_host=0 (over Wi-Fi, or in Terminal), the time limit, a restart.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include "PongUsbRole.h"

enum {Longest=3600};
static LCK_GRP_DECLARE(role_group,"pong usb role");
static LCK_MTX_DECLARE(role_lock,&role_group);
static int wanted;
static unsigned changes;
static uint64_t until;                                  // seconds since the start of the system, 0: no limit
static struct {
    unsigned role,mode,hosting;
    bool source;
    const char *last;                                   // a literal
    uint32_t port1,port2,fault,irqs;
} now_is={.last="none"};

static uint64_t seconds(void)
{
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/NSEC_PER_SEC;
}
static bool given(const char *argument)
{
    uint32_t value=0;
    return PE_parse_boot_argn(argument,&value,sizeof value) && value==1;
}
bool pong_usb_host_armed(void)
{
    return given("pong_usb_host") && given("pong-active");
}
static uint32_t quirk_bits;
static bool quirks_set;                                 // by the sysctl
uint32_t pong_usb_host_quirks(void)
{
    // 0x0e as at UniXNU, and 0x10 as in Nothing's kernel for this controller (dwc3-msm-core.c, STAR 9001346572): an endpoint that answers
    // NAK all the time, as the status endpoint of a hub does, otherwise keeps new endpoints out of the controller's cache. The first
    // requests to the devices behind the hub then fail.
    uint32_t bits=0x1e;
    if (__atomic_load_n(&quirks_set,__ATOMIC_ACQUIRE)) return __atomic_load_n(&quirk_bits,__ATOMIC_RELAXED);
    PE_parse_boot_argn("pong_usb_host_quirks",&bits,sizeof bits);
    return bits;
}
bool pong_usb_host_wanted(unsigned *count)
{
    lck_mtx_lock(&role_lock);
    if (until && seconds()>=until) {
        until=0;
        wanted=0;
    }
    const bool yes=wanted!=0;
    *count=changes;
    lck_mtx_unlock(&role_lock);
    return yes;
}
void pong_usb_host_report(unsigned role,bool source,unsigned mode,bool hosting,const char *last,uint32_t port1,uint32_t port2,uint32_t fault,
    uint32_t irqs)
{
    lck_mtx_lock(&role_lock);
    now_is.role=role;
    now_is.source=source;
    now_is.mode=mode;
    now_is.hosting=hosting;
    now_is.last=last;
    now_is.port1=port1;
    now_is.port2=port2;
    now_is.fault=fault;
    now_is.irqs=irqs;
    lck_mtx_unlock(&role_lock);
}

static int role_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    lck_mtx_lock(&role_lock);
    int value=wanted;
    lck_mtx_unlock(&role_lock);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>Longest) return EINVAL;
    if (value && !pong_usb_host_armed()) return ENOTSUP;
    lck_mtx_lock(&role_lock);
    wanted=value;
    until=value>1 ? seconds()+(unsigned)value : 0;
    changes++;
    lck_mtx_unlock(&role_lock);
    return 0;
}
static int role_quirks SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)pong_usb_host_quirks();
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value & ~0x3ffff) return EINVAL;
    __atomic_store_n(&quirk_bits,(uint32_t)value,__ATOMIC_RELAXED);
    __atomic_store_n(&quirks_set,true,__ATOMIC_RELEASE);
    return 0;
}
static int role_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    static const char *const roles[]={"unknown","nothing","computer","device"};
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[320];
    if (!pong_usb_host_armed()) strlcpy(text,"off: needs the boot arguments pong_usb_host=1 and pong-active=1",sizeof text);
    else {
        lck_mtx_lock(&role_lock);
        snprintf(text,sizeof text,"wanted=%d left=%llus port=%s connector=%s 5V=%s opmode=%u last=\"%s\" portsc=0x%x/0x%x fsr=0x%x irqs=%u",wanted,
            until>seconds() ? until-seconds() : 0,now_is.hosting ? "host" : "device",now_is.role<4 ? roles[now_is.role] : "?",
            now_is.role<2 ? "-" : now_is.source ? "from-the-phone" : "from-outside",now_is.mode,now_is.last,now_is.port1,now_is.port2,
            now_is.fault,now_is.irqs);
        lck_mtx_unlock(&role_lock);
    }
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_usb_host,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,role_control,"I",
    "Pong USB port: 0 device 1 host while a device is plugged in, 2-3600 for so many seconds");
SYSCTL_PROC(_kern,OID_AUTO,pong_usb_host_quirks,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,role_quirks,"I",
    "Pong USB host: controller settings from the next switch to host on");
SYSCTL_PROC(_kern,OID_AUTO,pong_usb_host_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,role_status,"A","Pong USB connector and role");

// The port at rest without a cable (Usb/PongUsbRest.h).
//   kern.pong_usb_rest         1 by itself as long as no cable is there (default), 0 never. 1000*HOW+SECONDS: a test with a cable, console and
//                              internet are away for so long; HOW 1 the controller stops, 2 its clocks go off too. Root.
//   kern.pong_usb_rest_status  what it does now, how often it has rested, and how long in all
static uint64_t rest_until;                             // absolute time
static unsigned rest_how,rest_automatic=1,cable_number,rest_depth,rest_count;
static uint64_t rest_ms;
static int cable_there=-1;
void pong_usb_cable(int there)
{
    __atomic_store_n(&cable_there,there,__ATOMIC_RELAXED);
    __atomic_add_fetch(&cable_number,1u,__ATOMIC_RELEASE);
}
int pong_usb_cable_seen(unsigned *number)
{
    *number=__atomic_load_n(&cable_number,__ATOMIC_ACQUIRE);
    return __atomic_load_n(&cable_there,__ATOMIC_RELAXED);
}
extern void IOSleep(unsigned ms);
static unsigned rest_asleep;
unsigned pong_usb_rest_asked(bool *automatic)
{
    if (__atomic_load_n(&rest_asleep,__ATOMIC_ACQUIRE)) {
        *automatic=false;
        return 2;
    }
    const uint64_t end=__atomic_load_n(&rest_until,__ATOMIC_ACQUIRE);
    *automatic=__atomic_load_n(&rest_automatic,__ATOMIC_RELAXED)!=0;
    return end && mach_absolute_time()<end ? __atomic_load_n(&rest_how,__ATOMIC_RELAXED) : 0;
}
void pong_usb_rest_report(unsigned depth,unsigned count,uint64_t ms)
{
    __atomic_store_n(&rest_depth,depth,__ATOMIC_RELAXED);
    __atomic_store_n(&rest_count,count,__ATOMIC_RELAXED);
    __atomic_store_n(&rest_ms,ms,__ATOMIC_RELAXED);
}
/* A system sleep (Sleep/PongSleep.cpp): the port rests, a cable or not. The computer at its other end sees the phone go and come. True: at rest, which
 * is waited for, 1 s at most. A keyboard on the port (host mode) keeps it awake. */
bool pong_usb_rests(void) {return __atomic_load_n(&rest_depth,__ATOMIC_RELAXED)==2;}
bool pong_usb_sleep(bool down)
{
    __atomic_store_n(&rest_asleep,down,__ATOMIC_RELEASE);
    for (unsigned ms=0;down && ms<1000 && !pong_usb_rests();ms+=10) IOSleep(10);
    return pong_usb_rests();
}
static int rest_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int value=(int)__atomic_load_n(&rest_automatic,__ATOMIC_RELAXED);
    const int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (value==0 || value==1) {
        __atomic_store_n(&rest_until,0,__ATOMIC_RELEASE);
        __atomic_store_n(&rest_automatic,(unsigned)value,__ATOMIC_RELAXED);
        return 0;
    }
    const int how=value/1000,time=value%1000;
    if (value<0 || how<1 || how>2 || !time) return EINVAL;
    uint64_t span=0;
    nanoseconds_to_absolutetime((uint64_t)time*NSEC_PER_SEC,&span);
    __atomic_store_n(&rest_how,(unsigned)how,__ATOMIC_RELAXED);
    __atomic_store_n(&rest_until,mach_absolute_time()+span,__ATOMIC_RELEASE);
    return 0;
}
static int rest_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    static const char *const names[]={"works","stopped","stopped, no clock"},*const cables[]={"unknown","none","there"};
    unsigned number;
    const int cable=pong_usb_cable_seen(&number);
    const unsigned depth=__atomic_load_n(&rest_depth,__ATOMIC_RELAXED);
    char text[120];
    snprintf(text,sizeof text,"port %s, cable %s, rests %u, %llu s in all",names[depth<=2 ? depth : 2],cables[cable<0 ? 0 : cable+1],
        __atomic_load_n(&rest_count,__ATOMIC_RELAXED),__atomic_load_n(&rest_ms,__ATOMIC_RELAXED)/1000);
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_usb_rest,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,rest_control,"I",
    "Pong USB port without a cable: 1 rests, 0 runs on. 1000 * how + seconds: a test");
SYSCTL_PROC(_kern,OID_AUTO,pong_usb_rest_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,rest_status,"A","Pong USB port at rest");
