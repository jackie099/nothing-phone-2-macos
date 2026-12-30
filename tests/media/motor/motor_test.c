// SPDX-License-Identifier: BSD-2-Clause-Patent
// The vibration motor (Lights/PongMotor.c) over a simulated serial engine and AW86927: what the chip is told to play, that its booster stays
// off, that the clocks go back, and that a fault at any transfer ends in the right vibration or an error.
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "GeniI2c.h"
static unsigned checks,failures;
#define CHECK(ok,...) do {checks++; if (!(ok)) {failures++; printf("FAILED line %d: ",__LINE__); printf(__VA_ARGS__); printf("\n");}} while (0)
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t;
struct sysctl_req {const int *newptr; int old; char *text;};
#define LCK_GRP_DECLARE(name,text) int name
#define LCK_MTX_DECLARE(name,group) int name
#define lck_mtx_lock(l) (++*(l))
#define lck_mtx_unlock(l) (--*(l))
#define SYSCTL_HANDLER_ARGS (void *oidp,void *arg1,int arg2,struct sysctl_req *req)
#define SYSCTL_PROC(...) _Static_assert(1,"")
#define SYSCTL_OUT(req,from,n) (strlcpy((req)->text,from,n),0)
#define scnprintf snprintf
static int sysctl_handle_int(void *oid,int *value,int size,struct sysctl_req *req) {(void)oid; (void)size; req->old=*value; if (req->newptr) *value=*req->newptr; return 0;}

