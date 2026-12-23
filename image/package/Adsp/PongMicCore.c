// SPDX-License-Identifier: BSD-2-Clause-Patent
// The microphone sequence itself: plain C, no kernel calls, so that test/ runs exactly this file against a model of the hardware.
// Order and values are those of Linux 7.3 (file and line in README.md), where all three microphones work on this phone.
#include "PongMic.h"
#include <stdarg.h>
#ifdef KERNEL
#include <libkern/libkern.h>
#include <string.h>
#include <sys/errno.h>
#else
#include <errno.h>
#include <stdio.h>
#include <string.h>
#endif

const uint32_t mic_base[MicWindows]={
    [MicTlmm]=MIC_TLMM, [MicRsc]=0x17a20000, [MicDb]=0x80860000, [MicLpi]=0x03440000, [MicVa]=0x033f0000, [MicTx]=0x03220000, [MicSwr]=0x033b0000,
};
const char *const mic_window_name[MicWindows+1]={
    [MicTlmm]="tlmm", [MicRsc]="rsc", [MicDb]="cmd-db", [MicLpi]="lpi", [MicVa]="va", [MicTx]="tx", [MicSwr]="swr", [MicWindows]="",
};
const struct mic_page mic_pages[MIC_PAGES]={
    {MicTlmm,MIC_RESET_PAGE,0x4000},{MicRsc,0x17a20000,0x4000},{MicDb,0x80860000,0x20000},
    {MicLpi,0x03440000,0x4000},{MicLpi,0x0344c000,0x4000},{MicLpi,0x034d8000,0x4000},       // pins 0 to 3, pins 12 to 15, slew rates
    {MicVa,0x033f0000,0x4000},{MicTx,0x03220000,0x4000},{MicSwr,0x033b0000,0x4000},
};
const struct mic_input mic_inputs[MicInputs]={
    // name     ADC bias port mask TX macro input
    {"bottom",  1,  1,   1,   1,   1},
    {"top",     4,  4,   2,   2,   6},
    {"third",   2,  3,   1,   2,   2},
};

// ---- Names of registers ----
#define PIN_CFG (0x1000u*MIC_RESET_PIN)
#define PIN_IO (PIN_CFG+4)
// DRV2 active TCS 0-2. Never look at 3-7, they belong to sleep and wake.
enum {TcsIrq=0xd00, TcsPending=0xd04, TcsAck=0xd08, TcsSpan=0x2a0, TcsWait=0x10, TcsCtl=0x14, TcsIdle=0x18, TcsEnable=0x1c,
      TcsCmd=0x30, TcsAddr=0x34, TcsData=0x38, TcsDone=0x3c, TcsAnswer=0x40, TcsSlots=3};
#define TCS_ARM (1u<<16)
#define TCS_GO (1u<<24)
#define TCS_DONE 0x10100u
#define LPI_SLEW 0x9a000u                                       // 0x034da000
// VA macro
enum {VaMclk=0, VaFs=4, VaSwr=8, VaTop=0x80, VaId=0xc0, VaMicCtl=0xd0};
// TX macro
enum {TxMclk=0, TxFs=4, TxSwr=8, TxFreq=0x90, TxDmic0=0xc0, TxAmic0=0xd0, TxAmic1=0xd4, TxMux=0x100, TxMuxKind=0x104,
      TxPath=0x400, TxCfg0=0x404, TxVolume=0x40c, TxSec2=0x418, TxSec7=0x42c};
// SoundWire master 1.7.0
enum {SwrVersion=0, SwrConfig=4, SwrStatus=0x14, SwrOwner=0x18, SwrParams=0x100, SwrIrq=0x200, SwrIrqMask=0x204, SwrIrqClear=0x208,
      SwrIrqCpu=0x210, SwrWrite=0x300, SwrRead=0x304, SwrFifo=0x308, SwrFifoStatus=0x30c, SwrFifoConfig=0x314, SwrAnswer=0x318,
      SwrEnumerate=0x500, SwrDevice=0x530, SwrFrame=0x101c, SwrBus=0x1044, SwrMcp=0x1048, SwrBank=0x104c, SwrDevices=0x1090,
      SwrPort=0x1124, SwrLane=0x1128, SwrWord=0x112c, SwrHctrl=0x1134};
#define SWR_PORT(n) (0x100u*((n)-1))
#define SWR_BANK(b) (0x40u*(b))
#define SWR_SHAPE 0x0fu                                         // 50 rows, 16 columns: 48 kHz at 9.6 MHz

struct mic_reg {uint8_t window; bool write; uint32_t first,last;};
#define TCS(i) {MicRsc,true,TcsIrq+TcsSpan*(i)+TcsWait,TcsIrq+TcsSpan*(i)+TcsCtl},{MicRsc,false,TcsIrq+TcsSpan*(i)+TcsIdle,TcsIrq+TcsSpan*(i)+TcsIdle}, \
    {MicRsc,true,TcsIrq+TcsSpan*(i)+TcsEnable,TcsIrq+TcsSpan*(i)+TcsEnable},{MicRsc,true,TcsIrq+TcsSpan*(i)+TcsCmd,TcsIrq+TcsSpan*(i)+TcsData}, \
    {MicRsc,false,TcsIrq+TcsSpan*(i)+TcsDone,TcsIrq+TcsSpan*(i)+TcsAnswer}
#define PORT(n,b) {MicSwr,true,SwrPort+SWR_PORT(n)+SWR_BANK(b),SwrLane+SWR_PORT(n)+SWR_BANK(b)},{MicSwr,true,SwrHctrl+SWR_PORT(n)+SWR_BANK(b),SwrHctrl+SWR_PORT(n)+SWR_BANK(b)}
static const struct mic_reg registers[]={
    {MicTlmm,true,PIN_CFG,PIN_IO},
    {MicRsc,false,0,0},{MicRsc,true,TcsIrq,TcsIrq},{MicRsc,false,TcsPending,TcsPending},{MicRsc,true,TcsAck,TcsAck},TCS(0),TCS(1),TCS(2),
    {MicDb,false,0,0x1fffc},
    {MicLpi,true,0,0},{MicLpi,true,0x1000,0x1000},{MicLpi,true,0x2000,0x2000},{MicLpi,true,0xe000,0xe000},{MicLpi,true,LPI_SLEW,LPI_SLEW},
    {MicVa,true,VaMclk,VaSwr},{MicVa,true,VaTop,VaTop},{MicVa,false,VaId,VaId+12},{MicVa,true,VaMicCtl,VaMicCtl+8},
    {MicTx,true,TxMclk,TxSwr},{MicTx,true,TxFreq,TxFreq},{MicTx,true,TxDmic0,TxDmic0},{MicTx,true,TxAmic0,TxAmic1},{MicTx,true,TxMux,TxMuxKind},
    {MicTx,true,TxPath,TxCfg0},{MicTx,true,TxVolume,TxVolume},{MicTx,true,TxSec2,TxSec2},{MicTx,true,TxSec7,TxSec7},
    {MicSwr,false,SwrVersion,SwrVersion},{MicSwr,true,SwrConfig,SwrConfig},{MicSwr,false,SwrStatus,SwrStatus},{MicSwr,true,SwrOwner,SwrOwner},
    {MicSwr,false,SwrParams,SwrParams},{MicSwr,false,SwrIrq,SwrIrq},{MicSwr,true,SwrIrqMask,SwrIrqClear},{MicSwr,true,SwrIrqCpu,SwrIrqCpu},
    {MicSwr,true,SwrWrite,SwrFifo},{MicSwr,false,SwrFifoStatus,SwrFifoStatus},{MicSwr,true,SwrFifoConfig,SwrFifoConfig},{MicSwr,false,SwrAnswer,SwrAnswer},
    {MicSwr,true,SwrEnumerate,SwrEnumerate},{MicSwr,false,SwrDevice,SwrDevice+8*11+4},{MicSwr,true,SwrFrame,SwrFrame},
    {MicSwr,true,SwrFrame+SWR_BANK(1),SwrFrame+SWR_BANK(1)},{MicSwr,true,SwrBus,SwrMcp},{MicSwr,false,SwrBank,SwrBank},{MicSwr,false,SwrDevices,SwrDevices},
    PORT(1,0),PORT(1,1),PORT(2,0),PORT(2,1),{MicSwr,true,SwrWord,SwrWord},{MicSwr,true,SwrWord+SWR_PORT(2),SwrWord+SWR_PORT(2)},
};
#undef TCS
#undef PORT
bool mic_allowed(unsigned window,uint32_t offset,bool write)
{
    if (offset&3) return false;
    for (size_t i=0;i<sizeof registers/sizeof *registers;i++) {
        const struct mic_reg *r=&registers[i];
        if (r->window==window && offset>=r->first && offset<=r->last) return r->write || !write;
    }
    return false;
}

