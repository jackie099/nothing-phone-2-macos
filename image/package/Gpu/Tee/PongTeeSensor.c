/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * What the fingerprint sensor needs outside the secure world: its supply, PM8350C L9C at 3.304 V as in the Linux driver (stock asks for
 * 3300 mV, the rail has steps of 8 mV; on this phone nothing else hangs on it), the reset line GPIO 41 (low = reset) and a look at the
 * interrupt line GPIO 40. Both lie in one 16 KB page, GPIO 40 to 43. The sensor's SPI lines 28 to 31 belong to TrustZone: even reading
 * their registers resets the phone, and no address here can reach them.
 * A vote is one command per transaction through a free active slot, under the lease all our drivers share; every staged word is read
 * back and the slot is left as it was found, as in PongCameraCore.c. */
#include <stdbool.h>
#include <stdint.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <mach/vm_types.h>
#include "PongTeeSensor.h"
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern void IODelay(unsigned microseconds);
extern void IOSleep(unsigned milliseconds);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         /* nonzero: the bus refused it, and the kernel goes on */
extern int pong_gpu_st32(uintptr_t,uint32_t);
extern bool pong_adsp_take_tcs(void);
extern void pong_adsp_drop_tcs(void);

enum {Pins=0x0f128000,PinReset=0x1000,PinInt=0,PageBytes=0x4000,Rsc=0x17a20000,RscBytes=0x4000,Db=0x80860000,DbBytes=0x20000};
enum {Irq=0xd00,Pending=0xd04,Ack=0xd08,Span=0x2a0,Wait=0x10,Ctl=0x14,Idle=0x18,Enable=0x1c,Cmd=0x30,Addr=0x34,Data=0x38,Done=0x3c,Answer=0x40,
      Slots=3,Arm=1<<16,Go=1<<24,DoneBits=0x10100};
enum {Volt=0,On=4,Mode=8,MilliVolt=3304};
static struct {uintptr_t pins,rsc,db; uint32_t rail; bool bad,lost;} s;
uint32_t pong_tee_sensor_seen;