static struct {uint8_t reg[256],ram[0x1000],pointer; bool on; unsigned at,busy,periods,gain;} chip;
static struct {uint32_t reg[0x1000],irq; uint8_t out[16]; unsigned n; bool writing,stretch;} engine;
static unsigned starts; static uint32_t votes,pins[8][2]; static long transfers,fail_at; static bool dead;
static void chip_reset(void) {memset(&chip,0,sizeof chip); chip.reg[0x57]=0x92; chip.reg[0x58]=0x70; chip.reg[6]=0xff; chip.reg[0x12]=0xff;}
static void chip_write(uint8_t r,uint8_t v)
{
    if (r==0x42) {CHECK(chip.reg[0x45]&4,"memory written while closed"); chip.ram[chip.at++&0xfff]=v; return;}
    chip.reg[r]=v;
    if (r==0x40 || r==0x41) chip.at=(unsigned)chip.reg[0x40]<<8|chip.reg[0x41];
    if (r==9 && v&2) chip.busy=0;
    if (r==9 && v&1) {
        CHECK(!(chip.reg[6]&0x80) && !(chip.reg[8]&0x13) && !(chip.reg[0x45]&4),"booster or mode: %02x %02x %02x",chip.reg[6],chip.reg[8],chip.reg[0x45]);
        chip.periods=0; chip.gain=chip.reg[7]; starts++; chip.busy=2;
        for (int i=0;i<8 && chip.reg[0xa+i];i++) {
            const int loops=chip.reg[0x12+i/2]>>(i&1 ? 0 : 4)&15;
            CHECK(chip.reg[0xa+i]==1,"wave %d",chip.reg[0xa+i]); CHECK(loops!=15,"without an end"); chip.periods+=loops+1;
        }
    }
}
static uint8_t chip_read(uint8_t r) {if (r==0x42) return chip.ram[chip.at++&0xfff]; if (r==0x3f && chip.busy) {chip.busy--; return 7;} return r==0x3f ? 0 : chip.reg[r];}
static bool answers(void) {transfers++; return chip.on && !dead && transfers!=fail_at && (engine.reg[0x600/4]>>9&127)==0x5a;}
static uint32_t engine_read(unsigned off)
{
    if (off==0x610) return engine.irq|(engine.writing && engine.reg[0x80c/4] ? 1u<<30 : 0);
    return off==0x40 || off==0x64 ? 0 : off==0x68 ? 3<<8 : engine.reg[off/4];
}
static void engine_write(unsigned off,uint32_t v)
{
    engine.reg[off/4]=v;
    if (off==0x618) engine.irq&=~v;
    if (off==0x604) {engine.irq|=v&4 ? 1<<4 : 1<<5; engine.writing=false;}
    if (off==0x600 && v>>27==1) {engine.writing=true; engine.stretch=v&4; engine.n=0;}
    if (off==0x600 && v>>27==2) {const bool ok=answers(); if (ok) {engine.reg[0x780/4]=chip_read(chip.pointer); engine.reg[0x804/4]=1;} engine.irq|=ok ? 1 : 1|1<<10;}
    if (off==0x700 && engine.writing) {
        for (int i=0;i<4 && engine.n<engine.reg[0x26c/4];i++) engine.out[engine.n++]=(uint8_t)(v>>8*i);
        if (engine.n<engine.reg[0x26c/4]) return;
        engine.writing=false;
        const bool ok=answers();
        if (ok && engine.stretch) chip.pointer=engine.out[0];
        else if (ok) for (unsigned i=1;i<engine.n;i++) chip_write((uint8_t)(engine.out[0]==0x42 ? 0x42 : engine.out[0]+i-1),engine.out[i]);
        engine.irq|=ok ? 1 : 1|1<<10;
    }
}
static vm_offset_t ml_io_map(vm_offset_t at,vm_size_t size) {(void)size; return at;}
static void IODelay(unsigned us) {(void)us;}
static void IOSleep(unsigned ms) {(void)ms;}
static uint32_t *pin_word(uintptr_t at)
{
    static const unsigned mine[]={68,69,99};
    const unsigned pin=(unsigned)(at-0xf100000)>>12;
    for (int i=0;i<3;i++) if (pin==mine[i] && (at&0xfff)<8) return &pins[i][(at&0xfff)/4];
    CHECK(false,"pin register %lx",at);
    return &pins[7][0];
}
static int pong_gpu_ld32(uintptr_t at,uint32_t *v)
{
    if (at>=0x88c000 && at<0x890000) {CHECK((votes&0x8f)==0x8f,"the engine without its clocks"); *v=engine_read((unsigned)(at-0x88c000));}
    else if (at==0x162010) *v=votes;
    else if (at==0x12e3a8) *v=(votes&0x8f)==0x8f ? 0 : 1u<<31;
    else if (at>=0x12e3cc && at<0x12e3ec) *v=at==0x12e3d4 ? 0 : 1<<8;       /* the third level is 19.2 MHz */
    else *v=*pin_word(at);
    return 0;
}
static int pong_gpu_st32(uintptr_t at,uint32_t v)
{
    if (at>=0x88c000 && at<0x890000) {CHECK((votes&0x8f)==0x8f,"the engine without its clocks"); engine_write((unsigned)(at-0x88c000),v); return 0;}
    if (at==0x162010) {votes=v; return 0;}
    *pin_word(at)=v;
    if (at==0xf163004) {if (!(v&2)) chip_reset(); chip.on=v&2;}
    return 0;
}
#include "motor.inc"
static int put_ms(int ms) {struct sysctl_req r={&ms,0,NULL}; return motor_play(NULL,NULL,0,&r);}
static void good(int ms,const char *what)
{
    const unsigned want=(unsigned)(ms*171.4/1000+0.5);
    CHECK(chip.periods==(want ? want : 1),"%s: %d ms are %u periods",what,ms,chip.periods);
    CHECK(chip.gain==0x80,"%s: gain %02x",what,chip.gain);
    CHECK(chip.ram[0x800]==1 && chip.ram[0x802]==5 && chip.ram[0x804]==144 && chip.ram[0x801]==8 && chip.ram[0x803]==8,"%s: head",what);
    int most=0,jump=0;
    for (int i=0;i<140;i++) {
        const int v=(int8_t)chip.ram[0x805+i],next=(int8_t)chip.ram[0x805+(i+1)%140];
        CHECK(v==-(int8_t)chip.ram[0x805+(i+70)%140],"%s: sample %d",what,i);
        if (v>most) most=v;
        if (next-v>jump) jump=next-v;
    }
    CHECK(most==84 && jump==4,"%s: height %d, step %d",what,most,jump);
}
int main(void)
{
    votes=0x20f;                                            /* Bluetooth is on */
    CHECK(!put_ms(0) && !transfers && votes==0x20f,"0 at the start must not touch the chip");
    CHECK(put_ms(-1)==EINVAL && put_ms(601)==EINVAL && !transfers,"limits");
    static const int times[]={1,6,12,40,87,88,175,263,350,599,600};
    for (unsigned i=0;i<sizeof times/sizeof *times;i++) {CHECK(!put_ms(times[i]),"%d ms",times[i]); good(times[i],"plain"); CHECK(votes==0x20f,"votes %x",votes);}
    votes=0; CHECK(!put_ms(40) && !votes,"clocks left on without Bluetooth: %x",votes);
    CHECK(!put_ms(0) && !chip.busy,"stop");
    for (int fresh=0;fresh<2;fresh++) for (long at=1;at<900;at++) {         /* one fault anywhere: the second try puts it right */
        if (fresh) {m.ready=false; chip_reset();}
        transfers=0; fail_at=at;
        const unsigned before=starts; const int error=put_ms(175); const bool reached=transfers>=at;
        fail_at=0;
        CHECK(!error,"a fault at %ld: %d",at,error); CHECK(fresh || starts!=before,"nothing played"); good(175,"after a fault"); CHECK(!votes,"votes %x",votes);
        if (!reached) break;
    }
    dead=true; CHECK(put_ms(40)==EIO && put_ms(40)==EIO && !votes,"a silent chip, but no error"); dead=false;
    CHECK(!put_ms(40),"after the silence"); good(40,"after the silence");
    CHECK(!motor_lock,"still locked");
    printf("%u checks, %u failed\n",checks,failures);
    return failures!=0;
}