// ---- Access. After the first trouble m->bad is set and nothing more is read or written until the next part comes down. ----
static bool stop(struct mic_state *m,const char *why,unsigned window,uint32_t reg,uint32_t got,uint32_t want)
{
    struct mic_stop *s=m->lowering ? &m->down : &m->first;
    if (!s->why) *s=(struct mic_stop){.phase=m->phase,.why=why,.window=(uint8_t)window,.reg=reg,.got=got,.want=want};
    m->bad=true;
    return false;
}
static bool closed(struct mic_state *m,unsigned window,uint32_t reg,bool write)
{
    if (!mic_allowed(window,reg,write)) return !stop(m,"register is not on the list",window,reg,0,0);
    // Its votes are what keeps LPASS readable. They may have gone with the DSP, and then a read would reset the phone.
    if (window>=MicLpi && !MIC_GET(m->link->online)) m->blind=true;
    if (window>=MicLpi && m->blind) return !stop(m,"the audio block may be without a clock",window,reg,0,0);
    return false;
}
static uint32_t rd(struct mic_state *m,unsigned window,uint32_t reg)
{
    uint32_t v=~0u;
    if (m->bad || closed(m,window,reg,false)) return ~0u;
    if (mic_hw_read(window,reg,&v)) {
        if (window>=MicLpi) m->blind=true;
        stop(m,"read fault",window,reg,0,0);
        return ~0u;
    }
    return v;
}
static void wr(struct mic_state *m,unsigned window,uint32_t reg,uint32_t v)
{
    if (m->bad || closed(m,window,reg,true)) return;
    if (mic_hw_write(window,reg,v)) {
        if (window>=MicLpi) m->blind=true;
        stop(m,"write fault",window,reg,0,v);
    }
}
static bool poll(struct mic_state *m,unsigned window,uint32_t reg,uint32_t mask,uint32_t want,unsigned us,const char *why)
{
    for (unsigned t=0;;t+=10) {
        const uint32_t v=rd(m,window,reg);
        if (m->bad) return false;
        if ((v&mask)==want) return true;
        if (t>=us) return stop(m,why,window,reg,v&mask,want);
        mic_hw_us(10);
    }
}
static bool set(struct mic_state *m,unsigned window,uint32_t reg,uint32_t v,uint32_t mask)
{
    wr(m,window,reg,v);
    return poll(m,window,reg,mask,v&mask,100,"value did not stick");
}
// Not every bit of the macros and the codec reads back as written. It is counted and shown, not a reason to stop.
static void odd(struct mic_state *m,uint32_t reg,uint32_t got,uint32_t want)
{
    if (!m->odd++) {m->odd_reg=reg;m->odd_got=got;m->odd_want=want;}
}
static void bits(struct mic_state *m,unsigned window,uint32_t reg,uint32_t mask,uint32_t v)
{
    const uint32_t old=rd(m,window,reg);
    wr(m,window,reg,(old&~mask)|v);
    const uint32_t now=rd(m,window,reg);
    if (!m->bad && (now&mask)!=v) odd(m,mic_base[window]+reg,now&mask,v);
}
// Names the step and, on the way up, checks that the desktop is still in charge.
static bool phase(struct mic_state *m,const char *name)
{
    m->phase=name;
    mic_hw_say(name);
    if (m->bad) return false;
    const char *why=m->lowering ? NULL : mic_hw_stop();
    return !why || stop(m,why,MicWindows,0,0,0);
}