static uint32_t rd(uintptr_t at) {uint32_t v=~0u; if (s.bad || pong_gpu_ld32(at,&v)) s.bad=true; return v;}
static void wr(uintptr_t at,uint32_t v) {if (!s.bad && pong_gpu_st32(at,v)) s.bad=true;}
static bool set(uintptr_t at,uint32_t v)
{
    wr(at,v);
    for (unsigned n=0;n<50 && !s.bad;n++) {if (rd(at)==v) return true; IODelay(2);}
    return !(s.bad=true);
}
/* The output bit of a pin's second word; the bit below it is what the line really does. */
static void drive(uintptr_t pin,bool high)
{
    wr(pin+4,high ? 2 : 0);
    if ((rd(pin+4)&2)!=(high ? 2 : 0)) s.bad=true;
}
static bool find_rail(void)
{
    if (s.rail) return true;
    if (rd(s.db+4)!=0x0c0330db) return false;
    for (uint32_t h=8;h<136 && !s.bad;h+=16) {
        const uint32_t head=rd(s.db+h),count=rd(s.db+h+4)>>16;
        if (!(head&0xffff)) break;
        if ((head&0xffff)!=4) continue;                 /* voltage regulators */
        uint32_t at=144+(head>>16);
        if ((at&3) || count>(DbBytes-at)/24) return false;
        for (uint32_t i=0;i<count && !s.bad;i++,at+=24)
            if (rd(s.db+at)==0x636f646c && rd(s.db+at+4)==0x39) {       /* "ldoc" "9" */
                const uint32_t a=rd(s.db+at+16);
                if (s.bad || s.rail || (a&0xffff000f)!=0x40000) {s.rail=0; return false;}
                s.rail=a;
            }
    }
    return !s.bad && s.rail;
}
static bool transaction(uint32_t address,uint32_t data,uint32_t *answer)
{
    unsigned slot=Slots;
    const uint32_t pending=rd(s.rsc+Pending);
    for (unsigned i=0;i<Slots;i++) {
        const uintptr_t t=s.rsc+Irq+Span*i;
        const uint32_t idle=rd(t+Idle),ctl=rd(t+Ctl),on=rd(t+Enable);
        if (s.bad || !idle || idle==~0u || (ctl&Go)) return false;
        if (!(pending&(1u<<i)) && !ctl && !on) slot=i;
    }
    if (slot==Slots) return false;
    const uintptr_t t=s.rsc+Irq+Span*slot;
    const uint32_t bit=1u<<slot,op=answer ? 0x108u : 0x10108u,irq=rd(s.rsc+Irq),wait=rd(t+Wait);
    uint32_t saved[3];
    for (unsigned i=0;i<3;i++) saved[i]=rd(t+Cmd+4*i);
    if (s.bad || irq==~0u || wait==~0u) return false;
    bool ok=set(s.rsc+Irq,irq&~bit) && set(t+Cmd,op) && set(t+Addr,address) && (answer || set(t+Data,data)) && set(t+Wait,1) && set(t+Enable,1) &&
        rd(t+Cmd)==op && rd(t+Addr)==address && (answer || rd(t+Data)==data) && !(rd(s.rsc+Pending)&bit) && set(t+Ctl,Arm);
    bool fired=false,done=false;
    if (ok) {
        bool progress=(rd(t+Done)&DoneBits)!=DoneBits;
        fired=!s.bad;
        wr(t+Ctl,Arm|Go);
        for (unsigned n=0;n<10000 && !s.bad && !done;n++) {     /* 100 ms */
            const uint32_t idle=rd(t+Idle),status=rd(t+Done);
            if (!idle || (status&DoneBits)!=DoneBits) progress=true;
            else if (progress || (rd(s.rsc+Pending)&bit)) done=true;
            if (!done) IODelay(10);
        }
        if (!done) {s.lost=s.bad=true; return false;}           /* it may still arrive: nobody touches the slot again */
        if (answer) *answer=rd(t+Answer);
    }
    ok=ok && !s.bad;
    s.bad=false;
    if (fired) set(t+Ctl,Arm);
    set(t+Ctl,0); set(t+Enable,0);
    if (fired) wr(s.rsc+Ack,bit);
    for (unsigned i=0;i<3;i++) set(t+Cmd+4*i,saved[i]);
    set(t+Wait,wait);
    set(s.rsc+Irq,irq);
    return ok && !s.bad;
}
static bool vote(uint32_t field,uint32_t value,uint32_t *answer)
{
    if (!pong_adsp_take_tcs()) return false;
    const bool ok=transaction(s.rail+field,value,answer);
    pong_adsp_drop_tcs();
    return ok;
}
int pong_tee_sensor(bool on,unsigned reset_ms,uint32_t *level)
{
    if (s.lost) return EIO;
    if (!s.pins) s.pins=ml_io_map(Pins,PageBytes);
    if (!s.rsc) s.rsc=ml_io_map(Rsc,RscBytes);
    if (!s.db) s.db=ml_io_map(Db,DbBytes);
    if (!s.pins || !s.rsc || !s.db) return ENOMEM;
    s.bad=false;
    if (!find_rail()) return ENODEV;
    uint32_t now=0,mv=0;
    if (!vote(On,0,&now)) return EIO;
    now&=1;
    /* Bits: pull 0-1, function 2-5, drive 6-8, output 9. Reset: no pull, plain GPIO, 2 mA, output; the level before the driver. */
    const uintptr_t reset=s.pins+PinReset;
    const uint32_t out=(rd(reset)&~0x3ffu)|1u<<9;
    if (!on) {
        drive(reset,false); set(reset,out);
        if (now && !vote(On,0,NULL)) return EIO;
        *level=0;
        return s.bad ? EIO : 0;
    }
    if (!now) {
        drive(reset,false); set(reset,out);
        if (s.bad || !vote(Volt,MilliVolt,NULL) || !vote(Volt,0,&mv) || (mv&0x1fff)!=MilliVolt || !vote(Mode,7,NULL) || !vote(On,1,NULL) || !vote(On,0,&now)) {pong_tee_sensor_seen=mv; return EIO;}
        pong_tee_sensor_seen=(mv&0x1fff)|(now&1)<<16;
        IOSleep(12);
        if (!reset_ms) reset_ms=10;
    }
    if (reset_ms) {
        drive(reset,false); set(reset,out);
        IOSleep(12);                            /* stock: 11 ms */
        drive(reset,true);
        IOSleep(reset_ms);
    }
    *level=rd(s.pins+PinInt+4)&1;
    return s.bad ? EIO : 0;
}
