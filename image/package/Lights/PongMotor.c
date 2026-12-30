// SPDX-License-Identifier: BSD-2-Clause-Patent
// The vibration motor: an Awinic AW86927 on QUP2 SE3 (0x88c000, GPIO 68/69), address 0x5a, reset GPIO 99. Untouched until somebody writes
// kern.pong_haptic, a time in milliseconds. The chip plays by itself: one period of a sine at the motor's resonance (170.5 Hz, measured by
// the boot loader: haptic.uefi_f0) lies in its memory and is repeated as often as the time needs, so nothing here has to end it.
// It is driven from the battery directly, without the chip's 9 V booster that Android uses. Registers as in Linux' aw86927 driver.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include <mach/vm_types.h>
#include "GeniI2c.h"
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern void IODelay(unsigned microseconds);
extern void IOSleep(unsigned milliseconds);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         /* nonzero: the bus refused it, and the kernel goes on */
extern int pong_gpu_st32(uintptr_t,uint32_t);

enum {Engine=0x0088c000,Gcc=0x00100000,BusPins=0x0f144000,ResetPins=0x0f160000,PageBytes=0x4000,GccBytes=0xa0000};
enum {Vote=0x62010,Shared=0xf,Bluetooth=1<<9,Motor=1<<7,Root=0x2e3b0,Branch=0x2e3a8,Off=1u<<31};      /* Shared: the whole block's clocks */
enum {Reset=0x3000,OutputPin=0x200,BusPin=1<<2|3};                       /* GPIO 99 in its page; function qup18, pull-up, 2 mA */
enum {Address=0x5a,ChipId=0x9270};
enum {Play=0x06,Gain=0x07,PlayMode=0x08,GoStop=0x09,Wave=0x0a,Loops=0x12,State=0x3f,RamAt=0x40,RamData=0x42,Control=0x45,Id=0x57,Lock=0x5b};
enum {Ram=0x800,Head=5,Period=140,PeriodUs=5833,Waves=8,LoopsMost=15,MsMost=600};
static const int8_t quarter[Period/4+1]={0,4,8,11,15,19,22,26,30,33,36,40,43,46,49,52,55,58,61,63,66,68,70,72,74,76,77,79,80,81,82,83,83,84,84,84};
static LCK_GRP_DECLARE(motor_group,"pong motor");
static LCK_MTX_DECLARE(motor_lock,&motor_group);
static struct {uintptr_t engine,gcc,bus,reset; GeniI2c i2c; bool ready,bad; unsigned id,plays,at; int error,ms,strength;} m={.strength=100};

static uint32_t rd(uintptr_t at) {uint32_t v=~0u; if (m.bad || pong_gpu_ld32(at,&v)) m.bad=true; return v;}
static void wr(uintptr_t at,uint32_t v) {if (!m.bad && pong_gpu_st32(at,v)) m.bad=true;}
static uint32_t engine_rd(void *c,uint32_t at) {return rd(*(uintptr_t *)c+at);}
static void engine_wr(void *c,uint32_t at,uint32_t v) {wr(*(uintptr_t *)c+at,v);}
static bool finished(int result)
{
    for (unsigned phase=0;phase<3 && !result;phase++) {
        for (unsigned n=0;n<250 && !result && !m.bad;n++) {IODelay(10); result=geni_i2c_poll(&m.i2c);}
        if (!result && geni_i2c_timeout(&m.i2c)!=GeniPending) return false;
    }
    return result==GeniDone && !m.bad;
}
static bool put(uint8_t reg,uint8_t value) {return !geni_i2c_start_write(&m.i2c,reg,value) && finished(0);}
static bool get(uint8_t reg,uint8_t *value)
{
    if (geni_i2c_start_read(&m.i2c,reg) || !finished(0)) return false;
    *value=m.i2c.data;
    return true;
}
static bool field(uint8_t reg,uint8_t mask,uint8_t value)
{
    uint8_t old;
    return get(reg,&old) && ((old&mask)==value || put(reg,(uint8_t)((old&~mask)|value)));
}
static void pin(uintptr_t at,uint32_t config)               /* bit 11: other processors have a say; bit 12 claims the pin */
{
    const uint32_t old=rd(at);
    wr(at,(old&~0x3ffu)|config|(old&1u<<11 ? 1u<<12 : 0));
}
/* The clocks are on only while there is something to say to the chip. The block's common ones are Bluetooth's too: it switches them on and
 * off with its own, so they stay as long as that one is on. */
