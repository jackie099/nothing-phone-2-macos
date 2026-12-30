/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* macOS front end of the transport: the serial device /dev/cu.BLTH.
 *
 * macOS bluetoothd reaches an H4 controller through a BSD serial device (its "POSIX" transport: open, TIOCEXCL, tcgetattr,
 * cfmakeraw, tcsetattr, IOSSIOSPEED, then select + read on one thread and write on another). iPadOS uses the UART.SK kernel
 * control and a Skywalk pipe instead (qbt_transport.c). Pong uses BtPipe.h for session-aware FIFOs;
 * the UART, its speed and the controller's bring-up stay with the board's worker, so the line settings a client sets here are
 * recorded and answered, not applied. */
#include <stdint.h>
#include <stdbool.h>
#include <sys/kauth.h>
#include "BtPipe.h"
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/proc.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <miscfs/devfs/devfs.h>

#define BT_TTY_FIFO 65536u
#define BT_TTY_NAME "cu.BLTH"
/* The ioctls of a 64-bit client (sys/ttycom.h, sys/filio.h, IOKit/serial/ioss.h). */
#define BT_TIOCGETA   0x40487413u
#define BT_TIOCSETA   0x80487414u
#define BT_TIOCSETAW  0x80487415u
#define BT_TIOCSETAF  0x80487416u
#define BT_TIOCEXCL   0x2000740du
#define BT_TIOCNXCL   0x2000740eu
#define BT_TIOCFLUSH  0x80047410u
#define BT_TIOCDRAIN  0x2000745eu
#define BT_TIOCOUTQ   0x40047473u
#define BT_TIOCMGET   0x4004746au
#define BT_TIOCMSET   0x8004746du
#define BT_TIOCMBIS   0x8004746cu
#define BT_TIOCMBIC   0x8004746bu
#define BT_TIOCSDTR   0x20007479u
#define BT_TIOCCDTR   0x20007478u
#define BT_FIONREAD   0x4004667fu
#define BT_FIONBIO    0x8004667eu
#define BT_FIOASYNC   0x8004667du
#define BT_IOSSIOSPEED 0x80085402u
struct bt_termios64 {
    uint64_t iflag,oflag,cflag,lflag;
    uint8_t cc[20];
    uint32_t pad;
    uint64_t ispeed,ospeed;
};
static LCK_GRP_DECLARE(bt_tty_grp,"unixnu.bt.tty");
static LCK_MTX_DECLARE(bt_tty_lock,&bt_tty_grp);
static struct {
    int major;
    void *node;
    bool open,closing,parked,opening,initial,wanted;
    bool mending;            /* the worker is bringing the radio back after a fault */
    bool away;               /* a system sleep: the radio is off, and its client waits for it */
    unsigned early,timeouts,held;
    unsigned session;
    bool rsel_used,wsel_used;
    struct selinfo rsel,wsel;
    struct bt_termios64 termios;
    uint32_t speed;
    uint32_t rx_head,rx_len,tx_head,tx_len;
    uint8_t rx[BT_TTY_FIFO],tx[BT_TTY_FIFO];
    int boot;
    unsigned opens, speeds;
} bt_tty={.major=-1,.boot=ENETDOWN,.speed=3200000};

static void bt_tty_termios_default(void)
{
    memset(&bt_tty.termios,0,sizeof(bt_tty.termios));
    /* The hardware line: 8N1, CREAD, RTS/CTS. */
    bt_tty.termios.cflag=0x300|0x800|0x8000|0x10000|0x20000;
    bt_tty.termios.ispeed=bt_tty.termios.ospeed=bt_tty.speed;
}
static void bt_tty_fifo_put(uint8_t *fifo,uint32_t head,uint32_t *len,const uint8_t *data,uint32_t n)
{
    uint32_t at=(head+*len)%BT_TTY_FIFO,first=MIN(n,BT_TTY_FIFO-at);
    memcpy(fifo+at,data,first);memcpy(fifo,data+first,n-first);
    *len+=n;
}
static void bt_tty_fifo_get(const uint8_t *fifo,uint32_t *head,uint32_t *len,uint8_t *data,uint32_t n)
{
    uint32_t first=MIN(n,BT_TTY_FIFO-*head);
    memcpy(data,fifo+*head,first);memcpy(data+first,fifo,n-first);
    *head=(*head+n)%BT_TTY_FIFO;*len-=n;
}
/* Called with the lock held: readers, then select and kqueue. */
static void bt_tty_wake_readers(void)
{
    wakeup(&bt_tty.rx_len);
    if(bt_tty.rsel_used){bt_tty.rsel_used=false;selwakeup(&bt_tty.rsel);}
}
static void bt_tty_wake_writers(void)
{
    wakeup(&bt_tty.tx_len);
    if(bt_tty.wsel_used){bt_tty.wsel_used=false;selwakeup(&bt_tty.wsel);}
}