// ---- Rails: S10B is 1.8 V for the codec and the microphones' supply, BOB the codec's boost supply ----
enum {RailS10b, RailBob};
enum {VrmVolt=0, VrmOn=4, VrmMode=8};
static const char rail_name[MicRails][8]={"smpb10","bobc1"};
static const uint32_t rail_mv[MicRails]={1800,3008};
static bool resolve(struct mic_state *m)
{
    uint32_t id[MicRails][2]={{0}},address[MicRails]={0};
    for (unsigned r=0;r<MicRails;r++)
        for (unsigned i=0;i<8;i++) id[r][i/4]|=(uint32_t)(uint8_t)rail_name[r][i]<<8*(i%4);
    const uint32_t version=rd(m,MicDb,0),magic=rd(m,MicDb,4);
    if (!m->bad && (!version || version==~0u || magic!=0x0c0330db)) return stop(m,"no command database",MicDb,4,magic,0x0c0330db);
    for (uint32_t h=8;h<136 && !m->bad;h+=16) {
        const uint32_t head=rd(m,MicDb,h),type=head&0xffff,count=rd(m,MicDb,h+4)>>16;
        if (m->bad || !type) break;
        if (type!=4) continue;
        uint32_t at=144+(head>>16);
        if ((at&3) || !count || count>(0x20000-at)/24) return stop(m,"command database layout",MicDb,h,head,0);
        for (uint32_t i=0;i<count && !m->bad;i++,at+=24) {
            const uint32_t id0=rd(m,MicDb,at),id1=rd(m,MicDb,at+4);
            for (unsigned r=0;r<MicRails;r++) {
                if (id[r][0]!=id0 || id[r][1]!=id1) continue;
                const uint32_t a=rd(m,MicDb,at+16);
                if (address[r] || (a&0xffff000f)!=0x40000) return stop(m,"rail address",MicDb,at+16,a,0);
                address[r]=a;
            }
        }
    }
    if (m->bad) return false;
    for (unsigned r=0;r<MicRails;r++) {
        if (!address[r] || (r && address[r]==address[0])) return stop(m,"rail is missing",MicDb,0,r,0);
        m->rail[r]=address[r];
    }
    return true;
}
// One command per transaction, every staged word read back, the slot left as found. The same as in PongCameraCore.c.
static bool tcs_run(struct mic_state *m,uint32_t address,uint32_t data,uint32_t *answer)
{
    const uint32_t pending=rd(m,MicRsc,TcsPending);
    unsigned slot=TcsSlots;
    for (unsigned i=0;i<TcsSlots;i++) {
        const uint32_t t=TcsIrq+TcsSpan*i,idle=rd(m,MicRsc,t+TcsIdle),ctl=rd(m,MicRsc,t+TcsCtl),on=rd(m,MicRsc,t+TcsEnable);
        if (m->bad) return false;
        if (m->tcs_lost&(1u<<i)) continue;
        if (!idle || idle==~0u || (ctl&TCS_GO)) return stop(m,"another owner's command is in flight",MicRsc,t+TcsCtl,ctl,0);
        if (!(pending&(1u<<i)) && !ctl && !on) slot=i;
    }
    if (slot==TcsSlots) return stop(m,"no free voting slot",MicRsc,TcsPending,pending,0);
    const uint32_t t=TcsIrq+TcsSpan*slot,bit=1u<<slot,op=answer ? 0x108u : 0x10108u;
    const uint32_t irq=rd(m,MicRsc,TcsIrq),wait=rd(m,MicRsc,t+TcsWait);
    uint32_t saved[3];
    for (unsigned i=0;i<3;i++) saved[i]=rd(m,MicRsc,t+TcsCmd+4*i);
    if (!m->bad && (irq==~0u || wait==~0u)) stop(m,"voting block does not answer",MicRsc,TcsIrq,irq,0);
    if (m->bad) return false;
    bool fired=false,done=false;
    set(m,MicRsc,TcsIrq,irq&~bit,~0u);
    set(m,MicRsc,t+TcsCmd,op,~0u);
    set(m,MicRsc,t+TcsAddr,address,~0u);
    if (!answer) set(m,MicRsc,t+TcsData,data,~0u);
    set(m,MicRsc,t+TcsWait,1,~0u);
    set(m,MicRsc,t+TcsEnable,1,~0u);
    // The complete command once more before it can leave.
    poll(m,MicRsc,t+TcsCmd,~0u,op,0,"staged command changed");
    poll(m,MicRsc,t+TcsAddr,~0u,address,0,"staged command changed");
    if (!answer) poll(m,MicRsc,t+TcsData,~0u,data,0,"staged command changed");
    poll(m,MicRsc,TcsPending,bit,0,0,"voting slot became busy");
    set(m,MicRsc,t+TcsCtl,TCS_ARM,~0u);
    if (!m->bad) {
        bool progress=(rd(m,MicRsc,t+TcsDone)&TCS_DONE)!=TCS_DONE;
        uint32_t status=0;
        if (!m->bad) {
            fired=true;
            wr(m,MicRsc,t+TcsCtl,TCS_ARM|TCS_GO);
        }
        for (unsigned n=0;n<10000 && !m->bad;n++) {        // 100 ms
            const uint32_t idle=rd(m,MicRsc,t+TcsIdle);
            status=rd(m,MicRsc,t+TcsDone);
            if (m->bad) break;
            if (!idle || (status&TCS_DONE)!=TCS_DONE) progress=true;
            else if (progress || (rd(m,MicRsc,TcsPending)&bit)) {done=!m->bad;break;}
            mic_hw_us(10);
        }
        if (fired && !done) {
            m->tcs_lost|=bit;
            return stop(m,"vote completion uncertain, slot kept",MicRsc,t+TcsDone,status,TCS_DONE);
        }
        if (answer) *answer=rd(m,MicRsc,t+TcsAnswer);
    }
    // Put the slot back, also after a refused command. Trouble here takes the slot out of use.
    const bool failed=m->bad;
    m->bad=false;
    if (fired) set(m,MicRsc,t+TcsCtl,TCS_ARM,~0u);
    set(m,MicRsc,t+TcsCtl,0,~0u);
    set(m,MicRsc,t+TcsEnable,0,~0u);
    if (fired) wr(m,MicRsc,TcsAck,bit);
    for (unsigned i=0;i<3;i++) set(m,MicRsc,t+TcsCmd+4*i,saved[i],~0u);
    set(m,MicRsc,t+TcsWait,wait,~0u);
    if (!m->bad) {
        const uint32_t now=rd(m,MicRsc,TcsIrq);
        set(m,MicRsc,TcsIrq,(now&~bit)|(irq&bit),bit);
    }
    if (m->bad) m->tcs_lost|=bit;
    m->bad|=failed;
    return !m->bad;
}
static bool tcs(struct mic_state *m,uint32_t address,uint32_t data,uint32_t *answer)
{
    if (m->bad) return false;
    if (!mic_hw_lease()) return stop(m,"voting slots are held by another driver",MicRsc,0,0,0);
    const bool ok=tcs_run(m,address,data,answer);
    mic_hw_unlease();
    return ok;
}
// The answer is this processor's own vote, not the rail's true state: others vote too.
static bool vote_look(struct mic_state *m,unsigned rail,uint32_t out[3])
{
    static const uint32_t mask[3]={0x1fff,1,7};
    for (unsigned f=0;f<3;f++) {
        uint32_t v=~0u;
        if (!tcs(m,m->rail[rail]+4*f,0,&v)) return false;
        if (v==~0u) return stop(m,"vote read gave nothing",MicRsc,m->rail[rail]+4*f,v,0);
        out[f]=v&mask[f];
    }
    return true;
}
// The only door for a vote. 1800 mV is the one value of vreg_s10b_1p8, 3008 mV the lowest of vreg_bob, mode 6 its automatic one.
static bool vote(struct mic_state *m,unsigned rail,uint32_t field,uint32_t value)
{
    const bool ok=field==VrmVolt ? value==rail_mv[rail] : field==VrmOn ? value==1 || (rail==RailBob && !value) :
                  field==VrmMode && rail==RailBob && value==6;
    if (!ok || !m->looked) return stop(m,"vote refused",MicRsc,m->rail[rail]+field,value,0);
    return tcs(m,m->rail[rail]+field,value,NULL) && vote_look(m,rail,m->now[rail]);
}
static bool votes_up(struct mic_state *m)
{
    memset(m->vote,0,sizeof m->vote);
    if (!resolve(m)) return false;
    for (unsigned r=0;r<MicRails;r++) {
        if (!vote_look(m,r,m->vote[r])) return false;
        memcpy(m->now[r],m->vote[r],sizeof m->now[r]);
    }
    m->looked=true;
    return true;
}
// Wi-Fi votes for the same rail and takes a vote that is already there. So ours stays until the reboot.
static bool io_up(struct mic_state *m)
{
    const uint32_t mv=m->vote[RailS10b][0];
    if (m->vote[RailS10b][1]) return (mv>=1750 && mv<=1900) || stop(m,"S10B is voted to another voltage",MicRsc,0,mv,1800);
    return vote(m,RailS10b,VrmVolt,rail_mv[RailS10b]) && vote(m,RailS10b,VrmOn,1);
}
static bool bob_up(struct mic_state *m)
{
    if (m->vote[RailBob][1]) return true;
    return vote(m,RailBob,VrmVolt,rail_mv[RailBob]) && vote(m,RailBob,VrmMode,6) && vote(m,RailBob,VrmOn,1);
}
static bool bob_down(struct mic_state *m) {return m->vote[RailBob][1] || vote(m,RailBob,VrmOn,0);}

// ---- The codec's reset: GPIO 43, function 0, 16 mA, no pull, low, 20 ms, high, 20 ms ----
#define PIN_OUT (1u<<9)
#define PIN_RESET_CFG (PIN_OUT|7u<<6)
static bool reset_look(struct mic_state *m)
{
    const uint32_t cfg=rd(m,MicTlmm,PIN_CFG),io=rd(m,MicTlmm,PIN_IO);
    if (m->bad) return false;
    if (cfg==~0u || (cfg>>2&15)) return stop(m,"reset pin belongs to another function",MicTlmm,PIN_CFG,cfg,0);
    m->reset_cfg=cfg;m->reset_io=io;
    return true;
}
static bool reset_up(struct mic_state *m)
{
    if (!reset_look(m)) return false;
    set(m,MicTlmm,PIN_IO,0,2);
    set(m,MicTlmm,PIN_CFG,PIN_RESET_CFG,~0u);
    mic_hw_ms(20);
    set(m,MicTlmm,PIN_IO,2,2);
    mic_hw_ms(20);
    return poll(m,MicTlmm,PIN_IO,1,1,0,"reset pin does not go high");
}
static bool reset_down(struct mic_state *m)
{
    set(m,MicTlmm,PIN_IO,0,2);
    // As it was, if that keeps the codec in reset. A pin that only floats stays driven low.
    if ((m->reset_cfg&PIN_OUT) ? !(m->reset_io&2) : (m->reset_cfg&3)==1) set(m,MicTlmm,PIN_CFG,m->reset_cfg,~0u);
    return !m->bad;
}

