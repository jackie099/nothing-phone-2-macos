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

extern unsigned pong_gpu_state(void), pong_touch_state(void);
extern int pong_adsp_launch(const uint8_t *, bool);
extern void pong_adsp_cancel(void);
extern int pong_adsp_summary(char *, unsigned);
extern void pong_battery_pause(unsigned);
extern void pong_battery_limit(unsigned);
extern unsigned pong_battery_limited(void);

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
    if (pong_gpu_state()!=5 || pong_touch_state()!=208) return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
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
    char line[400],detail[320]={0};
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
// For measuring: kern.pong_battery then shows "paused=1" and the charge that is left. Time asleep does not count, a restart ends it too.
static int battery_pause SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int seconds=0,rc=sysctl_handle_int(oidp,&seconds,0,req);
    if (rc || !req->newptr) return rc;
    if (seconds<0 || seconds>3600) return EINVAL;
    pong_battery_pause((unsigned)seconds);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_battery_pause,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_MASKED,
    NULL,0,battery_pause,"I","For so many seconds nothing is taken from the cable, 0 ends that");
// The person at the desktop may set it: it can only make the battery charge less.
static int battery_limit SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int percent=(int)pong_battery_limited(),rc=sysctl_handle_int(oidp,&percent,0,req);
    if (rc || !req->newptr) return rc;
    if (percent && (percent<50 || percent>100)) return EINVAL;
    pong_battery_limit(percent==100?0:(unsigned)percent);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_battery_limit,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED|CTLFLAG_ANYBODY,
    NULL,0,battery_limit,"I","With a cable the battery is charged up to this percentage, 50 to 100; 0 is no limit");

// Optional local provisioning, checked once on the first ready desktop.
// With the opt-in it still waits for an active USB console.
int pong_owner_file(const char *directory,const char *name,void *bytes,uint32_t size);      // OwnerFile.c
static int owner_file(uint8_t *bytes)
{
    return pong_owner_file("/private/var/root/.pong-adsp",bytes?"adsp.mbn":"auto",bytes,bytes?ADSP_BYTES:0);
}
static bool manual_control(void)
{
    return __atomic_load_n(&manual,__ATOMIC_ACQUIRE);
}
extern void pong_adsp_sleep(void), pong_adsp_nap(void);
extern void pong_battery_early(unsigned), pong_battery_never(void);
// The level of the last run, "087\n", kept by the phone's minute job (phone/pong-battery-empty.sh). The disk comes up shortly before macOS's services.
static void early_battery(void)
{
    for (unsigned i=0;i<1200;i++) {
        if (!owner_file(NULL)) {
            uint8_t text[4];
            unsigned percent=0;
            if (pong_owner_file("/private/var/root/.pong-adsp","battery",text,sizeof text)) return;
            for (unsigned j=0;j<3;j++) {
                if (text[j]<'0' || text[j]>'9') return;
                percent=percent*10+text[j]-'0';
            }
            pong_battery_early(percent);
            return;
        }
        pong_adsp_nap();
    }
}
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
    early_battery();
    for (unsigned i=0;i<300 && !manual_control();i++) {
        if (pong_gpu_state()!=5 || pong_touch_state()!=208) {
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
    if (current()!=Starting && current()!=Live) pong_battery_never();     // nobody will ever say how full it really is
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