/* Complete frames only. POSIX reads and writes can still split packets.
 * Session numbers prevent a close/reopen from splicing two HCI clients. */
unsigned bt_client(void)
{
    lck_mtx_lock(&bt_tty_lock);
    unsigned id=bt_tty.open&&!bt_tty.boot?bt_tty.session:0;
    lck_mtx_unlock(&bt_tty_lock);
    return id;
}
bool bt_give(unsigned id,const uint8_t *data,unsigned n)
{
    lck_mtx_lock(&bt_tty_lock);
    bool live=id && bt_tty.open && !bt_tty.boot && id==bt_tty.session;
    bool room=n<=BT_TTY_FIFO-bt_tty.rx_len;
    if(live && room) {
        bt_tty_fifo_put(bt_tty.rx,bt_tty.rx_head,&bt_tty.rx_len,data,n);
        bt_tty_wake_readers();
    }
    lck_mtx_unlock(&bt_tty_lock);
    return !live || room;
}
unsigned bt_take(unsigned id,uint8_t *data,unsigned max)
{
    lck_mtx_lock(&bt_tty_lock);
    unsigned n=bt_tty.open && id==bt_tty.session && !bt_tty.boot ? MIN(max,bt_tty.tx_len) : 0;
    if(n) {
        bt_tty_fifo_get(bt_tty.tx,&bt_tty.tx_head,&bt_tty.tx_len,data,n);
        bt_tty_wake_writers();
    }
    lck_mtx_unlock(&bt_tty_lock);
    return n;
}
static int bt_tty_open(dev_t dev __unused,int flags __unused,int devtype __unused,struct proc *p __unused)
{
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    lck_mtx_lock(&bt_tty_lock);
    int rc=bt_tty.open||bt_tty.opening?EBUSY:0;
    if(!rc && bt_tty.parked) {
        /* bluetoothd opens this device with its stack mutex held, and its watchdog aborts the process when that mutex
         * stays locked for 20 to 30 s. It also repeats a failed open every 100 ms for 15 s. So before the first bring-up
         * there is nothing to wait for (qbt_power_on holds the daemon back, without the mutex), and a parked radio gets
         * one wait of 2 s for its restart of about 3 s: 17 s in the worst case, and the retries see it come up. */
        if(bt_tty.initial)bt_tty.early++;
        else if(!bt_tty.wanted) {
            struct timespec timeout={2,0};
            bt_tty.opening=bt_tty.wanted=true;
            rc=msleep(&bt_tty.parked,&bt_tty_lock,PZERO|PCATCH,"btcycle",&timeout);
            if(rc==EWOULDBLOCK){bt_tty.timeouts++;rc=0;}
            bt_tty.opening=false;
        }
    }
    if(!rc && bt_tty.boot)rc=ENETDOWN;
    if(!rc) {
        if(!++bt_tty.session)++bt_tty.session;
        bt_tty.opens++;
        bt_tty.open=true;
        bt_tty_termios_default();
    }
    lck_mtx_unlock(&bt_tty_lock);
    if(!rc)bt_ring();
    return rc;
}
static int bt_tty_close(dev_t dev __unused,int flags __unused,int devtype __unused,struct proc *p __unused)
{
    lck_mtx_lock(&bt_tty_lock);
    bt_tty.closing=true;
    bt_tty_wake_readers();bt_tty_wake_writers();
    bzero(bt_tty.rx,sizeof(bt_tty.rx));bzero(bt_tty.tx,sizeof(bt_tty.tx));
    bt_tty.open=bt_tty.closing=bt_tty.away=false;
    bt_tty.rx_head=bt_tty.rx_len=bt_tty.tx_head=bt_tty.tx_len=0;
    lck_mtx_unlock(&bt_tty_lock);
    bt_ring();
    return 0;
}
/* Called with the lock held. 0 while I/O may go on, EAGAIN while the controller starts. */
static int bt_tty_io_status(void)
{
    if(!bt_tty.open || bt_tty.closing) return ENXIO;
    return bt_tty.boot<0?EAGAIN:bt_tty.boot?EIO:0;
}
static int bt_tty_read(dev_t dev __unused,struct uio *uio,int ioflag)
{
    uint8_t chunk[512];
    int error=0;
    lck_mtx_lock(&bt_tty_lock);
    while(!bt_tty.rx_len && uio_resid(uio)>0) {
        error=bt_tty_io_status();
        if(error && error!=EAGAIN) break;
        if(ioflag&IO_NDELAY){error=EAGAIN;break;}
        error=msleep(&bt_tty.rx_len,&bt_tty_lock,PZERO|PCATCH,"btread",NULL);
        if(error) break;
    }
    if(error){lck_mtx_unlock(&bt_tty_lock);return error;}

    while(bt_tty.rx_len && uio_resid(uio)>0) {
        uint32_t n=(uint32_t)MIN((user_ssize_t)MIN(bt_tty.rx_len,sizeof(chunk)),uio_resid(uio));
        bt_tty_fifo_get(bt_tty.rx,&bt_tty.rx_head,&bt_tty.rx_len,chunk,n);

        lck_mtx_unlock(&bt_tty_lock);
        error=uiomove((const char *)chunk,(int)n,uio);
        lck_mtx_lock(&bt_tty_lock);
        if(error) break;
    }
    lck_mtx_unlock(&bt_tty_lock);
    return error;
}
static int bt_tty_write(dev_t dev __unused,struct uio *uio,int ioflag)
{
    uint8_t chunk[512];
    int error=0;
    while(uio_resid(uio)>0 && !error) {
        uint32_t n=(uint32_t)MIN((user_ssize_t)sizeof(chunk),uio_resid(uio));
        lck_mtx_lock(&bt_tty_lock);
        /* Whole chunks only, so a failed wait leaves the client's data untouched. */
        while(!bt_tty.away && !(error=bt_tty_io_status()) && n>BT_TTY_FIFO-bt_tty.tx_len) {
            if(ioflag&IO_NDELAY){error=EAGAIN;break;}
            error=msleep(&bt_tty.tx_len,&bt_tty_lock,PZERO|PCATCH,"btwrite",NULL);
            if(error) break;
        }
        lck_mtx_unlock(&bt_tty_lock);
        if(error) break;
        error=uiomove((char *)chunk,(int)n,uio);
        if(error) break;
        lck_mtx_lock(&bt_tty_lock);
        const bool off=bt_tty.away;   /* a radio that is off hears nothing */
        error=off?0:bt_tty_io_status();
        /* This device has one writer (the daemon's HCI thread); another writer that took the room is reported, not interleaved. */
        if(!off && !error && n>BT_TTY_FIFO-bt_tty.tx_len) error=EIO;
        if(!off && !error) bt_tty_fifo_put(bt_tty.tx,bt_tty.tx_head,&bt_tty.tx_len,chunk,n);
        lck_mtx_unlock(&bt_tty_lock);
        bt_ring();
    }
    return error;
}
static int bt_tty_select(dev_t dev __unused,int which,void *wql,struct proc *p)
{
    int ready=0;
    lck_mtx_lock(&bt_tty_lock);
    int status=bt_tty_io_status();
    if(which==FREAD) {
        if(bt_tty.rx_len || (status && status!=EAGAIN)) ready=1;
        else {bt_tty.rsel_used=true;selrecord(p,&bt_tty.rsel,wql);}
    } else if(which==FWRITE) {
        if(bt_tty.tx_len<BT_TTY_FIFO || (status && status!=EAGAIN)) ready=1;
        else {bt_tty.wsel_used=true;selrecord(p,&bt_tty.wsel,wql);}
    }
    lck_mtx_unlock(&bt_tty_lock);
    return ready;
}
static int bt_tty_ioctl(dev_t dev __unused,u_long cmd,caddr_t data,int fflag __unused,struct proc *p __unused)
{
    int error=0;
    lck_mtx_lock(&bt_tty_lock);
    switch((uint32_t)cmd) {
    case BT_TIOCGETA:
        memcpy(data,&bt_tty.termios,sizeof(bt_tty.termios));break;
    case BT_TIOCSETA: case BT_TIOCSETAW: case BT_TIOCSETAF:
        /* Recorded for the next TIOCGETA. The line is fixed at 8N1 with RTS/CTS at the speed of the bring-up. */
        memcpy(&bt_tty.termios,data,sizeof(bt_tty.termios));break;
    case BT_IOSSIOSPEED: {
        uint64_t speed;memcpy(&speed,data,sizeof(speed));
        bt_tty.termios.ispeed=bt_tty.termios.ospeed=speed;
        bt_tty.speeds++;
        break;
    }
    case BT_TIOCFLUSH: {
        int what;memcpy(&what,data,sizeof(what));
        if(!what || (what&FREAD)) bt_tty.rx_head=bt_tty.rx_len=0;
        break;
    }
    case BT_TIOCOUTQ: {int n=(int)bt_tty.tx_len;memcpy(data,&n,sizeof(n));break;}
    case BT_FIONREAD: {int n=(int)bt_tty.rx_len;memcpy(data,&n,sizeof(n));break;}
    case BT_TIOCMGET: {int lines=0x002|0x004|0x020|0x040|0x100;memcpy(data,&lines,sizeof(lines));break;}  /* DTR RTS CTS CAR DSR */
    case BT_TIOCDRAIN: {
        struct timespec timeout={1,0};
        while(bt_tty.tx_len && !error && !bt_tty_io_status())error=msleep(&bt_tty.tx_len,&bt_tty_lock,PZERO|PCATCH,"btdrain",&timeout);
        if(error==EWOULDBLOCK) error=0;
        break;
    }
    case BT_TIOCEXCL: case BT_TIOCNXCL: case BT_TIOCMSET: case BT_TIOCMBIS: case BT_TIOCMBIC: case BT_TIOCSDTR: case BT_TIOCCDTR:
    case BT_FIONBIO: case BT_FIOASYNC:
        break;
    default:
        error=ENOTTY;
    }
    lck_mtx_unlock(&bt_tty_lock);
    return error;
}
static const struct cdevsw bt_tty_cdevsw={
    .d_open=bt_tty_open,.d_close=bt_tty_close,.d_read=bt_tty_read,.d_write=bt_tty_write,.d_ioctl=bt_tty_ioctl,
    .d_stop=eno_stop,.d_reset=eno_reset,.d_ttys=NULL,.d_select=bt_tty_select,.d_mmap=eno_mmap,.d_strategy=eno_strat,
    .d_reserved_1=eno_getc,.d_reserved_2=eno_putc,.d_type=0,
};
/* devfs takes nodes once it is ready; the board's worker can start before that. */
static bool bt_tty_make_node(void)
{
    lck_mtx_lock(&bt_tty_lock);
    if(bt_tty.major<0) {
        bt_tty.major=cdevsw_add(-1,&bt_tty_cdevsw);
        if(bt_tty.major>=0)(void)cdevsw_setkqueueok(bt_tty.major,&bt_tty_cdevsw,0);
    }
    if(bt_tty.major>=0 && !bt_tty.node)
        bt_tty.node=devfs_make_node(makedev(bt_tty.major,0),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0600,BT_TTY_NAME);
    bool made=bt_tty.node!=NULL;
    lck_mtx_unlock(&bt_tty_lock);
    return made;
}

