// SPDX-License-Identifier: BSD-2-Clause-Patent
// Controls and devices of the sensor DSP link. Everything is root-only and off until asked for.
//   kern.pong_slpi          1 arm the firmware upload, 2 verify and survey, 3 start, 0 stop polling
//   kern.pong_slpi_status   what the link is doing
//   /dev/pongslpi           firmware upload, write only, while armed
//   /dev/pongsns            GLINK packets: one frame per read or write, {u16 channel, u16 0, u32 length} + data
//   /dev/pongsnsmem         the arena shared with the DSP, by pread and pwrite
//   kern.pong_sensors_mode  what the daemon should do: 1 list, 2 accelerometer, 4 rotate, 8 light, 16 proximity,
//                          32 the light goes to macOS for its automatic brightness
//   kern.pong_lux           a reading for macOS in thousandths of a lux (../Light), shown: the last one, -1 before the first
//   kern.pong_kelvin        its colour, to be written before the reading it belongs to (True Tone)
//   kern.pong_sensors, kern.pong_accel, kern.pong_light   lines the daemon publishes, shown with their age
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/errno.h>
#include <sys/conf.h>
#include <sys/fcntl.h>
#include <sys/vnode.h>
#include <sys/uio_internal.h>
#include <miscfs/devfs/devfs.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <libkern/crypto/sha2.h>
#include <kern/kalloc.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <mach/mach_time.h>
#include "SlpiPin.h"
#include "SlpiLink.h"
#include "SlpiRing.h"
#include "../Adsp/PongIpcc.h"

extern unsigned pong_gpu_state(void), pong_touch_state(void);
extern unsigned pong_adsp_current(void);

enum {Firmware, Packets, Memory, Nodes};
#define RX_RING (256u*1024)
#define TX_RING (64u*1024)
static LCK_GRP_DECLARE(slpi_grp,"pong.slpi");
static LCK_MTX_DECLARE(slpi_lock,&slpi_grp);    // rings and the open flag
static LCK_MTX_DECLARE(op_lock,&slpi_grp);      // commands and the upload buffer
static unsigned state_now, received, mode;
static bool opened, sleeping;
static uint8_t *image, *intents, *bounce;
static void *nodes[Nodes];
static struct slpi_ring rx, tx[SlpiChannels];
#define INTENT_BYTES (SLPI_ROUTER_INTENTS*SLPI_RX_MAX+SLPI_RPC_INTENTS*SLPI_RPC_INTENT)

static bool root(void) {return kauth_cred_issuser(kauth_cred_get());}
unsigned slpi_current(void) {return __atomic_load_n(&state_now,__ATOMIC_ACQUIRE);}
void slpi_state(unsigned s)
{
    __atomic_store_n(&state_now,s,__ATOMIC_RELEASE);
    lck_mtx_lock(&slpi_lock);
    wakeup(&rx);
    lck_mtx_unlock(&slpi_lock);
}
// Writers are locked out by the state before a worker reads the image, and the worker is its last user.
void slpi_release_image(void)
{
    if (image) kfree_data(image,SLPI_BYTES);
    image=NULL;
}
uint8_t *slpi_intents(unsigned channel) {return intents+(channel==SlpiRouter?0:SLPI_ROUTER_INTENTS*SLPI_RX_MAX);}

void slpi_received(unsigned channel,const uint8_t *data,uint32_t length)
{
    lck_mtx_lock(&slpi_lock);
    slpi_ring_put(&rx,(uint16_t)channel,data,length);
    if (sleeping) wakeup(&rx);
    lck_mtx_unlock(&slpi_lock);
}
bool slpi_next(unsigned channel,uint8_t *to,uint32_t *length)
{
    struct slpi_frame f;
    lck_mtx_lock(&slpi_lock);
    bool any=slpi_ring_peek(&tx[channel],&f);
    if (any) {
        slpi_ring_look(&tx[channel],sizeof f,to,f.length);
        slpi_ring_pop(&tx[channel],&f);
        *length=f.length;
    }
    lck_mtx_unlock(&slpi_lock);
    return any;
}
bool slpi_client(void) {return __atomic_load_n(&opened,__ATOMIC_RELAXED);}
void slpi_queue_counts(unsigned *waiting,unsigned *dropped)
{
    lck_mtx_lock(&slpi_lock);
    *waiting=rx.used;
    *dropped=rx.dropped;
    lck_mtx_unlock(&slpi_lock);
}

