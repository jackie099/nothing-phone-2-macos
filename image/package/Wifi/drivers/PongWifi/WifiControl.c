/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
int pong_air_admin(void);
int pong_air_admin(void){return kauth_cred_issuser(kauth_cred_get());}
extern unsigned pong_wifi_state(void);
extern int pong_wifi_request(unsigned);
static int
sysctl_pong_wifi SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_wifi_state();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    // XNU repeats a sysctl that answers EAGAIN, for ever and deaf to signals
    error = pong_wifi_request((unsigned)value);
    return error==EAGAIN ? EBUSY : error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi, "I", "WCN6855 1 start 2 rescan 3 attach 4 join 5 enable data 6 stats 0 stop; key renewal tests: 7 made-up group key 8 ask for a group key 9 ask for a handshake; 10 count frames from here (pong_wifi_link); 11 the firmware stops, 12 the bus stops it");

/* 0: a renewed key ends the link and the retry joins again. 1: take new group
 * keys, 2: take a new pairwise handshake. 2 keeps the PMK in memory, from the
 * next join on. Boot argument pong-wifi-rekey. */
extern unsigned nw_wifi_rekey;
extern int nw_wifi_rekey_text(char *,unsigned);
static int
sysctl_pong_wifi_rekey SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)__atomic_load_n(&nw_wifi_rekey,__ATOMIC_RELAXED);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 3) return EINVAL;
    __atomic_store_n(&nw_wifi_rekey,(unsigned)value,__ATOMIC_RELAXED);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_rekey, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_rekey, "I", "Wi-Fi key renewal on the live link: 1 group key 2 pairwise key");

/* Received aggregates (block acknowledgement): 0 the access point gets no
 * answer and sends every frame alone, 1 yes, 2..64 yes, with at most so many
 * frames. Turning it off ends the agreements of the live link. Turning it on
 * waits for the access point to ask again, which may need a new join. Boot
 * argument pong-wifi-agg. */
extern unsigned nw_wifi_agg;
extern int nw_wifi_agg_text(char *,unsigned);
extern int nw_wifi_link_text(unsigned,char *,unsigned);
static int
sysctl_pong_wifi_agg SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)__atomic_load_n(&nw_wifi_agg,__ATOMIC_RELAXED);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > 256) return EINVAL;
    __atomic_store_n(&nw_wifi_agg,(unsigned)value,__ATOMIC_RELAXED);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_agg, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_agg, "I", "Wi-Fi: received aggregates, 0 off 1 on 2-256 most frames");
/* What joins, leaves and waits do as Linux does, a bit each (Join.inc):
 * 1 waits go on under load 2 rates before the first frame 4 the network's own
 * channel 8 order of a leave 16 goodbye 32 the network's rules for sending
 * (Rules.inc) 64 Wi-Fi 6 (He.inc). Boot argument pong-wifi-fix. Two
 * tests: ghost, for the next join only, joins an address that nobody has, 2
 * also at the rate the other band would have left behind; band keeps all
 * further joins in one band. */
extern unsigned nw_wifi_fix, nw_wifi_ghost, nw_wifi_band;
extern int nw_wifi_join_text(char *,unsigned);
extern unsigned pong_wifi_most, pong_wifi_room, pong_wifi_held;   /* ScanNet.cpp */
static int
sysctl_pong_wifi_join SYSCTL_HANDLER_ARGS
{
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    unsigned *where = arg1;
    int value = (int)__atomic_load_n(where,__ATOMIC_RELAXED);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value < 0 || value > (int)arg2 || (where == &nw_wifi_band && value != 0 && value != 2 && value != 5)) return EINVAL;
    __atomic_store_n(where,(unsigned)value,__ATOMIC_RELEASE);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_fix, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    &nw_wifi_fix, 127, sysctl_pong_wifi_join, "I", "Wi-Fi as Linux: 1 waits under load 2 rates 4 channel 8 leave order 16 goodbye 32 the network's rules 64 Wi-Fi 6");
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_most, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    &pong_wifi_most, 8192, sysctl_pong_wifi_join, "I", "Wi-Fi: packets the radio may have at once, 0 no limit");
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_ghost, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    &nw_wifi_ghost, 2, sysctl_pong_wifi_join, "I", "Wi-Fi test: 1 the next join goes to nobody 2 and starts at the other band's rate");
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_band, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    &nw_wifi_band, 5, sysctl_pong_wifi_join, "I", "Wi-Fi test: joins only at 2 (2.4 GHz) or 5 (5 GHz), 0 any");
/* After a stop of the firmware the radio starts again, so often until the next
 * reboot (Restart.h). 0: it stays off. Boot argument pong-wifi-restart. */
unsigned pong_wifi_restart = 3;
extern int pong_wifi_restart_text(char *,unsigned);
/* What may rest, a bit each (Worker.h, LinkRest.h, Rest.inc): 1 the link to the radio, 2 the radio between beacons while the screen is
 * dark, 4 the same always. */