/* The device stays registered when powered off. Only the first open
 * can request another cycle. Recheck the opener race under the tty lock. */
bool bt_prepare(void)
{
    if(!bt_tty_make_node())return false;
    lck_mtx_lock(&bt_tty_lock);
    if(bt_tty.boot && !bt_tty.open)bt_tty.initial=bt_tty.parked=true;
    lck_mtx_unlock(&bt_tty_lock);
    return true;
}
void bt_unprepare(void)
{
    lck_mtx_lock(&bt_tty_lock);
    if(bt_tty.initial) {
        bt_tty.initial=bt_tty.parked=false;
        wakeup(&bt_tty.parked);
    }
    lck_mtx_unlock(&bt_tty_lock);
}
bool bt_park(void)
{
    lck_mtx_lock(&bt_tty_lock);
    bool park=!bt_tty.open && !bt_tty.opening && !bt_tty.boot;
    if(park){bt_tty.parked=true;bt_tty.wanted=false;bt_tty.boot=ENETDOWN;}
    lck_mtx_unlock(&bt_tty_lock);
    return park;
}
bool bt_needed(void)
{
    lck_mtx_lock(&bt_tty_lock);
    bool result=bt_tty.parked && bt_tty.wanted;
    lck_mtx_unlock(&bt_tty_lock);
    return result;
}
/* After a fault: standby again, once the client that saw the EIO has closed the device. */
bool bt_rearm(void)
{
    lck_mtx_lock(&bt_tty_lock);
    bool ready=bt_tty.boot && !bt_tty.open && !bt_tty.opening;
    if(ready){bt_tty.parked=true;bt_tty.initial=bt_tty.wanted=false;bt_tty.boot=ENETDOWN;}
    lck_mtx_unlock(&bt_tty_lock);
    return ready;
}
/* A system sleep. The client keeps the device open. Once the radio is back it reads the one event that tells it to begin anew: Hardware Error, as after
 * any restart of a controller (OPPO-Pad-Mini-macOS-Release bt_hw_recover). With EIO bluetoothd did nothing until its own watchdog ended it after a minute.
 * False: there is no client, the radio is in standby now. */
