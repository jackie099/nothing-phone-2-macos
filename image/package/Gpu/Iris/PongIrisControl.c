// SPDX-License-Identifier: BSD-2-Clause-Patent
// Root only. One operation at a time, finished when the write returns. The decoder offers itself to programs as soon as the disk with
// /private/var/root/.pong-iris/vpu20_4v.mbn is there (boot argument pong-vt=0: it does not); nothing else happens until asked for.
//   kern.pong_iris          1 bus clocks, command db, SMMU (reads)   2 votes (read requests)   3 video clock block (reads)
//                           4 PLL0 on and off   5 controller power on and off   6 with the core and the SMMU route
//                           7 firmware loaded, started, stopped   8 firmware answers   9 decodes the clip and compares every picture
//                           10 the clip as programs decode it: two at once, a jump, memory mapped and unmapped on the way
//                           11 a damaged copy of the clip next to a sound one
//                           Each one needs all before it to have passed in this boot (else ENOTSUP, and the status names it). Everything is off again when the write returns.
//   kern.pong_iris_status   one line: result, exact phase and register of a stop, what was put back
//   kern.pong_iris_detail   every clock, power switch and vote: before, last seen, verdict; and what the firmware said
//   kern.pong_iris_rate     core clock in MHz: 240 (default), 338, 366
//   kern.pong_iris_debug    which messages the firmware sends, bits: 1 errors 2 fatal 4 medium 8 high 16 low (default 11)
//   kern.pong_iris_stop     1 ends operation 9 early
//   kern.pong_iris_upload   1 take the firmware, 2 take a clip through /dev/pongiris   0 done: check and keep it   3 forget both
//   /dev/pongiris           write only, while kern.pong_iris_upload is 1 or 2
//   kern.pong_vt            1 offers the decoder to VideoToolbox, for programs started from now on; needs the firmware.  0
//                           ends that, and returns when the decoder is off. While it is on and in use, operations answer EBUSY.
//   kern.pong_vt_status     who uses it, frames, times, failures
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/uio_internal.h>
#include <sys/vnode.h>
#include <miscfs/devfs/devfs.h>
#include <libkern/crypto/sha2.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include "PongIris.h"
#include "PongVtHost.h"
int pong_vt_switch(bool on);            // PongVideoToolbox.cpp
void IOSleep(unsigned ms);
kern_return_t thread_terminate(thread_t thread);
extern lck_mtx_t pong_vt_lock;

static LCK_GRP_DECLARE(iris_group,"pong.iris");
static LCK_MTX_DECLARE(iris_lock,&iris_group);
LCK_MTX_DECLARE(pong_vt_lock,&iris_group);      // of PongVtHost.cpp: made here, because kern.pong_vt_status asks for it before the first switch
static struct iris_state video;
static bool serving,operating;          // the decoder belongs to programs; an operation is at work