static int dev_open(dev_t dev,int flags,int kind,struct proc *p)
{
#pragma unused(kind,p)
    if (!root()) return EPERM;
    if (minor(dev)==Firmware) {
        if (!(flags&FWRITE) || (flags&FREAD)) return EPERM;
        return slpi_current()==SlpiUpload ? 0 : EBUSY;
    }
    if (slpi_current()!=SlpiLive) return ENXIO;
    if (minor(dev)==Memory) return slpi_arena(0) ? 0 : ENXIO;
    int rc=0;
    lck_mtx_lock(&slpi_lock);
    if (opened) rc=EBUSY;
    else opened=true;
    lck_mtx_unlock(&slpi_lock);
    return rc;
}
static int dev_close(dev_t dev,int flags,int kind,struct proc *p)
{
#pragma unused(flags,kind,p)
    if (minor(dev)==Packets) {
        lck_mtx_lock(&slpi_lock);
        opened=false;
        for (unsigned c=0;c<SlpiChannels;c++) tx[c].head=tx[c].used=0;
        lck_mtx_unlock(&slpi_lock);
    }
    return 0;
}
static int upload(struct uio *u)
{
    int rc=EBUSY;
    lck_mtx_lock(&op_lock);
    if (slpi_current()==SlpiUpload && image) {
        user_ssize_t n=uio_resid(u);
        if (n<0 || (uint64_t)n>SLPI_BYTES-received) rc=EFBIG;
        else if (!(rc=uiomove((char *)image+received,(int)n,u))) received+=(unsigned)n;
    }
    lck_mtx_unlock(&op_lock);
    return rc;
}
static int arena_io(struct uio *u)
{
    if (slpi_current()!=SlpiLive) return ENXIO;
    const uint64_t size=(uint64_t)SLPI_ARENA_PAGES*SLPI_ARENA_PAGE;
    while (uio_resid(u)>0) {
        off_t at=uio_offset(u);
        if (at<0 || (uint64_t)at>=size) return uio_rw(u)==UIO_READ ? 0 : EFBIG;
        unsigned in=(unsigned)(at%SLPI_ARENA_PAGE);
        int n=(int)MIN(uio_resid(u),(user_ssize_t)(SLPI_ARENA_PAGE-in));
        uint8_t *p=slpi_arena((unsigned)(at/SLPI_ARENA_PAGE));
        if (!p) return ENXIO;
        // The DSP does not snoop. Our lines are clean, so this drops them before a read and writes them back after a write.
        if (uio_rw(u)==UIO_READ) slpi_arena_sync(p+in,(unsigned)n);
        int rc=uiomove((const char *)p+in,n,u);
        if (uio_rw(u)==UIO_WRITE) slpi_arena_sync(p+in,(unsigned)n);
        if (rc) return rc;
    }
    return 0;
}
static int dev_read(dev_t dev,struct uio *u,int flag)
{
    if (minor(dev)==Memory) return arena_io(u);
    if (minor(dev)!=Packets) return ENXIO;
    struct slpi_frame f;
    int rc=0;
    lck_mtx_lock(&slpi_lock);
    while (!slpi_ring_peek(&rx,&f)) {
        if (slpi_current()!=SlpiLive) rc=ENXIO;
        else if (flag&IO_NDELAY) rc=EAGAIN;
        else {
            struct timespec wait={0,100*1000*1000};
            sleeping=true;
            rc=msleep(&rx,&slpi_lock,PZERO|PCATCH,"pongsns",&wait);
            sleeping=false;
        }
        if (rc) {
            lck_mtx_unlock(&slpi_lock);
            return rc==EWOULDBLOCK ? (flag&IO_NDELAY ? EAGAIN : 0) : rc;     // 0 bytes: nothing within 100 ms
        }
    }
    if (uio_resid(u)<(user_ssize_t)(sizeof f+f.length)) rc=EMSGSIZE;
    else {
        slpi_ring_look(&rx,0,bounce,(uint32_t)sizeof f+f.length);
        slpi_ring_pop(&rx,&f);
    }
    lck_mtx_unlock(&slpi_lock);
    // One client, one reader: nobody else touches the bounce buffer.
    return rc ? rc : uiomove((const char *)bounce,(int)(sizeof f+f.length),u);
}
static int dev_write(dev_t dev,struct uio *u,int flag)
{
#pragma unused(flag)
    if (!root()) return EPERM;
    if (minor(dev)==Firmware) return upload(u);
    if (minor(dev)==Memory) return arena_io(u);
    struct {struct slpi_frame f; uint8_t data[SLPI_TX_MAX];} *m;
    user_ssize_t n=uio_resid(u);
    if (n<(user_ssize_t)sizeof m->f || n>(user_ssize_t)sizeof *m) return EMSGSIZE;
    m=kalloc_data(sizeof *m,Z_WAITOK);
    if (!m) return ENOMEM;
    int rc=uiomove((char *)m,(int)n,u);
    if (!rc && (m->f.channel>=SlpiChannels || m->f.zero || !m->f.length || m->f.length!=(uint32_t)n-sizeof m->f)) rc=EINVAL;
    if (!rc && slpi_current()!=SlpiLive) rc=ENXIO;
    if (!rc && !slpi_channel_up(m->f.channel)) rc=ENOTCONN;
    if (!rc) {
        lck_mtx_lock(&slpi_lock);
        if (!slpi_ring_put(&tx[m->f.channel],m->f.channel,m->data,m->f.length)) rc=ENOBUFS;
        lck_mtx_unlock(&slpi_lock);
        pong_ipcc_ring(PongIpccSlpi);
    }
    kfree_data(m,sizeof *m);
    return rc;
}
static const struct cdevsw sink={
    .d_open=dev_open, .d_close=dev_close, .d_read=dev_read, .d_write=dev_write,
    .d_ioctl=eno_ioctl, .d_stop=eno_stop, .d_reset=eno_reset, .d_select=eno_select,
    .d_mmap=eno_mmap, .d_strategy=eno_strat, .d_reserved_1=eno_getc, .d_reserved_2=eno_putc
};
static int prepare(void)
{
    static const char *names[Nodes]={"pongslpi","pongsns","pongsnsmem"};
    if (!nodes[0]) {
        int number=cdevsw_add(-1,&sink);
        if (number<0) return ENXIO;
        for (unsigned i=0;i<Nodes;i++) {
            nodes[i]=devfs_make_node(makedev(number,i),DEVFS_CHAR,UID_ROOT,GID_WHEEL,i==Firmware?0200:0600,"%s",names[i]);
            if (nodes[i]) continue;
            while (i--) {devfs_remove(nodes[i]);nodes[i]=NULL;}
            cdevsw_remove(number,&sink);
            return ENXIO;
        }
    }
    // Kept until reboot: the DSP link uses them for as long as it lives.
    if (!intents) intents=kalloc_data(INTENT_BYTES,Z_WAITOK|Z_ZERO);
    if (!bounce) bounce=kalloc_data(sizeof(struct slpi_frame)+SLPI_RX_MAX,Z_WAITOK|Z_ZERO);
    if (!rx.data && (rx.data=kalloc_data(RX_RING,Z_WAITOK|Z_ZERO))) rx.size=RX_RING;
    for (unsigned c=0;c<SlpiChannels;c++)
        if (!tx[c].data && (tx[c].data=kalloc_data(TX_RING,Z_WAITOK|Z_ZERO))) tx[c].size=TX_RING;
    if (!image) image=kalloc_data(SLPI_BYTES,Z_WAITOK);
    return intents && bounce && rx.data && tx[0].data && tx[1].data && image ? 0 : ENOMEM;
}
static int command(unsigned op)
{
    unsigned s=slpi_current();
    if (!op) {
        if (s==SlpiUpload || s==SlpiArmed) {
            slpi_release_image();
            received=0;
            // The survey keeps maps, so an armed attempt is spent. A bare upload is not.
            slpi_state(s==SlpiUpload ? SlpiOff : SlpiStopped);
        } else if (s==SlpiChecking || s==SlpiStarting || s==SlpiLive) slpi_cancel();
        return 0;
    }
    if (pong_gpu_state()!=5 || pong_touch_state()!=208) return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
    if (op==1 && (s==SlpiOff || s==SlpiUpload)) {
        int rc=prepare();
        if (rc) return rc;
        received=0;
        slpi_state(SlpiUpload);
        return 0;
    }
    if (op==2 && s==SlpiUpload) {
        if (received!=SLPI_BYTES) return EINVAL;
        static const uint8_t pin[32]=SLPI_SHA256;
        uint8_t digest[32];
        SHA256_CTX sha;
        SHA256_Init(&sha);
        SHA256_Update(&sha,image,SLPI_BYTES);
        SHA256_Final(digest,&sha);
        if (memcmp(pin,digest,32)) return EAUTH;
        slpi_state(SlpiChecking);
    } else if (op==3 && s==SlpiArmed) {
        // Both links use the APSS hardware lock and the proxy rails while they start. Never overlap them:
        // the ADSP must be live, a state it can only leave for good.
        if (pong_adsp_current()!=5) return EBUSY;
        slpi_state(SlpiStarting);
    } else return EBUSY;
    int rc=slpi_launch(image,op==3);
    if (rc) slpi_state(s);
    return rc;
}
static int control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int val=(int)slpi_current();
    int rc=sysctl_handle_int(oidp,&val,0,req);
    if (rc || !req->newptr) return rc;
    if ((unsigned)val>3) return EINVAL;
    lck_mtx_lock(&op_lock);
    rc=command((unsigned)val);
    lck_mtx_unlock(&op_lock);
    return rc;
}
static int status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    static const char *names[]={"off","upload","checking","armed","starting","live","stopped","failed"};
    if (!root()) return EPERM;
    char line[480],detail[384]={0};
    unsigned s=slpi_current();
    if (s!=SlpiUpload && slpi_summary(detail,sizeof detail)) return EAGAIN;
    snprintf(line,sizeof line,"slpi=%u (%s) bytes=%u/%u client=%u %s",s,names[s],received,SLPI_BYTES,slpi_client(),detail);
    return SYSCTL_OUT(req,line,strlen(line)+1);
}
static int mode_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int val=(int)__atomic_load_n(&mode,__ATOMIC_RELAXED);
    int rc=sysctl_handle_int(oidp,&val,0,req);
    if (rc || !req->newptr) return rc;
    if ((unsigned)val>63) return EINVAL;
    __atomic_store_n(&mode,(unsigned)val,__ATOMIC_RELAXED);
    return 0;
}
static int locked;                                          /* the desktop's owner may hold it as it is; nothing else hangs on this */
static int rotation_lock SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int val=locked, rc=sysctl_handle_int(oidp,&val,0,req);
    if (!rc && req->newptr) {if ((unsigned)val>1) return EINVAL; locked=val;}
    return rc;
}
extern int pong_als_report(unsigned millilux);
static int lux_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    static int last=-1;
    if (!root()) return EPERM;
    int val=__atomic_load_n(&last,__ATOMIC_RELAXED);
    int rc=sysctl_handle_int(oidp,&val,0,req);
    if (rc || !req->newptr) return rc;
    if (val<0) return EINVAL;
    if (!(rc=pong_als_report((unsigned)val))) __atomic_store_n(&last,val,__ATOMIC_RELAXED);
    return rc;
}
extern void pong_als_colour(unsigned kelvin);
static int kelvin_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    static int last;
    if (!root()) return EPERM;
    int val=__atomic_load_n(&last,__ATOMIC_RELAXED);
    int rc=sysctl_handle_int(oidp,&val,0,req);
    if (rc || !req->newptr) return rc;
    if (val<1000 || val>15000) return EINVAL;
    __atomic_store_n(&last,val,__ATOMIC_RELAXED);
    pong_als_colour((unsigned)val);
    return 0;
}
// A line the daemon leaves for everyone else. The age shows whether it is still being refreshed.
static struct board {char text[1000]; uint64_t at;} boards[3];
static int board_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    struct board *b=&boards[arg2];
    if (!root()) return EPERM;
    char line[1040]="none yet";
    lck_mtx_lock(&slpi_lock);
    if (b->at) {
        uint64_t ns;
        absolutetime_to_nanoseconds(mach_absolute_time()-b->at,&ns);
        snprintf(line,sizeof line,"age_ms=%llu %s",ns/1000000,b->text);
    }
    lck_mtx_unlock(&slpi_lock);
    int rc=SYSCTL_OUT(req,line,strlen(line)+1);
    if (rc || !req->newptr) return rc;
    if (!req->newlen || req->newlen>=sizeof b->text) return EINVAL;
    char text[sizeof b->text]={0};
    if ((rc=SYSCTL_IN(req,text,req->newlen))) return rc;
    lck_mtx_lock(&slpi_lock);
    memcpy(b->text,text,sizeof text);
    b->at=mach_absolute_time();
    lck_mtx_unlock(&slpi_lock);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_slpi,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,control,"I","Pong SLPI 1 arm upload 2 verify and survey 3 start 0 stop polling");