bool bt_pause(void)
{
    lck_mtx_lock(&bt_tty_lock);
    const bool client=bt_tty.open;
    bt_tty.boot=client?-1:ENETDOWN; bt_tty.away=client;
    bt_tty.parked=!client; bt_tty.initial=bt_tty.wanted=false;
    bt_tty.rx_head=bt_tty.rx_len=bt_tty.tx_head=bt_tty.tx_len=0;
    bzero(bt_tty.rx,sizeof(bt_tty.rx));bzero(bt_tty.tx,sizeof(bt_tty.tx));
    bt_tty_wake_writers();
    lck_mtx_unlock(&bt_tty_lock);
    return client;
}
int bt_online(void)
{
    static const uint8_t anew[4]={4,0x10,1,1};
    if(!bt_tty_make_node())return ENXIO;
    lck_mtx_lock(&bt_tty_lock);
    if(bt_tty.away) {
        bt_tty.away=false;
        bt_tty_fifo_put(bt_tty.rx,bt_tty.rx_head,&bt_tty.rx_len,anew,sizeof(anew));
        bt_tty_wake_readers();
    }
    bt_tty.boot=0; bt_tty.initial=bt_tty.parked=bt_tty.wanted=false; wakeup(&bt_tty.parked);
    lck_mtx_unlock(&bt_tty_lock);
    return 0;
}
void bt_offline(int error)
{
    lck_mtx_lock(&bt_tty_lock);
    bt_tty.boot=error?error:ENETDOWN; bt_tty.initial=bt_tty.wanted=bt_tty.mending=false;
    bt_tty.parked=bt_tty.away=false; wakeup(&bt_tty.parked);
    bt_tty.rx_head=bt_tty.rx_len=bt_tty.tx_head=bt_tty.tx_len=0;
    bzero(bt_tty.rx,sizeof(bt_tty.rx));bzero(bt_tty.tx,sizeof(bt_tty.tx));
    bt_tty_wake_readers();bt_tty_wake_writers();
    lck_mtx_unlock(&bt_tty_lock);
}
/* From a fault until the radio can be opened again. */
void bt_mending(bool on)
{
    lck_mtx_lock(&bt_tty_lock);
    bt_tty.mending=on;
    if(!on)wakeup(&bt_tty.parked);
    lck_mtx_unlock(&bt_tty_lock);
}
/* bluetoothd asks BlueTool once to start the controller, and stays without Bluetooth when that fails. BlueTool gives up
 * after 5 s of ENETDOWN, but the radio is a minute or two behind the daemon at boot, and up to two minutes behind it when
 * Wi-Fi, which shares the chip, starts again. So its question waits here while the radio is on its way: nobody holds a
 * lock meanwhile. Only BlueTool: every other reader, `sysctl -a` for one, gets the answer of the moment. */