unsigned pong_wifi_rest = 0;
extern int pong_wifi_rest_text(char *,unsigned);
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_rest, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    &pong_wifi_rest, 7, sysctl_pong_wifi_join, "I", "Wi-Fi rests: 1 the link between transfers 2 the radio between beacons with the screen dark 4 always");
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_restart, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    &pong_wifi_restart, 3, sysctl_pong_wifi_join, "I", "Wi-Fi: restarts after a stop of the firmware until the next reboot, 0-3");
/* 1: awdl0 for AirDrop (Awdl.cpp). 0, as after each start: there is none, or it stays idle after it was on. */
extern unsigned pong_awdl;
extern int pong_awdl_set(unsigned), pong_awdl_text(char *,unsigned);
static int
sysctl_pong_awdl SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)__atomic_load_n(&pong_awdl,__ATOMIC_RELAXED);
    int error = sysctl_handle_int(oidp,&value,0,req);
    return error || !req->newptr ? error : pong_awdl_set((unsigned)value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_awdl, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_awdl, "I", "AirDrop's radio link awdl0: 0 off, 1 on, without Apple's daemon: 2 listens, 3 sends too");
static int
sysctl_pong_awdl_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[1024];
    pong_awdl_text(text,sizeof text);
    return SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1) + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_awdl_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_awdl_status, "A", "AWDL: state and counts");

/* Counts only: no names, no addresses. */
static int
sysctl_pong_wifi_link SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[640];
    nw_wifi_agg_text(text,sizeof text);
    int error = SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1));
    text[0] = '\n';
    if (nw_wifi_join_text(text + 1,sizeof text - 1) > 0 && !error) error = SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1));
    for (unsigned line = 0; !error && nw_wifi_link_text(line,text + 1,sizeof text - 1) > 0; line++) {
        text[0] = '\n';
        error = SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1));
    }
    text[0] = '\n';
    if (!error && snprintf(text + 1,sizeof text - 1,"radio: at most %u packets, macOS waited %u times",pong_wifi_room,pong_wifi_held) > 0) error = SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1));
    if (!error && pong_wifi_restart_text(text + 1,sizeof text - 1) > 0) error = SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1));
    if (!error && pong_wifi_rest_text(text + 1,sizeof text - 1) > 0) error = SYSCTL_OUT(req,text,strnlen(text,sizeof text - 1));
    return error ? error : SYSCTL_OUT(req,"",1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_link, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_link, "A", "Wi-Fi: aggregates, rates and air time of the link");

/* A connection on which nothing comes back any more: 0 nobody looks, 1 it is
 * repaired, 2 only counted. Watch.h. kern.pong_wifi=13 makes one, to try it. */
extern int pong_wifi_watch(int);
extern int pong_wifi_watch_text(char *,unsigned);
static int
sysctl_pong_wifi_watch SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_wifi_watch(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    return value < 0 ? EINVAL : pong_wifi_watch(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_watch, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_watch, "I", "Wi-Fi without answers: 1 repair 2 count 0 off");
static int
sysctl_pong_wifi_watch_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[400];
    pong_wifi_watch_text(text,sizeof text);
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_watch_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_watch_status, "A", "Wi-Fi without answers: how often, and what helped");

/* 1: the radio thread sleeps until an interrupt or a timer, 0: it looks at
 * all rings every 2 ms. Idle.h. Boot argument pong-wifi-irq. */
extern int pong_wifi_irq_allow(int);
extern void pong_wifi_irq_text(char *,unsigned);
static int
sysctl_pong_wifi_irq SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_wifi_irq_allow(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    return value < 0 || value > 1 ? EINVAL : pong_wifi_irq_allow(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_irq, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_irq, "I", "Wi-Fi: 1 interrupts 0 look every 2 ms");
static int
sysctl_pong_wifi_irq_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char text[320];
    pong_wifi_irq_text(text,sizeof text);
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi_irq_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi_irq_status, "A", "Wi-Fi interrupts and naps");

#include <sys/vnode.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/stat.h>
#include "Profile.h"
#include "nw_abi.h"
#define OWNER_DIR "/private/var/root/.pong-wifi"
extern int wifi_crypto_ready(void);
int pong_wifi_flag(int data);
int pong_wifi_join(void);