// ---- The DSP: one question at a time ----
static bool ask(struct mic_state *m,unsigned kind,uint32_t bytes,ArAnswer *a)
{
    ArAnswer spare;
    enum mic_result r=MicOk;
    if (!a) a=&spare;
    memset(a,0,sizeof *a);
    if (m->bad) return false;
    if (!mic_link_ask(m->link,kind,m->packet,bytes)) return stop(m,"the link to the DSP is not free",MicWindows,0,0,0);
    const uint64_t began=mic_hw_ns()/1000000;
    uint64_t sent=0;
    while (!mic_link_ready(m->link,&r,a)) {
        // The worker may be busy with the speaker. Once it has sent the question the DSP answers in a few ms.
        const uint64_t now=mic_hw_ns()/1000000;
        if (!sent && MIC_GET(m->link->state)>=MicSent) sent=now;
        if (sent ? now-sent>1500 : now-began>5000) {
            r=mic_link_give_up(m->link);
            if (r!=MicOk) break;
        } else mic_hw_ms(1);
    }
    if (r==MicOk) return true;
    if (r==MicSilent || r==MicGone) m->stuck=true;
    if (r==MicGone || !MIC_GET(m->link->online)) m->blind=true;
    return stop(m,r==MicRefused ? "the DSP refused" : r==MicUnsent ? "the question never left" : r==MicSilent ? "the DSP does not answer" :
        "the link to the DSP is gone",MicWindows,kind==MicPacket ? m->link->opcode : kind,a->status,0);
}
static uint32_t token(struct mic_state *m) {return MIC_TOKEN|(++m->token&0x0fffffffu);}
#define OUT m->packet,sizeof m->packet
static bool dsp_ready(struct mic_state *m)
{
    // As q6apm_get_apm_state: a command header without content.
    static const uint32_t empty[4]={0};
    const GprPacket p={.src_domain=GPR_DOMAIN_APPS,.dst_domain=GPR_DOMAIN_ADSP,.src_port=GPR_PORT_APM,.dst_port=GPR_PORT_APM,
                       .token=token(m),.opcode=GPR_OP_APM_GET_SPF_STATE};
    return ask(m,MicPacket,gpr_encode(OUT,&p,empty,sizeof empty),NULL);
}
static bool block(struct mic_state *m,uint32_t which,bool on) {return ask(m,MicPacket,ar_prm_vote(OUT,AR_PRM_IID,token(m),which,on),NULL);}
static bool macro_up(struct mic_state *m) {return block(m,AR_HW_MACRO,true);}
static bool macro_down(struct mic_state *m) {return block(m,AR_HW_MACRO,false);}
static bool dcodec_up(struct mic_state *m) {return block(m,AR_HW_DCODEC,true);}
static bool dcodec_down(struct mic_state *m) {return block(m,AR_HW_DCODEC,false);}
// All three at 19.2 MHz: the TX macro's master clock, the doubled one that RX and TX share, and the VA macro's master clock.
enum {ClkTx=0x312, ClkDouble=0x318, ClkVa=0x30c};
static bool clock(struct mic_state *m,uint32_t id,bool on) {return ask(m,MicPacket,ar_prm_clock(OUT,AR_PRM_IID,token(m),id,on ? 19200000 : 0),NULL);}
static bool tx_clock_up(struct mic_state *m) {return clock(m,ClkTx,true);}
static bool tx_clock_down(struct mic_state *m) {return clock(m,ClkTx,false);}
static bool double_up(struct mic_state *m) {return clock(m,ClkDouble,true);}
static bool double_down(struct mic_state *m) {return clock(m,ClkDouble,false);}
static bool va_clock_up(struct mic_state *m) {return clock(m,ClkVa,true);}
static bool va_clock_down(struct mic_state *m) {return clock(m,ClkVa,false);}

// ---- LPASS: the pins of the bus, then the two macros ----
// Function 1, 2 mA: the clock without a pull, the three data lines with a bus holder. Slew rate 1 for all four.
static const struct {uint32_t reg,v;} pins[MicPins-1]={{0,0x04},{0x1000,0x06},{0x2000,0x06},{0xe000,0x06}};
static bool pins_up(struct mic_state *m)
{
    for (unsigned i=0;i<MicPins-1;i++) m->pin[i]=rd(m,MicLpi,pins[i].reg);
    m->pin[MicPins-1]=rd(m,MicLpi,LPI_SLEW);
    if (!m->bad && m->pin[0]==~0u) return stop(m,"the pins of the bus do not answer",MicLpi,0,m->pin[0],0);
    bits(m,MicLpi,LPI_SLEW,0xff,0x55);
    for (unsigned i=0;i<MicPins-1;i++) set(m,MicLpi,pins[i].reg,pins[i].v,0x3ff);
    return !m->bad;
}
static bool pins_down(struct mic_state *m)
{
    for (unsigned i=MicPins-1;i--;) set(m,MicLpi,pins[i].reg,m->pin[i],0x3ff);
    bits(m,MicLpi,LPI_SLEW,0xff,m->pin[MicPins-1]&0xff);
    return !m->bad;
}
// The VA macro makes the 48 kHz frame clock for the TX macro.
static bool va_up(struct mic_state *m)
{
    uint32_t all=~0u;
    for (unsigned i=0;i<4;i++) all&=rd(m,MicVa,VaId+4*i);
    if (!m->bad && all==~0u) return stop(m,"the VA macro does not answer",MicVa,VaId,all,0);
    for (unsigned i=0;i<3;i++) bits(m,MicVa,VaMicCtl+4*i,0xee,0xcc);
    bits(m,MicVa,VaSwr,2,2);
    bits(m,MicVa,VaSwr,1,1);
    bits(m,MicVa,VaSwr,2,0);
    bits(m,MicVa,VaMclk,1,1);
    wr(m,MicVa,VaFs,rd(m,MicVa,VaFs)|3);                        // the counter's clear bit, then without it
    bits(m,MicVa,VaFs,3,1);
    bits(m,MicVa,VaTop,2,2);
    return !m->bad;
}
static bool va_down(struct mic_state *m)
{
    bits(m,MicVa,VaSwr,1,0);
    bits(m,MicVa,VaMclk,1,0);
    bits(m,MicVa,VaFs,1,0);
    bits(m,MicVa,VaTop,2,0);
    return !m->bad;
}
static bool tx_up(struct mic_state *m)
{
    bits(m,MicTx,TxFreq,1,1);
    bits(m,MicTx,TxMclk,1,1);
    bits(m,MicTx,TxFs,1,1);
    bits(m,MicTx,TxSwr,2,2);
    bits(m,MicTx,TxSwr,1,1);
    bits(m,MicTx,TxSwr,2,0);
    bits(m,MicTx,TxSec7,0x3f,0x0a);
    wr(m,MicTx,TxAmic0,0);
    wr(m,MicTx,TxAmic1,0);
    return !m->bad;
}
static bool tx_down(struct mic_state *m)
{
    bits(m,MicTx,TxSwr,1,0);
    bits(m,MicTx,TxFs,1,0);
    bits(m,MicTx,TxMclk,1,0);
    return !m->bad;
}

