// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/errno.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/uio_internal.h>
#include <miscfs/devfs/devfs.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <libkern/crypto/sha2.h>
#include <kern/kalloc.h>
#include "Pin.h"

extern bool pong_usb_active(void);
extern unsigned pong_gpu_state(void), pong_touch_state(void);
extern int pong_adsp_launch(const uint8_t *, bool);
extern void pong_adsp_cancel(void);
extern int pong_adsp_summary(char *, unsigned);

enum { Off, Upload, Checking, Armed, Starting, Live, Stopped, Failed };
static unsigned state, busy, received, manual;
static uint8_t *image;
static void *node;
// The upload is closed to writers before any worker is launched.
// Only a terminal transition or the boot worker can retire its bytes.
void pong_adsp_release_image(void) {
    if (image) {
        kfree_data(image,ADSP_BYTES);
        image=NULL;
    }
}
static bool root(void) { return kauth_cred_issuser(kauth_cred_get()); }
static unsigned current(void) { return __atomic_load_n(&state,__ATOMIC_ACQUIRE); }
unsigned pong_adsp_current(void) { return current(); }
void pong_adsp_state(unsigned s) { __atomic_store_n(&state,s,__ATOMIC_RELEASE); }
static bool take(void) { return !__atomic_exchange_n(&busy,1,__ATOMIC_ACQUIRE); }
static void drop(void) { __atomic_store_n(&busy,0,__ATOMIC_RELEASE); }
static int upload_open(dev_t dev,int flags,int kind,struct proc *p)
{
    if (!root() || !(flags & FWRITE) || (flags & FREAD)) return EPERM;
    return current()==Upload ? 0 : EBUSY;
}
static int upload_close(dev_t dev,int flags,int kind,struct proc *p) { return 0; }
static int upload_write(dev_t dev,struct uio *u,int flag)
{
    if (!root()) return EPERM;
    if (!take()) return EBUSY;
    int rc=EBUSY;
    if (current()==Upload && image) {
        unsigned pos=__atomic_load_n(&received,__ATOMIC_RELAXED);
        uint64_t n=uio_resid(u);
        if (n>ADSP_BYTES-pos) rc=EFBIG;
        else {
            rc=uiomove((char *)image+pos,(int)n,u);
            if (!rc) __atomic_store_n(&received,pos+(unsigned)n,__ATOMIC_RELEASE);
        }
    }
    drop();
    return rc;
}
static const struct cdevsw sink={
    .d_open=upload_open, .d_close=upload_close, .d_read=eno_rdwrt, .d_write=upload_write,
    .d_ioctl=eno_ioctl, .d_stop=eno_stop, .d_reset=eno_reset, .d_select=eno_select,
    .d_mmap=eno_mmap, .d_strategy=eno_strat, .d_reserved_1=eno_getc, .d_reserved_2=eno_putc
};
static int command(unsigned op)
{
    unsigned s=current();
    if (!op) {
        if (s==Upload) {
            pong_adsp_release_image();
            __atomic_store_n(&received,0,__ATOMIC_RELEASE);
            pong_adsp_state(Off);
        } else if (s==Armed) {
            pong_adsp_release_image();
            pong_adsp_state(Stopped);
        }
        else if (s==Starting || s==Live || s==Checking) pong_adsp_cancel();
        return 0;
    }
    if (!pong_usb_active()) return ENOTCONN;
    if (pong_gpu_state()!=5 || pong_touch_state()!=208) return EAGAIN;
    if (op==1 && (s==Off || s==Upload)) {
        if (!node) {
            int major_number=cdevsw_add(-1,&sink);
            if (major_number<0) return ENXIO;
            node=devfs_make_node(makedev(major_number,0),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0200,"pongadsp");
            if (!node) {
                cdevsw_remove(major_number,&sink);
                return ENXIO;
            }
        }
        if (!image) image=kalloc_data(ADSP_BYTES,Z_WAITOK);
        if (!image) return ENOMEM;
        __atomic_store_n(&received,0,__ATOMIC_RELEASE);
        pong_adsp_state(Upload);
        return 0;
    }
    if (op==2 && s==Upload) {
        if (__atomic_load_n(&received,__ATOMIC_ACQUIRE)!=ADSP_BYTES) return EINVAL;
        static const uint8_t pin[32]=ADSP_SHA256;
        uint8_t digest[32];
        SHA256_CTX sha;
        SHA256_Init(&sha);
        SHA256_Update(&sha,image,ADSP_BYTES);
        SHA256_Final(digest,&sha);
        if (memcmp(pin,digest,32)) return EAUTH;
        pong_adsp_state(Checking);
    } else if (op==3 && s==Armed) {
        pong_adsp_state(Starting);
    } else return EBUSY;
    int rc=pong_adsp_launch(image,op==3);
    if (rc) pong_adsp_state(s);
    return rc;
}
static int control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int val=(int)current();
    int rc=sysctl_handle_int(oidp,&val,0,req);
    if (rc || !req->newptr) return rc;
    if ((unsigned)val>3) return EINVAL;
    if (!take()) return EBUSY;
    __atomic_store_n(&manual,1,__ATOMIC_RELEASE);
    rc=command(val);
    drop();
    return rc;
}
#include "AudioControl.h"
#include "DbgControl.h"
static int battery SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if (!root()) return EPERM;
    char line[384],detail[256]={0};
    unsigned s=current();
    if (s==Upload) strlcpy(detail,"RAM upload",sizeof detail);
    else if (s==Stopped) strlcpy(detail,"stopped",sizeof detail);
    else if (pong_adsp_summary(detail,sizeof detail)) return EAGAIN;
    snprintf(line,sizeof line,"adsp=%u bytes=%u/%u %s",s,
        __atomic_load_n(&received,__ATOMIC_ACQUIRE),ADSP_BYTES,detail);
    return SYSCTL_OUT(req,line,strlen(line)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_adsp,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,control,"I","Pong ADSP 1 arm RAM upload 2 verify and survey 3 start 0 stop polling");