static int check_owner(vnode_t node,vfs_context_t ctx,int directory,off_t *size){
 struct vnode_attr attr={0};
 VATTR_INIT(&attr);
 VATTR_WANTED(&attr,va_uid);VATTR_WANTED(&attr,va_mode);
 VATTR_WANTED(&attr,va_nlink);VATTR_WANTED(&attr,va_data_size);
 VATTR_WANTED(&attr,va_acl);
 int error=vnode_getattr(node,&attr,ctx);
 if(VATTR_IS_SUPPORTED(&attr,va_acl)&&attr.va_acl){
  int entries=attr.va_acl->acl_entrycount;
  kauth_acl_free(attr.va_acl);
  if(entries)return EACCES;
 }
 if(error||!VATTR_IS_SUPPORTED(&attr,va_uid)||
    !VATTR_IS_SUPPORTED(&attr,va_mode)||attr.va_uid||
    (attr.va_mode&07777)!=(directory?0700:0600))return EACCES;
 if(directory)return vnode_isdir(node)?0:EACCES;
 if(!vnode_isreg(node)||!VATTR_IS_SUPPORTED(&attr,va_nlink)||attr.va_nlink!=1||
    !VATTR_IS_SUPPORTED(&attr,va_data_size))return EACCES;
 *size=attr.va_data_size;
 return 0;
}
static int owner_file(int flag,struct WifiProfile *profile){
 vfs_context_t ctx=vfs_context_kernel();
 vnode_t dir=NULL,file=NULL;
 int rc=vnode_lookup(OWNER_DIR,VNODE_LOOKUP_NOFOLLOW_ANY,&dir,ctx);
 if(rc)return rc;
 off_t size=0;
 rc=check_owner(dir,ctx,1,&size);
 if(!rc)rc=vnode_lookupat(flag==2?"auto-data":flag?"auto":"profile",VNODE_LOOKUP_NOFOLLOW_ANY|VNODE_LOOKUP_NOCROSSMOUNT,&file,ctx,dir);
 vnode_put(dir);
 if(rc)return rc;
 rc=check_owner(file,ctx,0,&size);
 if(!rc&&flag&&size!=0)rc=EINVAL;
 if(!rc&&!flag){
  uint8_t bytes[97]={0};
  int left=0;
  if(size<11||size>sizeof bytes)rc=EINVAL;
  if(!rc)rc=vn_rdwr(UIO_READ,file,(caddr_t)bytes,(int)size,0,UIO_SYSSPACE,0,
                    vfs_context_ucred(ctx),&left,vfs_context_proc(ctx));
  if(!rc&&(left||!parse_profile(bytes,size,profile)))rc=EINVAL;
  wifi_clear(bytes,sizeof bytes);
 }
 vnode_put(file);return rc;
}
int pong_wifi_flag(int data){return owner_file(data?2:1,NULL)==0;}
int pong_wifi_join(void){
 struct WifiProfile p={0};
 int error=wifi_crypto_ready()?owner_file(0,&p):ENOTSUP;
 if(!error&&nw_wifi_connect(p.ssid,p.ssidLen,NULL,p.pass,p.passLen))error=EBUSY;
 wifi_clear(&p,sizeof p);
 return error;
}

#include "BtControl.h"

// Apple80211 events carry a 16-byte BSD name followed by a typed payload.
// Use the existing native-wifi-association-event patch for cluster allocation.
#include <sys/kern_event.h>
int pong_air_event(unsigned event, void *payload, unsigned size);
int pong_air_event(unsigned event, void *payload, unsigned size){
 char name[16]="en1";
 struct kev_msg m={0};
 m.vendor_code=KEV_VENDOR_APPLE;
 m.kev_class=6;
 m.kev_subclass=1;
 m.event_code=event;
 m.dv[0].data_length=sizeof name;
 m.dv[0].data_ptr=name;
 m.dv[1].data_length=size;
 m.dv[1].data_ptr=payload;
 return kev_post_msg(&m);
}

// Read-only counters contain no network identifiers or caller data.
unsigned pong_air_counts[7];
static int sysctl_pong_air SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
 if (!pong_air_admin()) return EPERM;
 unsigned values[7];
 for(unsigned i=0;i<7;i++)values[i]=__atomic_load_n(pong_air_counts+i,__ATOMIC_RELAXED);
 char text[512];
 int n=snprintf(text,sizeof text,"gets=%u scans=%u rows=%u joins=%u authorized=%u events=%u failedEvents=%u ",
    values[0],values[1],values[2],values[3],values[4],values[5],values[6]);
 if(n>0 && n<(int)sizeof text)n+=nw_wifi_rekey_text(text+n,sizeof text-n);
 return n<0 || n>=(int)sizeof text ? EOVERFLOW : SYSCTL_OUT(req,text,n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_air, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_air, "A", "Pong Apple80211 counters");

#include "AirBoot.h"
unsigned pong_air_boot_counts[AirMetricCount];
static int sysctl_pong_air_boot SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
 if (!pong_air_admin()) return EPERM;
 unsigned v[AirMetricCount];
 for(unsigned i=0;i<AirMetricCount;i++)v[i]=__atomic_load_n(pong_air_boot_counts+i,__ATOMIC_RELAXED);
 char text[384];
 int n=snprintf(text,sizeof text,
    "caps=%u on=%u off=%u available=%u availErrors=%u directed=%u scanDone=%u "
    "rejected=%u errno=%u profileUp=%u leaveIdle=%u leaveBusy=%u leaveUp=%u current=%u result=%u",
    v[AirCaps],v[AirPowerOn],v[AirPowerOff],v[AirAvailable],v[AirAvailableError],
    v[AirDirected],v[AirScanDone],v[AirRejected],v[AirLastError],v[AirProfileUp],
    v[AirLeaveIdle],v[AirLeaveBusy],v[AirLeaveUp],v[AirCurrent],v[AirResult]);
 return n<0 || n>=(int)sizeof text ? EOVERFLOW : SYSCTL_OUT(req,text,n+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_air_boot, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_air_boot, "A", "Pong Apple80211 startup counters");