// ---- The SoundWire bus ----
static bool room(struct mic_state *m)
{
    for (unsigned n=0;n<30 && !m->bad;n++) {
        if ((rd(m,MicSwr,SwrFifoStatus)>>8&31)<m->depth) return !m->bad;
        mic_hw_us(500);
    }
    return m->bad ? false : stop(m,"bus commands do not leave",MicSwr,SwrFifoStatus,rd(m,MicSwr,SwrFifoStatus),m->depth);
}
static unsigned next_id(unsigned *id) {return *id=*id<14 ? *id+1 : 0;}
static void bus_write(struct mic_state *m,uint32_t reg,uint32_t v)
{
    if (room(m)) wr(m,MicSwr,SwrWrite,reg|next_id(&m->wr_id)<<16|m->device<<20|v<<24);
}
static uint32_t bus_read(struct mic_state *m,uint32_t reg)
{
    if (!room(m)) return ~0u;
    const uint32_t word=reg|next_id(&m->rd_id)<<16|m->device<<20|1u<<24;
    mic_hw_us(100);
    wr(m,MicSwr,SwrRead,word);
    mic_hw_us(250);
    uint32_t v=0;
    for (unsigned tries=0;tries<3 && !m->bad;tries++) {
        unsigned n=0;
        while (n<30 && !m->bad && !(rd(m,MicSwr,SwrFifoStatus)>>16&31)) {mic_hw_us(500);n++;}
        if (m->bad) return ~0u;
        if (n==30) {stop(m,"the codec does not answer",MicSwr,SwrRead,word,0);return ~0u;}
        v=rd(m,MicSwr,SwrAnswer);
        if ((v>>8&15)==m->rd_id) return v&0xff;
        mic_hw_us(500);
        wr(m,MicSwr,SwrFifo,1);                                 // an answer to something older: empty the queue, ask again
        wr(m,MicSwr,SwrRead,word);
    }
    stop(m,"the codec's answers are out of order",MicSwr,SwrAnswer,v,m->rd_id);
    return ~0u;
}
static void codec(struct mic_state *m,uint32_t reg,uint32_t mask,uint32_t v)
{
    const uint32_t old=bus_read(m,reg);
    if (m->bad || (old&mask)==v) return;
    bus_write(m,reg,(old&~mask)|v);
    const uint32_t now=bus_read(m,reg);
    if (!m->bad && (now&mask)!=v) odd(m,reg,now&mask,v);
}
static bool master_up(struct mic_state *m)
{
    m->version=rd(m,MicSwr,SwrVersion);
    if (!m->bad && m->version!=0x01070000) return stop(m,"not the SoundWire master we know",MicSwr,SwrVersion,m->version,0x01070000);
    m->rd_id=m->wr_id=0;
    wr(m,MicSwr,SwrFrame,SWR_SHAPE);
    wr(m,MicSwr,SwrEnumerate,1);
    wr(m,MicSwr,SwrIrqMask,0x1ffff);                            // so that SwrIrq shows them. No interrupt is taken: SwrIrqCpu stays 0
    wr(m,MicSwr,SwrMcp,(rd(m,MicSwr,SwrMcp)&~(0x1fu<<17))|0x1fu<<17);
    wr(m,MicSwr,SwrOwner,1);
    wr(m,MicSwr,SwrBus,4);
    wr(m,MicSwr,SwrFifoConfig,1u<<31|7);
    wr(m,MicSwr,SwrConfig,1);
    wr(m,MicSwr,SwrConfig,2);
    wr(m,MicSwr,SwrIrqClear,~0u);
    wr(m,MicSwr,SwrIrqCpu,0);
    wr(m,MicSwr,SwrConfig,3);
    if (!poll(m,MicSwr,SwrStatus,1,1,50000,"the bus has no frames")) return false;
    m->depth=rd(m,MicSwr,SwrParams)>>10&31;
    return m->depth ? !m->bad : stop(m,"the bus has no command queue",MicSwr,SwrParams,0,0);
}
static bool master_down(struct mic_state *m) {wr(m,MicSwr,SwrConfig,0);return !m->bad;}
static bool find_codec(struct mic_state *m)
{
    // sdw20217010d00, unique number 3. The master numbers the devices by itself.
    uint32_t status=0;
    for (unsigned n=0;n<100 && !m->bad;n++) {
        status=rd(m,MicSwr,SwrDevices);
        for (unsigned d=1;d<=11 && !m->bad;d++) {
            if ((status>>(2*d)&3)==0) continue;
            m->id[0]=rd(m,MicSwr,SwrDevice+8*d);
            m->id[1]=rd(m,MicSwr,SwrDevice+8*d+4)&0xffff;
            if (m->id[0]!=0x01170223 || m->id[1]!=0x000d) continue;
            m->device=d;
            const uint32_t a=bus_read(m,0x3401),b=bus_read(m,0x3402),kind=bus_read(m,0x34b0);
            m->chip=a<<16|b<<8|(kind&0xff);
            return !m->bad;
        }
        mic_hw_ms(5);
    }
    return m->bad ? false : stop(m,"no codec on the bus",MicSwr,SwrDevices,status,0);
}

// ---- The codec: bias, one microphone supply, one ADC ----
static bool codec_up(struct mic_state *m)
{
    codec(m,0x3103,0x0e,0x0e);
    codec(m,0x3103,0x80,0x80);
    mic_hw_ms(1);
    codec(m,0x3103,0x40,0x40);
    mic_hw_ms(1);
    codec(m,0x312a,0x10,0x00);
    codec(m,0x3029,0xf0,0x80);
    codec(m,0x3001,0x80,0x80);
    codec(m,0x3001,0x40,0x40);
    mic_hw_ms(10);
    codec(m,0x3001,0x40,0x00);
    codec(m,0x345b,0x02,0x02);
    codec(m,0x31e1,0xff,0x14);
    codec(m,0x31df,0x1f,0x08);
    static const uint8_t request[5]={0x55,0x44,0x11,0,0};
    for (unsigned i=0;i<5;i++) codec(m,0x34d0+i,0xff,request[i]);
    static const uint16_t filter[4]={0x306b,0x306e,0x3071,0x3074};
    for (unsigned i=0;i<4;i++) codec(m,filter[i],0xe0,0xe0);
    codec(m,0x308f,0x01,0x00);
    return !m->bad;
}
static const struct mic_input *input(const struct mic_state *m) {return &mic_inputs[m->input<MicInputs ? m->input : 0];}
// Registers of the four supplies and the four ADCs. Number 0 is not used.
static const uint16_t bias_reg[5]={0,0x3022,0x3023,0x3025,0x3026},gain_reg[5]={0,0x300e,0x300f,0x3010,0x3011};
static const uint8_t hpf_bit[5]={0,0x40,0x20,0x40,0x20};       // in CH2 for ADC 1 and 2, in CH4 for 3 and 4
static bool adc_up(struct mic_state *m)
{
    const struct mic_input *i=input(m);
    const uint32_t bias=bias_reg[i->micbias],hpf=i->adc<3 ? 0x300f : 0x3011,mode=i->adc<3 ? 0x3410 : 0x3411,high=(i->adc&1) ? 0 : 4;
    // 2.75 V: 1 V and 35 steps of 50 mV, as in this phone's device tree.
    codec(m,bias,0x3f,0x23);
    codec(m,0x3409,0xf0,0xf0);
    codec(m,0x3408,0x10,0x10);
    codec(m,0x3417,0x01,0x01);
    codec(m,bias,0xc0,0x40);
    mic_hw_ms(1);
    // Which pin feeds the ADC: AMIC5 for number 4, AMIC3 for number 2. Number 1 only has AMIC1.
    if (i->adc==4) codec(m,0x3127,0x28,0x00);
    if (i->adc==2) codec(m,0x3127,0x90,0x80);
    codec(m,gain_reg[i->adc],0x1f,m->gain);
    codec(m,0x3408,0x08,0x08);
    codec(m,0x3408,0x10,0x10);
    codec(m,0x3457,0x03,0x02);
    codec(m,hpf,hpf_bit[i->adc],hpf_bit[i->adc]);
    codec(m,mode,15u<<high,3u<<high);
    codec(m,0x3409,8u<<i->adc,8u<<i->adc);
    codec(m,hpf,hpf_bit[i->adc],0);
    codec(m,0x3405,0xff,0x00);
    return !m->bad;
}
static bool adc_down(struct mic_state *m)
{
    const struct mic_input *i=input(m);
    codec(m,i->adc<3 ? 0x3410 : 0x3411,15u<<((i->adc&1) ? 0 : 4),0);
    codec(m,0x3409,0xf0,0);
    codec(m,0x3408,0x18,0);
    codec(m,bias_reg[i->micbias],0xc0,0);
    return !m->bad;
}