#define BT_HOLD_SECONDS 240
static void bt_hold(void)
{
    char name[32]="";
    proc_selfname(name,sizeof(name));
    if(strcmp(name,"BlueTool") || !kauth_cred_issuser(kauth_cred_get()))return;
    uint64_t end=mach_absolute_time(),step=0;
    nanoseconds_to_absolutetime((uint64_t)BT_HOLD_SECONDS*NSEC_PER_SEC,&step);
    end+=step;
    while(bt_tty.boot && ((bt_tty.parked && bt_tty.initial) || bt_tty.mending) && mach_absolute_time()<end) {
        struct timespec second={1,0};
        bt_tty.held++;
        int rc=msleep(&bt_tty.parked,&bt_tty_lock,PZERO|PCATCH,"btcoming",&second);
        if(rc && rc!=EWOULDBLOCK)break;
    }
}
static int bt_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1)
    lck_mtx_lock(&bt_tty_lock);
    if(arg2 && req->oldptr)bt_hold();
    /* qbt_boot is the physical state. qbt_power_on answers BlueTool's init script: 0 lets bluetoothd go on to the open,
     * which a standby radio needs as its wake-up. In every other case it is ENETDOWN, the one code BlueTool polls for 5 s;
     * bluetoothd then asks again, without its stack mutex. Neither read can turn the radio on. */
    int value=bt_tty.boot;
    if(arg2 && value)value=bt_tty.parked && !bt_tty.initial && !bt_tty.wanted?0:ENETDOWN;
    lck_mtx_unlock(&bt_tty_lock);
    return SYSCTL_OUT(req,&value,sizeof(value));
}
SYSCTL_PROC(_kern,OID_AUTO,qbt_boot,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,bt_status,"I","BT startup result");
SYSCTL_PROC(_kern,OID_AUTO,qbt_power_on,CTLTYPE_INT|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,1,bt_status,"I","BT availability");
static char fw_label[]="WCN6855 hp21 GF";
SYSCTL_STRING(_kern,OID_AUTO,qbt_firmware,CTLFLAG_RD|CTLFLAG_LOCKED,fw_label,sizeof(fw_label),"Controller family");
static int bt_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    char line[512];
    lck_mtx_lock(&bt_tty_lock);
    unsigned opens=bt_tty.opens,speeds=bt_tty.speeds,live=bt_tty.open;
    unsigned initial=bt_tty.initial,early=bt_tty.early,timeouts=bt_tty.timeouts,held=bt_tty.held;
    lck_mtx_unlock(&bt_tty_lock);
    snprintf(line,sizeof(line),"overlay=%u live=%u opens=%u speeds=%u commands=%u events=%u aclTx=%u aclRx=%u "
        "scanOn=%u advEvents=%u inquiry=%u results=%u complete=%u errors=%u lastOp=%x failedOp=%x status=%u "
        "wake=%u paced=%u rc=%u initial=%u early=%u openTimeouts=%u advEarly=%u faults=%u held=%u",pong_bt_metric(0),live,opens,speeds,
        pong_bt_metric(1),pong_bt_metric(2),pong_bt_metric(3),pong_bt_metric(4),
        pong_bt_metric(5),pong_bt_metric(6),pong_bt_metric(7),pong_bt_metric(8),
        pong_bt_metric(9),pong_bt_metric(10),pong_bt_metric(11),pong_bt_metric(12),
        pong_bt_metric(13),pong_bt_metric(14),pong_bt_metric(15),pong_bt_metric(16),initial,early,timeouts,
        pong_bt_metric(17),pong_bt_metric(18),held);
    return SYSCTL_OUT(req,line,strlen(line)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_bt_stats,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,bt_stats,"A","Aggregate HCI counts");