SYSCTL_PROC(_kern,OID_AUTO,pong_slpi_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,0,status,"A","Pong SLPI link status");
static int sleeps SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[640];
    int rc=slpi_sleep_stats(text,sizeof text);
    return rc ? rc : SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_dsp_sleep,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,0,sleeps,"A","Pong how long the audio, sensor and compute DSP have slept");
SYSCTL_PROC(_kern,OID_AUTO,pong_sensors_mode,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,mode_control,"I","Pong sensors 1 list 2 accel 4 rotate 8 light 16 proximity 32 brightness");
SYSCTL_PROC(_kern,OID_AUTO,pong_rotation_lock,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,
    NULL,0,rotation_lock,"I","1: the desktop does not turn with the phone");
SYSCTL_PROC(_kern,OID_AUTO,pong_kelvin,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,kelvin_control,"I","Colour of the light for macOS in kelvin, 1000..15000; shown: the last one, 0 before the first");
SYSCTL_PROC(_kern,OID_AUTO,pong_lux,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,lux_control,"I","Pong light sensor reading for macOS, thousandths of a lux");
SYSCTL_PROC(_kern,OID_AUTO,pong_sensors,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,board_control,"A","Pong sensor daemon status");
SYSCTL_PROC(_kern,OID_AUTO,pong_accel,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,1,board_control,"A","Pong accelerometer sample");
SYSCTL_PROC(_kern,OID_AUTO,pong_light,CTLTYPE_STRING|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,2,board_control,"A","Pong light and proximity sample");