// ---- Ports: what the codec sends in which part of a frame ----
// Both ends have two sets of values, "banks". The idle one is written, then one broadcast changes over between two frames.
static bool change_bank(struct mic_state *m,unsigned bank)
{
    wr(m,MicSwr,SwrFrame+SWR_BANK(bank),SWR_SHAPE);
    wr(m,MicSwr,SwrIrqClear,1u<<10);
    if (room(m)) wr(m,MicSwr,SwrWrite,(0x60u+0x10*bank)|15u<<16|15u<<20|SWR_SHAPE<<24);
    for (unsigned t=0;t<20 && !m->bad;t++) {
        mic_hw_us(500);
        if ((rd(m,MicSwr,SwrBank)&1)==bank) return !m->bad;
    }
    // Linux only waits for "broadcast done". Then it must have worked, but the bank bit is not what we think.
    const uint32_t done=rd(m,MicSwr,SwrIrq);
    if (m->bad || !(done>>10&1)) return m->bad ? false : stop(m,"the bus did not change over",MicSwr,SwrIrq,done,1u<<10);
    odd(m,mic_base[MicSwr]+SwrBank,!bank,bank);
    return true;
}
static bool ports(struct mic_state *m,bool on)
{
    const struct mic_input *i=input(m);
    const unsigned bank=~rd(m,MicSwr,SwrBank)&1,n=i->port;
    const uint32_t at=SWR_PORT(n)+SWR_BANK(bank),far=0x100*n,there=far+0x10*bank;
    // Every frame, from bit 0, on data line n. Samples are sent bit by bit, one bit per slot.
    wr(m,MicSwr,SwrWord+SWR_PORT(n),0);
    wr(m,MicSwr,SwrPort+at,1);
    wr(m,MicSwr,SwrLane+at,n);
    wr(m,MicSwr,SwrHctrl+at,0xf0);
    bus_write(m,far+0x02,0);
    bus_write(m,far+0x03,0);
    bus_write(m,there+0x22,1);
    bus_write(m,there+0x24,0);
    bus_write(m,there+0x28,n);
    bus_write(m,0xe0+0x10*bank,1);
    bus_write(m,there+0x20,on ? i->mask : 0);
    wr(m,MicSwr,SwrPort+at,1|(on ? (uint32_t)i->mask<<24 : 0));
    return change_bank(m,bank);
}
static bool ports_up(struct mic_state *m) {return ports(m,true);}
static bool ports_down(struct mic_state *m) {return ports(m,false);}

// ---- The TX macro's decimator 0: 48 kHz, 150 Hz high pass, muted until the graph runs ----
static bool decimator_up(struct mic_state *m)
{
    bits(m,MicTx,TxMuxKind,1,1);
    bits(m,MicTx,TxMux,15,input(m)->mux);
    bits(m,MicTx,TxDmic0,0x0e,0);
    bits(m,MicTx,TxCfg0,0x66,0x40);
    bits(m,MicTx,TxPath,0x1f,0x14);
    bits(m,MicTx,TxPath,0x20,0x20);
    wr(m,MicTx,TxSec2,(rd(m,MicTx,TxSec2)&~3u)|2);
    wr(m,MicTx,TxSec2,(rd(m,MicTx,TxSec2)&~3u)|1);
    mic_hw_ms(6);
    bits(m,MicTx,TxVolume,0xff,(uint8_t)m->boost);
    return !m->bad;
}
static bool decimator_down(struct mic_state *m)
{
    bits(m,MicTx,TxPath,0x10,0x10);
    bits(m,MicTx,TxPath,0x20,0);
    bits(m,MicTx,TxMux,15,0);
    bits(m,MicTx,TxPath,0x10,0);
    return !m->bad;
}
static bool sound_up(struct mic_state *m)
{
    mic_hw_ms(100);                                             // the ADC and the filter settle
    bits(m,MicTx,TxPath,0x10,0);
    mic_hw_ms(40);
    return !m->bad;
}
static bool sound_down(struct mic_state *m)
{
    MIC_SET(m->link->sound.mode,MicDrop);
    bits(m,MicTx,TxPath,0x10,0x10);
    return !m->bad;
}

// ---- The capture graph ----
static const ArFormat format={48000,16,1};
static bool route_up(struct mic_state *m) {return ask(m,MicAttach,0,NULL);}
static bool route_down(struct mic_state *m)
{
    // It costs nothing to leave the page mapped, and the next run finds it there.
    if (m->owing) return stop(m,"not every buffer came back, the page stays mapped",MicWindows,0,0,0);
    return ask(m,MicDetach,0,NULL);
}
static bool command(struct mic_state *m,uint32_t op,uint32_t sg) {return ask(m,MicPacket,ar_graph_command(OUT,MIC_PORT,token(m),op,sg),NULL);}
static bool device_up(struct mic_state *m) {return ask(m,MicPacket,ar_open_mic_device(OUT,MIC_PORT,token(m)),NULL);}
static bool device_set(struct mic_state *m) {return ask(m,MicPacket,ar_config_mic_device(OUT,MIC_PORT,token(m),&format,1),NULL);}
// The DSP has let go of it, or nobody knows. Then everything it may still use stays as it is until the reboot, as for the speaker.
static bool gone(struct mic_state *m,bool ok)
{
    if (!ok) m->stuck=true;
    return ok;
}
static bool device_down(struct mic_state *m) {return gone(m,command(m,AR_OP_GRAPH_CLOSE,AR_SG_MIC));}
static bool stream_up(struct mic_state *m) {return ask(m,MicPacket,ar_open_capture_stream(OUT,MIC_PORT,token(m)),NULL);}
static bool stream_set(struct mic_state *m) {return ask(m,MicPacket,ar_config_capture_stream(OUT,MIC_PORT,token(m),&format),NULL);}
static bool stream_down(struct mic_state *m) {return gone(m,command(m,AR_OP_GRAPH_CLOSE,AR_SG_CAPTURE));}
// Mapped after the graphs are open and unmapped after they are closed, the speaker's proven order.
static bool map_none(struct mic_state *m) {m->handle=0;return true;}
static bool map_up(struct mic_state *m)
{
    ArAnswer a;
    if (!ask(m,MicPacket,ar_map(OUT,MIC_PORT,token(m),MIC_DSP,MIC_MEMORY),&a)) return false;
    m->handle=a.handle;
    return true;
}
static bool map_down(struct mic_state *m)
{
    if (m->handle && !gone(m,ask(m,MicPacket,ar_unmap(OUT,MIC_PORT,token(m),m->handle),NULL))) return false;
    m->handle=0;
    return true;
}
static bool prepare(struct mic_state *m) {return command(m,AR_OP_GRAPH_PREPARE,AR_SG_MIC) && command(m,AR_OP_GRAPH_PREPARE,AR_SG_CAPTURE);}
static bool device_start(struct mic_state *m) {return command(m,AR_OP_GRAPH_START,AR_SG_MIC);}
static bool device_stop(struct mic_state *m) {return gone(m,command(m,AR_OP_GRAPH_STOP,AR_SG_MIC));}
static bool stream_start(struct mic_state *m) {return command(m,AR_OP_GRAPH_START,AR_SG_CAPTURE);}
static bool stream_stop(struct mic_state *m) {return gone(m,command(m,AR_OP_GRAPH_STOP,AR_SG_CAPTURE));}
static bool flow_up(struct mic_state *m) {mic_link_flow(m->link,m->handle);return true;}
static bool flow_down(struct mic_state *m)
{
    // The graph still runs and fills the empty buffers it has, 160 ms at most. Only then it is stopped: the speaker's lesson.
    mic_link_stop(m->link);
    for (unsigned n=0;n<200 && !mic_link_empty(m->link);n++) mic_hw_ms(2);
    m->owing=!mic_link_empty(m->link);
    return m->owing ? stop(m,"the DSP still holds buffers",MicWindows,0,MIC_GET(m->link->sent)-MIC_GET(m->link->done),0) : true;
}