static int bt_irq SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    int value=bt_irq_allow(-1);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if(error || !req->newptr)return error;
    return value<0 || value>1?EINVAL:bt_irq_allow(value);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_bt_irq,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,bt_irq,"I","Bluetooth UART: 1 interrupt 0 poll");
static int bt_irq_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    char line[192];
    bt_irq_text(line,sizeof(line));
    return SYSCTL_OUT(req,line,strlen(line)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_bt_irq_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,bt_irq_status,"A","Bluetooth UART interrupt");
/* Times, opcodes, HCI handles and status codes only. See BtStream.h. */
static int bt_trace SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if(!kauth_cred_issuser(kauth_cred_get()))return EPERM;
    if(req->oldptr==USER_ADDR_NULL)return SYSCTL_OUT(req,NULL,BT_TRACE_ROWS*BT_TRACE_LINE+1);
    char line[BT_TRACE_LINE];
    unsigned head=pong_bt_trace_head();
    int rc=0;
    for(unsigned i=0;i<BT_TRACE_ROWS && !rc;i++) {
        unsigned n=pong_bt_trace_line(head+i,line,sizeof(line));
        if(n)rc=SYSCTL_OUT(req,line,n);
    }
    return rc?rc:SYSCTL_OUT(req,"",1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_bt_trace,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,bt_trace,"A","Last HCI advertising, link and error codes");