SYSCTL_PROC(_kern,OID_AUTO,pong_battery,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,0,battery,"A","Pong ADSP battery status");

// Optional local provisioning, checked once on the first ready desktop.
// The M1 image still requires an active debug console even with opt-in.
// Based on the Wi-Fi track's vnode ownership checks.
#include <sys/vnode.h>
#include <sys/stat.h>

#define OWNER_DIR "/private/var/root/.pong-adsp"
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

static int owner_file(uint8_t *bytes)
{
    vfs_context_t ctx=vfs_context_kernel();
    vnode_t dir=NULL,file=NULL;
    int rc=vnode_lookup(OWNER_DIR,VNODE_LOOKUP_NOFOLLOW_ANY,&dir,ctx);
    if (rc) return rc;
    off_t size=0;
    rc=check_owner(dir,ctx,1,&size);
    if (!rc) rc=vnode_lookupat(bytes?"adsp.mbn":"auto",VNODE_LOOKUP_NOFOLLOW_ANY|
        VNODE_LOOKUP_NOCROSSMOUNT,&file,ctx,dir);
    vnode_put(dir);
    if (rc) return rc;
    rc=check_owner(file,ctx,0,&size);
    if (!rc && size!=(bytes?ADSP_BYTES:0)) rc=EINVAL;
    if (!rc && bytes) {
        int left=0;
        rc=vn_rdwr(UIO_READ,file,(caddr_t)bytes,ADSP_BYTES,0,UIO_SYSSPACE,0,
            vfs_context_ucred(ctx),&left,vfs_context_proc(ctx));
        if (!rc && left) rc=EINVAL;
    }
    vnode_put(file);
    return rc;
}
static bool manual_control(void)
{
    return __atomic_load_n(&manual,__ATOMIC_ACQUIRE);
}
extern void pong_adsp_sleep(void);
// Off alone cannot distinguish an absent opt-in from a probe still waiting
// for touch. A dispatched boot can also outlive the auto-check thread.
static unsigned autoDone;
void pong_adsp_auto_done(void)
{
    __atomic_store_n(&autoDone,1u,__ATOMIC_RELEASE);
}
bool pong_adsp_auto_settled(void)
{
    if (!__atomic_load_n(&autoDone,__ATOMIC_ACQUIRE)) return false;
    unsigned s=current();
    return s!=Checking && s!=Starting;
}
void pong_adsp_auto_check(void)
{
    for (unsigned i=0;i<300 && !manual_control();i++) {
        if (pong_gpu_state()!=5 || pong_touch_state()!=208 || !pong_usb_active()) {
            pong_adsp_sleep();
            continue;
        }
        if (owner_file(NULL)) break;
        uint8_t *data=kalloc_data(ADSP_BYTES,Z_WAITOK);
        if (!data) break;
        if (owner_file(data) || owner_file(NULL) || !take()) {
            kfree_data(data,ADSP_BYTES);
            break;
        }
        if (current()!=Off || manual_control()) {
            drop();
            kfree_data(data,ADSP_BYTES);
            break;
        }
        image=data;
        __atomic_store_n(&received,ADSP_BYTES,__ATOMIC_RELEASE);
        pong_adsp_state(Upload);
        int rc=command(2);
        if (rc) command(0);
        drop();
        if (rc) break;
        for (unsigned j=0;j<10 && !manual_control() && current()==Checking;j++) pong_adsp_sleep();
        if (!manual_control() && current()==Armed && !owner_file(NULL) && take()) {
            if (!manual_control() && current()==Armed) command(3);
            drop();
        }
        break;
    }
}

#include <sys/codesign.h>
// Match Apple's actual driver host by platform signature and signing ID.
// A name, UID of a daemon account or a client-provided property is insufficient.
bool pong_audio_authorized(void){
    if(root())return true;
    struct proc *p=current_proc();
    if(!p||!csproc_get_platform_binary(p))return false;
    const char *id=csproc_get_identity(p);
    return id && (!strcmp(id,"com.apple.audio.coreaudiod")||
        !strcmp(id,"com.apple.audio.Core-Audio-Driver-Service.helper")||
        !strcmp(id,"com.apple.audio.Core-Audio-Driver-Service"));
}
bool pong_pcm_take(void){return take();}
void pong_pcm_drop(void){drop();}