// ---- Upload ----
enum {Nothing, Firmware, Clip, Kinds};
static const uint32_t room[Kinds]={0,IRIS_FIRMWARE_BYTES,IRIS_CLIP_MOST};
static uint8_t *held[Kinds];
static unsigned taking;
static uint32_t received;
static void *node;
static bool root(void) {return kauth_cred_issuser(kauth_cred_get());}
static void forget(unsigned kind)
{
    if (kind==Firmware) iris_use_firmware(NULL);
    else iris_use_clip(NULL,0);
    if (held[kind]) kfree_data(held[kind],room[kind]);
    held[kind]=NULL;
}
static int node_open(dev_t dev,int flags,int kind,struct proc *p)
{
#pragma unused(dev,kind,p)
    if (!root() || !(flags&FWRITE) || (flags&FREAD)) return EPERM;
    return __atomic_load_n(&taking,__ATOMIC_RELAXED) ? 0 : EBUSY;
}
static int node_close(dev_t dev,int flags,int kind,struct proc *p)
{
#pragma unused(dev,flags,kind,p)
    return 0;
}
static int node_write(dev_t dev,struct uio *u,int flag)
{
#pragma unused(dev,flag)
    int error=EBUSY;
    if (!root()) return EPERM;
    if (!lck_mtx_try_lock(&iris_lock)) return EBUSY;
    if (taking && held[taking]) {
        const user_ssize_t n=uio_resid(u);
        if (n<0 || (uint64_t)n>room[taking]-received) error=EFBIG;
        else if (!(error=uiomove((char *)held[taking]+received,(int)n,u))) received+=(uint32_t)n;
    }
    lck_mtx_unlock(&iris_lock);
    return error;
}
static const struct cdevsw sink={
    .d_open=node_open, .d_close=node_close, .d_read=eno_rdwrt, .d_write=node_write,
    .d_ioctl=eno_ioctl, .d_stop=eno_stop, .d_reset=eno_reset, .d_select=eno_select,
    .d_mmap=eno_mmap, .d_strategy=eno_strat, .d_reserved_1=eno_getc, .d_reserved_2=eno_putc
};
static int upload_begin(unsigned kind)
{
    if (!node) {
        const int number=cdevsw_add(-1,&sink);
        if (number<0) return ENXIO;
        node=devfs_make_node(makedev(number,0),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0200,"pongiris");
        if (!node) {
            cdevsw_remove(number,&sink);
            return ENXIO;
        }
    }
    forget(kind);
    held[kind]=kalloc_data(room[kind],Z_WAITOK|Z_ZERO);
    if (!held[kind]) return ENOMEM;
    received=0;
    __atomic_store_n(&taking,kind,__ATOMIC_RELAXED);
    return 0;
}
static int upload_end(void)
{
    const unsigned kind=taking;
    if (!kind) return 0;
    __atomic_store_n(&taking,Nothing,__ATOMIC_RELAXED);
    if (kind==Firmware) {
        static const uint8_t pin[32]=IRIS_FIRMWARE_SHA256;
        uint8_t digest[32];
        SHA256_CTX sha;
        SHA256_Init(&sha);
        SHA256_Update(&sha,held[kind],IRIS_FIRMWARE_BYTES);
        SHA256_Final(digest,&sha);
        if (received==IRIS_FIRMWARE_BYTES && !memcmp(pin,digest,sizeof pin)) {
            iris_use_firmware(held[kind]);
            return 0;
        }
    } else if (iris_use_clip(held[kind],received)) return 0;
    forget(kind);
    return EAUTH;
}
static int upload_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int value=(int)taking;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>3) return EINVAL;
    if (!lck_mtx_try_lock(&iris_lock)) return EBUSY;
    if (serving) {
        lck_mtx_unlock(&iris_lock);
        return EBUSY;
    }
    if (!value) error=upload_end();
    else if (taking) {                  // an unfinished one is dropped
        const unsigned old=taking;
        __atomic_store_n(&taking,Nothing,__ATOMIC_RELAXED);
        forget(old);
    }
    if (value==3) {
        forget(Firmware);
        forget(Clip);
    } else if (value) error=upload_begin((unsigned)value);
    lck_mtx_unlock(&iris_lock);
    return error;
}

// ---- Operations ----
static int iris_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int value=(int)video.op;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<=0 || !iris_op_known((unsigned)value)) return EINVAL;
    if (!lck_mtx_try_lock(&iris_lock)) return EBUSY;
    if (taking || serving) error=EBUSY;
    else {
        __atomic_store_n(&operating,true,__ATOMIC_RELEASE);
        error=iris_run(&video,(unsigned)value);
        __atomic_store_n(&operating,false,__ATOMIC_RELEASE);
    }
    lck_mtx_unlock(&iris_lock);
    return error;
}
static int iris_text SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1)
    enum {Size=16384};
    if (!root()) return EPERM;
    char *text=kalloc_data(Size,Z_WAITOK|Z_ZERO);
    if (!text) return ENOMEM;
    if (lck_mtx_try_lock(&iris_lock)) {
        if (arg2) iris_detail(&video,text,Size);
        else iris_summary(&video,text,Size);
        lck_mtx_unlock(&iris_lock);
    } else {
        const char *phase=video.phase;      // always a constant string
        snprintf(text,Size,"running, phase=%s pictures=%u",phase ? phase : "?",video.decode.shown);
    }
    int error=SYSCTL_OUT(req,text,strlen(text)+1);
    kfree_data(text,Size);
    return error;
}
static int iris_setting SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    if (!root()) return EPERM;
    int value=(int)iris_get((unsigned)arg2);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    return value>=0 && iris_set((unsigned)arg2,(uint32_t)value) ? 0 : EINVAL;
}
static int iris_end_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int value=0;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value!=1) return EINVAL;
    iris_stop();
    return 0;
}