static bool clocks(bool on)
{
    const uint32_t votes=rd(m.gcc+Vote);
    if (!on) {wr(m.gcc+Vote,votes&~(votes&Bluetooth ? Motor : Motor|Shared)); return !m.bad;}
    wr(m.gcc+Vote,votes|Motor|Shared);
    for (unsigned n=0;n<100 && rd(m.gcc+Branch)&Off;n++) IODelay(20);
    return !(rd(m.gcc+Branch)&Off) && !m.bad;
}
static bool map(void)
{
    if (!m.engine) m.engine=ml_io_map(Engine,PageBytes);
    if (!m.gcc) m.gcc=ml_io_map(Gcc,GccBytes);
    if (!m.bus) m.bus=ml_io_map(BusPins,PageBytes);
    if (!m.reset) m.reset=ml_io_map(ResetPins,PageBytes);
    return m.engine && m.gcc && m.bus && m.reset;
}
static bool open_engine(void)
{
    if (rd(m.engine+0x40)&3 || (rd(m.engine+GENI_FW_REVISION)>>8&255)!=GENI_PROTO_I2C) return false;
    unsigned level=0;                                       /* the speed step that is the crystal's 19.2 MHz */
    for (;level<8;level++) {const uint32_t c=rd(m.gcc+Root+0x1c+4*level); if (!(c>>8&7) && !(c>>12&3) && (c&31)<=1) break;}
    if (level==8 || m.bad) return false;
    pin(m.bus,BusPin); pin(m.bus+0x1000,BusPin);
    wr(m.engine+0x28,rd(m.engine+0x28)|0x7f); wr(m.engine+0xe30,rd(m.engine+0xe30)|15);
    wr(m.engine+0x24,0x7f); wr(m.engine+0x20,1); wr(m.engine+0xe18,0); wr(m.engine+0x7c,level);
    wr(m.engine+GENI_CLK_CFG,0x21); wr(m.engine+GENI_SCL_COUNTERS,5u<<20|11u<<10|22);           /* 400 kHz */
    const GeniIo io={engine_rd,engine_wr,&m.engine};
    uint32_t config;
    return !geni_i2c_prepare(&m.i2c,&io,Address,&config) && !m.bad;
}
static bool idle(void)
{
    uint8_t state=1;
    for (unsigned n=0;n<100;n++) {if (!get(State,&state)) return false; if (!(state&15)) return true; IOSleep(3);}
    return false;
}
static bool start_chip(void)
{
    static const uint8_t setup[][3]={                       /* register, bits, value */
        {0x46,0x61,0x01},                                   /* samples at 24 kHz, the gain register counts */
        {Lock,0xff,0x7d},{0x70,0xff,0x0f},{0x71,0x80,0x80},{0x74,0x80,0x80},{0x75,0x10,0},{0x72,0xf0,0x60},{Lock,0xff,0},
        {0x18,0x40,0},{0x1c,0xff,0x58},{0x21,0xff,8},{0x24,0xff,0x62},      /* braking at the end */
        {0x4e,0x07,4},{0x48,0x80,0},{0x4a,0xff,0xbf},{0x4b,0xff,0x32},      /* protection of the bridge */
        {Play,0xff,0x50},{PlayMode,0x13,0},{0x4c,0x40,0}};                  /* no booster, waves out of the memory */
    uint8_t high=0,low=0,bytes[8]={RamData};
    m.at=1;
    if (!open_engine()) return false;
    m.at=2;
    wr(m.reset+Reset+4,0); pin(m.reset+Reset,OutputPin); IOSleep(2);
    wr(m.reset+Reset+4,2); IOSleep(9);
    if (!get(Id,&high) || !get(Id+1,&low)) return false;
    m.at=3; m.id=(unsigned)high<<8|low;
    if (m.id!=ChipId) return false;
    m.at=4;
    for (unsigned i=0;i<sizeof setup/sizeof *setup;i++) if (!field(setup[i][0],setup[i][1],setup[i][2])) return false;
    m.at=5;                                                 /* the memory: version, first and last address, samples */
    if (!idle() || !field(Control,4,4)) return false;
    IOSleep(1);
    if (!put(0x2d,Ram>>8) || !put(0x2e,Ram&255) || !put(RamAt,Ram>>8) || !put(RamAt+1,Ram&255)) return false;
    const uint8_t head[Head]={1,(Ram+Head)>>8,(Ram+Head)&255,(Ram+Head+Period-1)>>8,(Ram+Head+Period-1)&255};
    for (unsigned i=0,n=1;i<Head+Period;i++) {
        const unsigned k=(i-Head)%(Period/2),half=k<=Period/4 ? k : Period/2-k;
        const int8_t v=i<Head ? (int8_t)head[i] : i-Head<Period/2 ? quarter[half] : (int8_t)-quarter[half];
        bytes[n++]=(uint8_t)v;
        if (n==sizeof bytes || i==Head+Period-1) {
            if (geni_i2c_start_write_bytes(&m.i2c,bytes,n) || !finished(0)) return false;
            n=1;
        }
    }
    m.at=6;                                                 /* one sample back: is it really there? */
    if (!put(RamAt,Ram>>8) || !put(RamAt+1,(Ram+Head+Period/4)&255) || !get(RamData,&low) || low!=84) return false;
    m.at=0;
    return field(Control,4,0);
}
static bool play(unsigned ms)
{
    unsigned periods=(ms*1000+PeriodUs/2)/PeriodUs;
    if (!periods) periods=1;
    if (!put(GoStop,2) || !idle()) return false;            /* what still plays */
    for (unsigned i=0;i<Waves;i+=2) {
        unsigned loops[2];
        for (unsigned k=0;k<2;k++) {
            loops[k]=periods<LoopsMost ? periods : LoopsMost;
            periods-=loops[k];
            if (!put((uint8_t)(Wave+i+k),loops[k]!=0)) return false;       /* wave 1, or the end */
        }
        if (!put((uint8_t)(Loops+i/2),(uint8_t)((loops[0] ? loops[0]-1 : 0)<<4|(loops[1] ? loops[1]-1 : 0)))) return false;
    }
    return put(Gain,(uint8_t)(m.strength*0x80/100)) && put(GoStop,1);
}
static int motor_play SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int ms=m.ms,error=sysctl_handle_int(oidp,&ms,0,req);
    if (error || !req->newptr) return error;
    if (ms<0 || ms>MsMost) return EINVAL;
    lck_mtx_lock(&motor_lock);
    if (!map()) error=ENOMEM;
    for (int tries=0;tries<2 && !error && (ms || m.ready);tries++) {        /* after a bus error the chip is started anew */
        m.bad=false;
        bool done=clocks(true) && (m.ready || (m.ready=start_chip())) && (ms ? play((unsigned)ms) : put(GoStop,2));
        done=clocks(false) && done;
        if (done) {m.ms=ms; m.plays+=ms!=0; break;}
        m.ready=false;
        if (tries) error=EIO;
    }
    m.error=error;
    lck_mtx_unlock(&motor_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_haptic,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,NULL,0,motor_play,"I","Vibrate for that many milliseconds, 1..600; 0 stops");

static int motor_strength SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int percent=m.strength,error=sysctl_handle_int(oidp,&percent,0,req);
    if (error || !req->newptr) return error;
    if (percent<0 || percent>100) return EINVAL;
    m.strength=percent;
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_haptic_strength,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,motor_strength,"I","Strength of the vibration motor, 0..100");

static int motor_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[160];
    lck_mtx_lock(&motor_lock);
    const int n=scnprintf(text,sizeof text,"%s, %u times; chip %#x, step %u, last error %d; bus error %u status %#x",m.ready ? "ready" : m.at ? "stopped" : "untouched",
        m.plays,m.id,m.at,m.error,m.i2c.error,m.i2c.error_status);
    lck_mtx_unlock(&motor_lock);
    return SYSCTL_OUT(req,text,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_haptic_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,motor_status,"A","The vibration motor's chip (read only)");