// ---- The table ----
// Mark: taken as soon as `up` starts, for what can stop half way. Lpass: comes down only while LPASS has its clocks. Dsp: only while the
// DSP answers. Keep: stays when the DSP may still hold something, because it may still use it.
enum {Mark=1, Lpass=2, Dsp=4, Keep=8};
static const struct {const char *name; uint8_t level,how; bool (*up)(struct mic_state *),(*down)(struct mic_state *);} parts[]={
    {"rail votes",MicLook,0,votes_up,NULL},
    {"codec reset pin",MicLook,0,reset_look,NULL},
    {"rail S10B",MicPower,0,io_up,NULL},
    {"rail BOB",MicPower,Mark,bob_up,bob_down},
    {"codec reset",MicPower,Mark,reset_up,reset_down},
    {"DSP ready",MicBus,0,dsp_ready,NULL},
    {"LPASS macro vote",MicBus,Dsp|Keep,macro_up,macro_down},
    {"LPASS codec vote",MicBus,Dsp|Keep,dcodec_up,dcodec_down},
    {"TX clock",MicBus,Dsp|Keep,tx_clock_up,tx_clock_down},
    {"TX double clock",MicBus,Dsp|Keep,double_up,double_down},
    {"VA clock",MicBus,Dsp|Keep,va_clock_up,va_clock_down},
    {"bus pins",MicBus,Mark|Lpass|Keep,pins_up,pins_down},
    {"VA macro",MicBus,Mark|Lpass|Keep,va_up,va_down},
    {"TX macro",MicBus,Mark|Lpass|Keep,tx_up,tx_down},
    {"SoundWire master",MicBus,Mark|Lpass,master_up,master_down},
    {"codec identity",MicBus,0,find_codec,NULL},
    {"codec set-up",MicCodec,0,codec_up,NULL},
    {"microphone supply and ADC",MicCodec,Mark|Lpass,adc_up,adc_down},
    {"bus ports",MicCodec,Mark|Lpass,ports_up,ports_down},
    {"decimator",MicCodec,Mark|Lpass,decimator_up,decimator_down},
    {"memory route",MicGraph,Dsp|Keep,route_up,route_down},
    {"unmap buffers",MicGraph,Mark|Dsp|Keep,map_none,map_down},
    {"open device graph",MicGraph,Dsp|Keep,device_up,device_down},
    {"set device graph",MicGraph,0,device_set,NULL},
    {"open stream graph",MicGraph,Dsp|Keep,stream_up,stream_down},
    {"set stream graph",MicGraph,0,stream_set,NULL},
    {"map buffers",MicGraph,0,map_up,NULL},
    {"prepare graphs",MicGraph,0,prepare,NULL},
    {"start device graph",MicListen,Dsp|Keep,device_start,device_stop},
    {"start stream graph",MicListen,Dsp|Keep,stream_start,stream_stop},
    {"buffers",MicListen,Dsp|Keep,flow_up,flow_down},
    {"unmute",MicListen,Mark|Lpass,sound_up,sound_down},
};
#define PARTS (sizeof parts/sizeof *parts)
_Static_assert(PARTS<=32,"one bit each");
static uint64_t now_ms(void) {return mic_hw_ns()/1000000;}

bool mic_raise(struct mic_state *m,unsigned level)
{
    memset(&m->first,0,sizeof m->first);
    memset(&m->down,0,sizeof m->down);
    m->bad=m->lowering=m->looked=m->owing=false;
    m->up=0;
    m->odd=m->device=0;
    m->level=level;
    m->runs++;
    m->phase="begin";
    if (m->stuck || m->blind) return stop(m,"the DSP did not finish an earlier run, only a reboot helps",MicWindows,0,0,0);
    if (!mic_hw_open()) return stop(m,"registers could not be mapped",MicWindows,0,0,0);
    if (level>=MicBus) {
        if (!MIC_GET(m->link->online)) return stop(m,"the audio DSP is not running",MicWindows,0,0,0);
        if (!mic_link_begin(m->link)) return stop(m,"an answer of the DSP is still missing",MicWindows,0,0,0);
    }
    for (unsigned i=0;i<PARTS;i++) {
        if (parts[i].level>level) continue;
        if (!phase(m,parts[i].name)) return false;
        if (parts[i].down && parts[i].how&Mark) m->up|=1u<<i;
        if (!parts[i].up(m)) return false;
        if (parts[i].down) m->up|=1u<<i;
    }
    m->done_seen=0;
    m->done_ns=mic_hw_ns();
    m->phase="up";
    return true;
}
bool mic_lower(struct mic_state *m)
{
    m->lowering=true;
    for (unsigned i=PARTS;i--;) {
        const unsigned how=parts[i].how;
        if (!(m->up&1u<<i)) continue;
        const bool dsp=MIC_GET(m->link->online);
        if (!dsp && how&(Lpass|Dsp)) m->blind=true;
        if ((m->stuck && how&Keep) || (m->blind && how&Lpass) || (!dsp && how&Dsp)) continue;
        m->bad=false;
        phase(m,parts[i].name);
        if (parts[i].down(m)) m->up&=~(1u<<i);
    }
    mic_link_end(m->link);
    m->bad=m->lowering=false;
    m->phase="off";
    return !m->down.why && !m->up;
}
const char *mic_sick(struct mic_state *m)
{
    struct mic_link *l=m->link;
    if (!MIC_GET(l->online)) return "the audio DSP is not running";
    if (MIC_GET(l->lost)) return "the DSP closed its channel";
    switch (MIC_GET(l->fault)) {
    case MicFlowOrder:return "the DSP returned a buffer we did not expect";
    case MicFlowStatus:return "the DSP returned a buffer with an error";
    case MicFlowSend:return "a buffer could not be sent";
    }
    const unsigned done=MIC_GET(l->done);
    const uint64_t now=mic_hw_ns();
    if (done!=m->done_seen) {m->done_seen=done;m->done_ns=now;}
    return now-m->done_ns>400000000ull ? "no sound arrives" : NULL;
}
static bool measure(struct mic_state *m)
{
    struct mic_link *l=m->link;
    phase(m,"listen");
    if (m->bad) return false;
    const uint64_t end=now_ms()+m->ms;
    MIC_SET(l->sound.mode,MicMeasure);
    while (now_ms()<end) {
        const char *why=mic_hw_stop();
        if (!why) why=mic_sick(m);
        if (why) return stop(m,why,MicWindows,l->fault_token,l->fault_status,0);
        mic_hw_ms(5);
    }
    MIC_SET(l->sound.mode,MicDrop);
    return true;
}
// Afterwards, when the worker has let go of the numbers.
static bool judge(struct mic_state *m)
{
    const struct mic_levels *l=&m->link->sound.levels;
    m->phase="levels";
    m->frames=l->frames;
    m->nonzero=l->nonzero;
    m->numbers=mic_numbers(l);
    if (m->frames<48ull*m->ms*9/10 || m->frames>48ull*m->ms*11/10) stop(m,"the wrong amount of sound",MicWindows,0,(uint32_t)m->frames,48*m->ms);
    else if (!m->nonzero) stop(m,"nothing but zeros",MicWindows,0,0,1);
    const bool good=!m->bad;
    m->bad=false;
    m->phase="off";
    return good;
}
int mic_run(struct mic_state *m,unsigned level)
{
    if (level<MicLook || level>MicListen) return EINVAL;
    if (level>m->passed+1) return ENXIO;                        // the step before has not passed
    const uint64_t began=now_ms();
    if (level==MicListen) {m->frames=m->nonzero=0;memset(&m->numbers,0,sizeof m->numbers);}
    bool ok=mic_raise(m,level) && (level<MicListen || measure(m));
    const bool back=mic_lower(m);
    if (ok && level==MicListen) ok=judge(m);
    m->took_ms=(unsigned)(now_ms()-began);
    if (ok && back) {
        if (m->passed<level) m->passed=level;
        return 0;
    }
    if (m->passed>=level) m->passed=level-1;
    return EIO;
}

