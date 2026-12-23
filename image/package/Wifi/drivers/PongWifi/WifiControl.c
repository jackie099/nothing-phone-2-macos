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
extern bool pong_usb_active(void);
static int
sysctl_pong_wifi SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_wifi_state();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value && !pong_usb_active()) return ENOTCONN;
    return pong_wifi_request((unsigned)value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_wifi, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_wifi, "I", "WCN6855 1 start 2 rescan 3 attach 4 join 5 enable data 6 stats 0 stop");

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
 char text[168];
 int n=snprintf(text,sizeof text,"gets=%u scans=%u rows=%u joins=%u authorized=%u events=%u failedEvents=%u",
    values[0],values[1],values[2],values[3],values[4],values[5],values[6]);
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