// ---- Programs. The decoder's thread holds the lock while it works, so nothing above can come in between. ----
struct iris_state *vt_os_decoder(bool take)
{
    if (take && __atomic_load_n(&operating,__ATOMIC_ACQUIRE)) return NULL;
    lck_mtx_lock(&iris_lock);
    if (take && (serving || taking || !held[Firmware])) {
        lck_mtx_unlock(&iris_lock);
        return NULL;
    }
    serving=true;
    return &video;
}
void vt_os_decoder_done(bool off)
{
    if (off) serving=false;
    lck_mtx_unlock(&iris_lock);
}
// For a deep sleep, by its last core: somebody's film, or a test.
bool pong_iris_busy(void);
bool pong_iris_busy(void) {return __atomic_load_n(&serving,__ATOMIC_RELAXED) || __atomic_load_n(&operating,__ATOMIC_RELAXED);}
static int vt_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int value=vt_is_on();
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value!=0 && value!=1) return EINVAL;
    if (value && !vt_is_on()) {
        if (!lck_mtx_try_lock(&iris_lock)) return EBUSY;
        error=!held[Firmware] || taking ? ENOENT : video.spent ? ENXIO : 0;
        lck_mtx_unlock(&iris_lock);
    }
    return error ? error : pong_vt_switch(value);
}
static int vt_text SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[1024];
    if (!root()) return EPERM;
    vt_status(text,sizeof text);
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
// By itself, before the desktop: a program asks VideoToolbox for decoders once, and one that was too early decodes on the processor for as
// long as it runs. The lock screen's film did: 170 % of a core. No hardware is touched before a film.
#define OWN_FOLDER "/private/var/root/.pong-iris"
#define OWN_PAUSE "/private/var/tmp/pong-video.pause"
enum {OwnEvery=250, OwnTries=480};      // ms: two minutes
int pong_owner_file(const char *directory,const char *name,void *bytes,uint32_t size);     // Adsp/OwnerFile.c
void pong_vt_auto_probe(void);
static int own_firmware(void)
{
    static const char name[]="vpu20_4v.mbn";
    int error=pong_owner_file(OWN_FOLDER,name,NULL,IRIS_FIRMWARE_BYTES);
    if (error) return error;
    uint8_t *data=kalloc_data(IRIS_FIRMWARE_BYTES,Z_WAITOK);
    if (!data) return ENOMEM;
    error=pong_owner_file(OWN_FOLDER,name,data,IRIS_FIRMWARE_BYTES);
    lck_mtx_lock(&iris_lock);
    if (!error && (taking || serving || held[Firmware])) error=EBUSY;      // root was faster
    if (!error) {
        held[Firmware]=data;
        data=NULL;
        received=IRIS_FIRMWARE_BYTES;
        __atomic_store_n(&taking,Firmware,__ATOMIC_RELAXED);
        error=upload_end();
    }
    lck_mtx_unlock(&iris_lock);
    if (data) kfree_data(data,IRIS_FIRMWARE_BYTES);
    return error;
}
static void own_start(void *argument,wait_result_t result)
{
#pragma unused(argument,result)
    int error=own_firmware();
    for (unsigned n=0;error==ENOENT && n<OwnTries;n++) {
        IOSleep(OwnEvery);
        error=own_firmware();
    }
    vnode_t pause=NULL;
    if (!error && !vnode_lookup(OWN_PAUSE,VNODE_LOOKUP_NOFOLLOW_ANY,&pause,vfs_context_kernel())) {
        vnode_put(pause);
        error=ECANCELED;
    }
    if (!error) error=pong_vt_switch(true);
    printf("pong-vt: by itself, error %d\n",error);
    thread_terminate(current_thread());
}
void pong_vt_auto_probe(void)
{
    unsigned on=1;
    thread_t thread=NULL;
    PE_parse_boot_argn("pong-vt",&on,sizeof on);
    if (on && kernel_thread_start(own_start,NULL,&thread)==KERN_SUCCESS) thread_deallocate(thread);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_iris,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,iris_control,"I",
    "Pong video decoder 1 look 2 votes 3 clocks 4 PLL0 5 controller 6 core 7 firmware 8 answer 9 decode 10 streams 11 damage");
SYSCTL_PROC(_kern,OID_AUTO,pong_vt,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,vt_control,"I","Pong video decoder for VideoToolbox");
SYSCTL_PROC(_kern,OID_AUTO,pong_vt_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,vt_text,"A","Pong video decoder and its programs");
SYSCTL_PROC(_kern,OID_AUTO,pong_iris_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,iris_text,"A","Pong video decoder result");
SYSCTL_PROC(_kern,OID_AUTO,pong_iris_detail,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,1,iris_text,"A","Pong video decoder registers and messages");
SYSCTL_PROC(_kern,OID_AUTO,pong_iris_rate,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,IrisRate,iris_setting,"I","Pong video decoder clock 240 338 366 MHz");
SYSCTL_PROC(_kern,OID_AUTO,pong_iris_debug,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,IrisDebug,iris_setting,"I","Pong video decoder firmware messages");
SYSCTL_PROC(_kern,OID_AUTO,pong_iris_stop,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,iris_end_control,"I","Pong video decoder 1 ends a decode");
SYSCTL_PROC(_kern,OID_AUTO,pong_iris_upload,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,upload_control,"I",
    "Pong video decoder upload 1 firmware 2 clip 0 done 3 forget");