// ---- Settings ----
int mic_get(const struct mic_state *m,unsigned option)
{
    switch (option) {
    case MicInput:return (int)m->input+1;
    case MicGain:return (int)m->gain;
    case MicBoost:return m->boost;
    case MicTime:return (int)m->ms;
    }
    return -1;
}
bool mic_set(struct mic_state *m,unsigned option,int v)
{
    switch (option) {
    case MicInput:if (v<1 || v>MicInputs) return false;m->input=(unsigned)v-1;return true;
    case MicGain:if (v<0 || v>20) return false;m->gain=(unsigned)v;return true;          // 1.5 dB each, 20 is the codec's last
    case MicBoost:if (v<-40 || v>40) return false;m->boost=v;return true;                 // dB in the TX macro
    case MicTime:if (v<100 || v>10000) return false;m->ms=(unsigned)v;return true;
    }
    return false;
}

// ---- Core Audio's side ----
unsigned mic_serve(struct mic_state *m,struct mic_server *s)
{
    const uint64_t now=now_ms();
    const unsigned starts=MIC_GET(s->starts);
    const bool allowed=MIC_GET(s->enabled) && MIC_GET(s->awake),want=allowed && MIC_GET(s->playing);
    if (starts!=s->seen) {s->seen=starts;s->tries=0;s->retry_at=0;}
    if (s->raised) {
        const char *why=mic_sick(m);
        if (want) s->idle_at=0;
        else if (!s->idle_at) s->idle_at=now;
        if (!why && (want || (allowed && now-s->idle_at<MIC_LINGER_MS))) {
            if (now-s->raised_at>10000) s->tries=0;
            return 50;
        }
        if (why) {s->trouble=why;s->retry_at=now+MIC_RETRY_MS;}
        s->raised=false;
        if (!mic_lower(m) && !why) s->trouble=m->down.why;
        return 1;
    }
    if (!want || m->stuck || m->blind || s->tries>=MIC_TRIES) return 0;
    if (now<s->retry_at) return (unsigned)(s->retry_at-now);
    s->tries++;
    if (mic_raise(m,MicListen)) {
        s->raised=true;s->raised_at=now_ms();s->idle_at=0;s->served++;s->trouble=NULL;
        MIC_SET(m->link->sound.mode,MicRecord);
        return 50;
    }
    s->trouble=m->first.why;
    mic_lower(m);
    s->retry_at=now_ms()+MIC_RETRY_MS;
    return 1;
}

// ---- Text ----
struct text {char *out; size_t size,at;};
__attribute__((format(printf,2,3))) static void say(struct text *t,const char *format,...)
{
    va_list v;
    if (t->at>=t->size) return;
    va_start(v,format);
    const int n=vsnprintf(t->out+t->at,t->size-t->at,format,v);
    va_end(v);
    t->at=n<0 || (size_t)n>=t->size-t->at ? t->size : t->at+(size_t)n;
}
static void say_db(struct text *t,const char *name,int tenths)
{
    const unsigned size=(unsigned)(tenths<0 ? -tenths : tenths);
    say(t," %s=%s%u.%u",name,tenths<0 ? "-" : "",size/10,size%10);
}
static void say_stop(struct text *t,const char *name,const struct mic_stop *s)
{
    if (!s->why) return;
    say(t," %s=\"%s: %s\"",name,s->phase ? s->phase : "?",s->why);
    if (s->window<MicWindows) say(t," at %s+0x%x got=0x%x want=0x%x",mic_window_name[s->window],s->reg,s->got,s->want);
    else if (s->reg || s->got || s->want) say(t," (0x%x got=0x%x want=0x%x)",s->reg,s->got,s->want);
}
static void say_parts(struct text *t,uint32_t up)
{
    for (unsigned i=0;i<PARTS;i++) if (up&1u<<i) say(t," [%s]",parts[i].name);
}
void mic_summary(const struct mic_state *m,char *out,size_t size)
{
    struct text t={out,size,0};
    const struct mic_link *l=m->link;
    if (size) *out=0;
    say(&t,"passed=%u last=%u phase=%s runs=%u ms=%u input=%s gain=%u boost=%d dsp=%s",m->passed,m->level,m->phase ? m->phase : "never ran",
        m->runs,m->took_ms,input(m)->name,m->gain,m->boost,MIC_GET(l->online) ? "up" : "down");
    say_stop(&t,"stop",&m->first);
    say_stop(&t,"undo",&m->down);
    if (m->up && m->phase && !strcmp(m->phase,"off")) {say(&t," left:");say_parts(&t,m->up);}
    if (m->stuck || m->blind) say(&t," NEEDS A REBOOT (%s)",m->blind ? "the DSP link is gone" : "the DSP did not answer");
    if (m->frames) {
        say(&t," frames=%llu nonzero=%llu dBFS:",(unsigned long long)m->frames,(unsigned long long)m->nonzero);
        say_db(&t,"peak",m->numbers.peak);
        say_db(&t,"rms",m->numbers.rms);
        say_db(&t,"1000Hz",m->numbers.tone[0]);
        say_db(&t,"900Hz",m->numbers.tone[1]);
        say_db(&t,"1100Hz",m->numbers.tone[2]);
    }
}
void mic_detail(const struct mic_state *m,char *out,size_t size)
{
    struct text t={out,size,0};
    const struct mic_link *l=m->link;
    if (size) *out=0;
    for (unsigned r=0;r<MicRails;r++)
        say(&t,"%s at 0x%x: our vote before %u mV on=%u mode=%u, now %u mV on=%u mode=%u\n",rail_name[r],m->rail[r],
            m->vote[r][0],m->vote[r][1],m->vote[r][2],m->now[r][0],m->now[r][1],m->now[r][2]);
    say(&t,"gpio43 before cfg=0x%x io=0x%x\n",m->reset_cfg,m->reset_io);
    say(&t,"bus pins before 0x%x 0x%x 0x%x 0x%x slew=0x%x\n",m->pin[0],m->pin[1],m->pin[2],m->pin[3],m->pin[4]);
    say(&t,"SoundWire version=0x%x queue=%u device=%u id=%08x/%04x codec chip=0x%x\n",m->version,m->depth,m->device,m->id[0],m->id[1],m->chip);
    say(&t,"read back differently: %u",m->odd);
    if (m->odd) say(&t,", first 0x%x got=0x%x want=0x%x",m->odd_reg,m->odd_got,m->odd_want);
    say(&t,"\nDSP link: state=%u hot=%u lost=%u buffers sent=%u done=%u empty=%u fault=%u token=0x%x status=0x%x handle=0x%x\n",MIC_GET(l->state),
        MIC_GET(l->hot),MIC_GET(l->lost),MIC_GET(l->sent),MIC_GET(l->done),l->returned,MIC_GET(l->fault),l->fault_token,l->fault_status,m->handle);
    say(&t,"short buffers since the boot: %u, the last with %u bytes, token 0x%x\n",mic_link_short.count,mic_link_short.bytes,mic_link_short.token);
    say(&t,"ring: seed=%u jumps=%u gaps=%u\n",MIC_GET(l->sound.seed),l->sound.jumps,l->sound.gaps);
    say(&t,"taken now:");
    say_parts(&t,m->up);
    say(&t,"\n");
}
