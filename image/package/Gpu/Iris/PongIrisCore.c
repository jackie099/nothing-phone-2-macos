// SPDX-License-Identifier: BSD-2-Clause-Patent
// Clocks, power and votes of the video decoder, and the ladder of operations: plain C, no kernel calls, so that test/ runs exactly
// this file against a register model. PongIrisRoute.h has the SMMU and the memory, PongIrisVideo.h the firmware and the decoding.
#include "PongIris.h"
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

const uint64_t iris_base[IrisWindows]={
    [IrisGcc]=0x00100000, [IrisCc]=0x0aaf0000, [IrisVpu]=0x0aa00000, [IrisRsc]=0x17a20000, [IrisDb]=0x80860000, [IrisSmmu]=0x15000000,
};
const char *const iris_window_name[IrisWindows]={
    [IrisGcc]="gcc", [IrisCc]="videocc", [IrisVpu]="vpu", [IrisRsc]="rsc", [IrisDb]="cmd-db", [IrisSmmu]="smmu",
};
const struct iris_page iris_pages[IRIS_PAGES]={
    {IrisGcc,0x00140000,0x4000},{IrisCc,0x0aaf0000,0x4000},{IrisCc,0x0aaf8000,0x4000},
    // The video block's processor, wrapper, TrustZone wrapper and always-on part. The rest of its 960 KiB is the firmware's.
    {IrisVpu,0x0aaa0000,0x4000},{IrisVpu,0x0aab0000,0x4000},{IrisVpu,0x0aac0000,0x4000},{IrisVpu,0x0aae0000,0x4000},
    {IrisRsc,0x17a20000,0x4000},{IrisDb,0x80860000,0x20000},{IrisSmmu,0x15000000,0x100000},
};

// GCC (gcc-sm8450.c). Linux keeps the first two on forever.
enum {GccAhb=0x42004, GccXo=0x42028, GccAxi=0x42018};
// VIDEOCC (videocc-sm8450.c). An RCG has CMD at +0 and CFG at +4. Linux keeps CcAhb, CcXo and CcSleep on forever.
enum {Rcg=0x8000, CtlGdsc=0x804c, ClkCtl=0x8064, DivCtl=0x806c, CoreGdsc=0x809c, ClkCore=0x80b0, DivCore=0x80b8, CcAhb=0x80e4, CcXo=0x8114, CcSleep=0x8130};
// PLL0 (clk-alpha-pll.c, Lucid OLE), at the start of VIDEOCC
enum {PllMode=0, PllOpmode=4, PllState=8, PllStatus=0xc, PllL=0x10, PllAlpha=0x14, PllUser=0x18, PllUserU=0x1c, PllConfig=0x20, PllConfigU=0x24,
      PllConfigU1=0x28, PllTest=0x2c, PllTestU=0x30, PllTestU1=0x34, PllTestU2=0x38};
// DRV2 active TCS 0-2. Never look at 3-7, they belong to sleep and wake.
enum {TcsIrq=0xd00, TcsPending=0xd04, TcsAck=0xd08, TcsSpan=0x2a0, TcsWait=0x10, TcsCtl=0x14, TcsIdle=0x18, TcsEnable=0x1c,
      TcsCmd=0x30, TcsAddr=0x34, TcsData=0x38, TcsDone=0x3c, TcsAnswer=0x40, TcsSlots=3};
#define TCS_ARM (1u<<16)
#define TCS_GO (1u<<24)
#define TCS_DONE 0x10100u

struct iris_reg {uint8_t window; bool write; uint32_t first,last;};
#define TCS(i) {IrisRsc,true,TcsIrq+TcsSpan*(i)+TcsWait,TcsIrq+TcsSpan*(i)+TcsCtl},{IrisRsc,false,TcsIrq+TcsSpan*(i)+TcsIdle,TcsIrq+TcsSpan*(i)+TcsIdle}, \
    {IrisRsc,true,TcsIrq+TcsSpan*(i)+TcsEnable,TcsIrq+TcsSpan*(i)+TcsEnable},{IrisRsc,true,TcsIrq+TcsSpan*(i)+TcsCmd,TcsIrq+TcsSpan*(i)+TcsData}, \
    {IrisRsc,false,TcsIrq+TcsSpan*(i)+TcsDone,TcsIrq+TcsSpan*(i)+TcsAnswer}
static const struct iris_reg registers[]={
    {IrisGcc,true,GccAhb,GccAhb},{IrisGcc,true,GccXo,GccXo},{IrisGcc,true,GccAxi,GccAxi},
    {IrisCc,true,PllMode,PllOpmode},{IrisCc,false,PllState,PllStatus},{IrisCc,true,PllL,PllTestU2},{IrisCc,true,Rcg,Rcg+4},
    {IrisCc,true,CtlGdsc,CtlGdsc},{IrisCc,true,ClkCtl,ClkCtl},{IrisCc,false,DivCtl,DivCtl},{IrisCc,true,CoreGdsc,CoreGdsc},
    {IrisCc,true,ClkCore,ClkCore},{IrisCc,false,DivCore,DivCore},{IrisCc,true,CcAhb,CcAhb},{IrisCc,true,CcXo,CcXo},{IrisCc,true,CcSleep,CcSleep},
    // What IrisVpu.c uses, one by one.
    {IrisVpu,true,0xa001c,0xa001c},{IrisVpu,true,0xa0048,0xa0048},{IrisVpu,false,0xa004c,0xa004c},{IrisVpu,true,0xa0050,0xa005c},{IrisVpu,true,0xa0064,0xa0068},
    {IrisVpu,true,0xa0148,0xa0148},{IrisVpu,true,0xa0150,0xa0150},{IrisVpu,true,0xa0168,0xa0168},
    {IrisVpu,false,0xb000c,0xb000c},{IrisVpu,true,0xb0010,0xb0010},{IrisVpu,true,0xb0054,0xb0054},{IrisVpu,false,0xb0058,0xb0058},{IrisVpu,true,0xb005c,0xb005c},
    {IrisVpu,false,0xb0060,0xb0060},{IrisVpu,true,0xb0088,0xb0088},{IrisVpu,false,0xc0010,0xc0010},{IrisVpu,true,0xc0014,0xc0018},
    {IrisVpu,true,0xe0000,0xe0000},{IrisVpu,false,0xe0004,0xe0004},
    {IrisRsc,false,0,0},{IrisRsc,false,0xc,0xc},{IrisRsc,true,TcsIrq,TcsIrq},{IrisRsc,false,TcsPending,TcsPending},{IrisRsc,true,TcsAck,TcsAck},
    TCS(0),TCS(1),TCS(2),
    {IrisDb,false,0,0x1fffc},
};
#undef TCS
static bool smmu_allowed(uint32_t offset,bool write);           // PongIrisRoute.h: reads for the survey, writes only to our groups and bank
bool iris_allowed(unsigned window,uint32_t offset,bool write)
{
    if (offset&3) return false;
    if (window==IrisSmmu) return smmu_allowed(offset,write);
    for (size_t i=0;i<sizeof registers/sizeof *registers;i++) {
        const struct iris_reg *r=&registers[i];
        if (r->window==window && offset>=r->first && offset<=r->last) return r->write || !write;
    }
    return false;
}

// ---- Settings ----
// Core clock: a third of PLL0, behind a fixed divider. The voltage each rate needs is from Linux' table for this chip: SVS_L1 on
// MXC is enough for all three. 444 MHz is left out: it wants NOM there, more than this driver asks for.
static const struct {uint32_t mhz,l,alpha,mmcx;} rates[]={
    {240,0x25,0x8000,64},               // 19.2 MHz x 37.5     = 720
    {338,0x34,0xd000,128},              //            52.8125  = 1014
    {366,0x39,0x3000,192},              //            57.1875  = 1098
};
static uint32_t options[IrisOptions]={[IrisRate]=240,[IrisDebug]=0xb};
bool iris_set(unsigned option,uint32_t value)
{
    bool ok=option==IrisDebug && value<=0x1f;
    for (unsigned i=0;i<sizeof rates/sizeof *rates;i++) ok|=option==IrisRate && value==rates[i].mhz;
    if (ok) __atomic_store_n(&options[option],value,__ATOMIC_RELAXED);
    return ok;
}
uint32_t iris_get(unsigned option) {return option<IrisOptions ? __atomic_load_n(&options[option],__ATOMIC_RELAXED) : 0;}
static unsigned rate;                   // index, taken at the start of an operation
static uint32_t stop_wanted;
void iris_stop(void) {__atomic_store_n(&stop_wanted,1,__ATOMIC_RELEASE);}

// ---- Access. After the first trouble c->bad is set and nothing more is read or written until someone clears it. ----
static bool stop(struct iris_state *c,const char *why,unsigned window,uint32_t reg,uint32_t got,uint32_t want)
{
    struct iris_stop_at *s=c->lowering ? &c->down : &c->up;
    if (!s->why) *s=(struct iris_stop_at){.phase=c->phase,.why=why,.window=(uint8_t)window,.reg=reg,.got=got,.want=want};
    c->bad=true;
    return false;
}
// The video block has registers only while its controller has power and clocks. Without them an access can reset the phone.
static bool reachable(struct iris_state *c,unsigned window,uint32_t reg)
{
    return window!=IrisVpu || c->ctl_on || stop(c,"the video block has no power",window,reg,0,0);
}
static uint32_t rd(struct iris_state *c,unsigned window,uint32_t reg)
{
    uint32_t v=~0u;
    if (c->bad || !reachable(c,window,reg)) return ~0u;
    if (!iris_allowed(window,reg,false)) {stop(c,"register is not on the list",window,reg,0,0);return ~0u;}
    if (iris_hw_read(window,reg,&v)) {stop(c,"read fault",window,reg,0,0);return ~0u;}
    // No clock register is all ones. Most of them are written back with one bit changed, and that must not happen to such an answer.
    if (v==~0u && (window==IrisGcc || window==IrisCc)) stop(c,"clock register reads all ones",window,reg,v,0);
    return v;
}
static void wr(struct iris_state *c,unsigned window,uint32_t reg,uint32_t v)
{
    if (c->bad || !reachable(c,window,reg)) return;
    if (!iris_allowed(window,reg,true)) stop(c,"register is not on the list",window,reg,0,v);
    else if (iris_hw_write(window,reg,v)) stop(c,"write fault",window,reg,0,v);
}
static bool poll(struct iris_state *c,unsigned window,uint32_t reg,uint32_t mask,uint32_t want,unsigned us,const char *why)
{
    uint32_t v=0;
    for (unsigned t=0;;t+=2) {
        v=rd(c,window,reg);
        if (c->bad) return false;
        if ((v&mask)==want) return true;
        if (t>=us) return stop(c,why,window,reg,v,want);
        iris_hw_us(2);
    }
}
static bool set(struct iris_state *c,unsigned window,uint32_t reg,uint32_t v,uint32_t mask)
{
    wr(c,window,reg,v);
    return poll(c,window,reg,mask,v&mask,100,"value did not stick");
}
// Is the desktop still in charge, and does the owner still want this?
static bool wanted(struct iris_state *c)
{
    if (c->bad) return false;
    const char *why=c->lowering ? NULL : c->serving ? iris_hw_leave(false) : iris_hw_stop();
    return !why || stop(c,why,IrisWindows,0,0,0);
}
// Names the step. `drain` lets the console empty first.
static bool phase(struct iris_state *c,const char *name,bool drain)
{
    c->phase=name;
    if (!c->serving) iris_hw_say(name,drain);           // a drain takes 20 ms, a program should not wait for a dozen of them
    return wanted(c);
}

// ---- Command database ----
static const struct {uint32_t id[2]; uint8_t type;} votes[IrisVotes]={
    [IrisVoteMxc]={{0x2e63786d,0x006c766c},3},          // "mxc.lvl"
    [IrisVoteMmcx]={{0x78636d6d,0x6c766c2e},3},         // "mmcx.lvl"
    [IrisVoteMm1]={{0x00314d4d,0},5},                   // "MM1", the multimedia network
};
static bool resolve(struct iris_state *c)
{
    const uint32_t version=rd(c,IrisDb,0),magic=rd(c,IrisDb,4);
    if (!c->bad && (!version || version==~0u || magic!=0x0c0330db)) return stop(c,"no command database",IrisDb,4,magic,0x0c0330db);
    uint32_t address[IrisVotes]={0};
    for (uint32_t h=8;h<136 && !c->bad;h+=16) {
        const uint32_t head=rd(c,IrisDb,h),meta=rd(c,IrisDb,h+4),type=head&0xffff,aux=144+(meta&0xffff),count=meta>>16;
        if (c->bad || !type) break;
        if (type!=3 && type!=5) continue;
        uint32_t at=144+(head>>16);
        if ((at&3) || !count || count>(0x20000-at)/24) return stop(c,"command database layout",IrisDb,h,head,0);
        for (uint32_t i=0;i<count && !c->bad;i++,at+=24) {
            const uint32_t id0=rd(c,IrisDb,at),id1=rd(c,IrisDb,at+4);
            for (unsigned v=0;v<IrisVotes;v++) {
                if (votes[v].type!=type || votes[v].id[0]!=id0 || votes[v].id[1]!=id1) continue;
                const uint32_t a=rd(c,IrisDb,at+16),data=rd(c,IrisDb,at+20);
                if (address[v]) return stop(c,"resource is listed twice",IrisDb,at,a,address[v]);
                if ((a&0xffff0003)!=type<<16) return stop(c,"resource address",IrisDb,at+16,a,type<<16);
                address[v]=a;
                if (type!=3) continue;
                const uint32_t from=aux+(data>>16),bytes=data&0xffff;
                if ((from&1) || !bytes || (bytes&1) || bytes>32 || from+bytes>0x20000) return stop(c,"level table",IrisDb,at+20,data,0);
                c->levels[v]=0;
                for (unsigned n=0;n<bytes/2;n++) {
                    const uint32_t p=from+2*n,word=rd(c,IrisDb,p&~3u),level=p&2 ? word>>16 : word&0xffff;
                    if (n && !level) break;             // zero-padded
                    c->level[v][n]=level;
                    c->levels[v]=n+1;
                }
            }
        }
    }
    if (c->bad) return false;
    for (unsigned v=0;v<IrisVotes;v++) {
        if (!address[v]) return stop(c,"resource is missing",IrisDb,0,v,0);
        c->address[v]=address[v];
    }
    // SVS_L1 (192) covers every rate offered here. It is also the lowest level above RETENTION that MXC has on this phone, and the
    // one that the camera driver asks for.
    c->mxc_target=0;
    for (unsigned n=c->levels[IrisVoteMxc];n--;) if (c->level[IrisVoteMxc][n]>=192) c->mxc_target=n;
    return c->mxc_target && c->level[IrisVoteMxc][c->mxc_target]<=192 ? true : stop(c,"mxc.lvl has no svs_l1 entry",IrisDb,0,c->mxc_target,192);
}

// ---- RPMh votes: one command per transaction, every staged word read back, the slot left as found. As in PongCameraCore.c ----
static bool tcs_run(struct iris_state *c,uint32_t address,uint32_t data,uint32_t *answer)
{
    const uint32_t pending=rd(c,IrisRsc,TcsPending);
    unsigned slot=TcsSlots;
    for (unsigned i=0;i<TcsSlots;i++) {
        const uint32_t t=TcsIrq+TcsSpan*i,idle=rd(c,IrisRsc,t+TcsIdle),ctl=rd(c,IrisRsc,t+TcsCtl),on=rd(c,IrisRsc,t+TcsEnable);
        if (c->bad) return false;
        if (c->tcs_lost&(1u<<i)) continue;
        if (!idle || idle==~0u || (ctl&TCS_GO)) return stop(c,"another owner's command is in flight",IrisRsc,t+TcsCtl,ctl,0);
        if (!(pending&(1u<<i)) && !ctl && !on) slot=i;
    }
    if (slot==TcsSlots) return stop(c,"no free voting slot",IrisRsc,TcsPending,pending,0);
    const uint32_t t=TcsIrq+TcsSpan*slot,bit=1u<<slot,op=answer ? 0x108u : 0x10108u;
    const uint32_t irq=rd(c,IrisRsc,TcsIrq),wait=rd(c,IrisRsc,t+TcsWait);
    uint32_t saved[3];
    for (unsigned i=0;i<3;i++) saved[i]=rd(c,IrisRsc,t+TcsCmd+4*i);
    if (!c->bad && (irq==~0u || wait==~0u)) stop(c,"voting block does not answer",IrisRsc,TcsIrq,irq,0);
    if (c->bad) return false;
    bool fired=false,done=false;
    set(c,IrisRsc,TcsIrq,irq&~bit,~0u);
    set(c,IrisRsc,t+TcsCmd,op,~0u);
    set(c,IrisRsc,t+TcsAddr,address,~0u);
    if (!answer) set(c,IrisRsc,t+TcsData,data,~0u);
    set(c,IrisRsc,t+TcsWait,1,~0u);
    set(c,IrisRsc,t+TcsEnable,1,~0u);
    // The complete command once more before it can leave.
    poll(c,IrisRsc,t+TcsCmd,~0u,op,0,"staged command changed");
    poll(c,IrisRsc,t+TcsAddr,~0u,address,0,"staged command changed");
    if (!answer) poll(c,IrisRsc,t+TcsData,~0u,data,0,"staged command changed");
    poll(c,IrisRsc,TcsPending,bit,0,0,"voting slot became busy");
    set(c,IrisRsc,t+TcsCtl,TCS_ARM,~0u);
    if (!c->bad) {
        bool progress=(rd(c,IrisRsc,t+TcsDone)&TCS_DONE)!=TCS_DONE;
        uint32_t status=0;
        if (!c->bad) {
            fired=true;
            wr(c,IrisRsc,t+TcsCtl,TCS_ARM|TCS_GO);
        }
        for (unsigned n=0;n<10000 && !c->bad;n++) {        // 100 ms
            const uint32_t idle=rd(c,IrisRsc,t+TcsIdle);
            status=rd(c,IrisRsc,t+TcsDone);
            if (c->bad) break;
            if (!idle || (status&TCS_DONE)!=TCS_DONE) progress=true;
            else if (progress || (rd(c,IrisRsc,TcsPending)&bit)) {done=!c->bad;break;}
            iris_hw_us(10);
        }
        if (fired && !done) {
            c->tcs_lost|=bit;
            return stop(c,"vote completion uncertain, slot kept",IrisRsc,t+TcsDone,status,TCS_DONE);
        }
        if (answer) *answer=rd(c,IrisRsc,t+TcsAnswer);
    }
    // Put the slot back, also after a refused command. Trouble here takes the slot out of use.
    const bool failed=c->bad;
    c->bad=false;
    if (fired) set(c,IrisRsc,t+TcsCtl,TCS_ARM,~0u);
    set(c,IrisRsc,t+TcsCtl,0,~0u);
    set(c,IrisRsc,t+TcsEnable,0,~0u);
    if (fired) wr(c,IrisRsc,TcsAck,bit);
    for (unsigned i=0;i<3;i++) set(c,IrisRsc,t+TcsCmd+4*i,saved[i],~0u);
    set(c,IrisRsc,t+TcsWait,wait,~0u);
    if (!c->bad) {
        const uint32_t now=rd(c,IrisRsc,TcsIrq);
        set(c,IrisRsc,TcsIrq,(now&~bit)|(irq&bit),bit);
    }
    if (c->bad) c->tcs_lost|=bit;
    c->bad|=failed;
    return !c->bad;
}
static bool tcs(struct iris_state *c,uint32_t address,uint32_t data,uint32_t *answer)
{
    if (c->bad) return false;
    if (!iris_hw_lease()) return stop(c,"voting slots are held by another driver",IrisRsc,0,0,0);
    const bool ok=tcs_run(c,address,data,answer);
    iris_hw_unlease();
    return ok;
}
// Our own vote for a level: its index. A bandwidth vote (MM1) is never read, what the hardware answers to that is not known.
static uint32_t vote_read(struct iris_state *c,unsigned v)
{
    uint32_t answer=~0u;
    if (v>IrisVoteMmcx) {stop(c,"this vote is not read",IrisRsc,c->address[v],v,0);return ~0u;}
    if (!tcs(c,c->address[v],0,&answer)) return ~0u;
    if (answer>=c->levels[v]) {stop(c,"vote is not a level",IrisRsc,c->address[v],answer,c->levels[v]);return ~0u;}
    return answer;
}
#define MM1_ON 0x60000001u          // commit, valid, and the enable bit: what Linux sends for any bandwidth on this node
// The only door for a vote. MMCX has no case here, and MXC can only go up, to svs_l1.
static bool vote_write(struct iris_state *c,unsigned v,uint32_t value)
{
    const bool ok=(v==IrisVoteMxc && value==c->mxc_target && c->item[IrisItemMxc].known && value>c->item[IrisItemMxc].before[0]) ||
        (v==IrisVoteMm1 && value==MM1_ON);
    if (!ok) return stop(c,"this vote is not allowed",IrisRsc,c->address[v],value,0);
    return tcs(c,c->address[v],value,NULL);
}

// ---- Look: fills in `before`, or `now` for the check at the end ----
#define COUNT(a) (sizeof(a)/sizeof *(a))
#define CFG_SOURCE 0x0000371fu      // mode, source, divider: all zero is the 19.2 MHz crystal, undivided
#define CFG_PARENT 0x700u
#define CFG_PLL0 0x101u             // source 1, divided by one
#define RCG_BUSY 0xf3u              // CMD: update, forced root, and the four "changed but not loaded" bits
#define CBCR_OFF (1u<<31)
#define CBCR_GATED 2u               // the hardware gates it by itself, CBCR_OFF then says nothing
#define AXI_RESET 4u
#define GDSC_ON (1u<<31)
#define GDSC_WAITS 0x00fff000u
#define GDSC_MASK (GDSC_ON|GDSC_WAITS|7u)
#define GDSC_LINUX 0x00226000u      // the three waits 2/2/6, collapse and hardware control by register
#define GDSC_RETAIN (1u<<11)
#define GDSC_HW 2u
#define PLL_OUT 1u
#define PLL_RESET_N 4u
#define PLL_LOCKED (1u<<31)
#define PLL_OUTPUTS 7u
#define PLL_VOTED (1u<<25)

static void keep(struct iris_state *c,unsigned item,bool first,unsigned word,uint32_t v)
{
    struct iris_item_state *s=&c->item[item];
    s->now[word]=v;
    if (first) s->before[word]=v;
}
static bool undone(const struct iris_state *c,unsigned item) {return c->item[item].touched && c->item[item].end!=IrisRestored;}
static void begin(struct iris_state *c,unsigned item) {c->item[item].touched=true;c->item[item].end=IrisUntouched;}
static bool runs(uint32_t cbcr) {return (cbcr&1) && (!(cbcr&CBCR_OFF) || (cbcr&CBCR_GATED));}

// The five clocks that registers hang off. Linux turns them on at boot and never off, so that is what happens here if the
// bootloader left one off: it stays on until reboot. Without the first two an access to VIDEOCC could reset the phone.
static const struct {uint8_t item,window; uint32_t reg;} standing[]={
    {IrisItemGccAhb,IrisGcc,GccAhb},{IrisItemGccXo,IrisGcc,GccXo},{IrisItemCcAhb,IrisCc,CcAhb},{IrisItemCcXo,IrisCc,CcXo},{IrisItemCcSleep,IrisCc,CcSleep}};
static bool stand(struct iris_state *c,unsigned first,unsigned end)
{
    for (unsigned i=first;i<end && !c->bad;i++) {
        const unsigned item=standing[i].item,window=standing[i].window;
        const uint32_t v=rd(c,window,standing[i].reg);
        if (c->bad) break;
        keep(c,item,!c->item[item].known,0,v);
        c->item[item].known=true;
        if (runs(v)) continue;
        begin(c,item);
        wr(c,window,standing[i].reg,v|1);
        for (unsigned t=0;t<200 && !c->bad && !runs(rd(c,window,standing[i].reg));t+=2) iris_hw_us(2);
        const uint32_t now=rd(c,window,standing[i].reg);
        keep(c,item,false,0,now);
        // Linux writes the three inside VIDEOCC once and never looks. On this phone the first one, 0x80e4, reads 0 before and after
        // (2026-12-22), so they only count as sent. That writes arrive in VIDEOCC is shown by the first words of PLL0, which are read back.
        if (!c->bad && window==IrisGcc && !runs(now)) stop(c,"bus clock did not start",window,standing[i].reg,now,1);
    }
    return !c->bad;
}

static bool route_look(struct iris_state *c);
static bool route(struct iris_state *c,bool (*what)(struct iris_state *));
static bool survey_look(struct iris_state *c)
{
    if (!phase(c,"gcc",false)) return false;
    for (unsigned i=0;i<2;i++) keep(c,standing[i].item,true,0,rd(c,IrisGcc,standing[i].reg));
    keep(c,IrisItemGccAxi,true,0,rd(c,IrisGcc,GccAxi));
    if (!c->bad && (c->item[IrisItemGccAxi].before[0]&(1u|AXI_RESET))) return stop(c,"the video bus clock is in use",IrisGcc,GccAxi,c->item[IrisItemGccAxi].before[0],0);
    c->item[IrisItemGccAxi].known=!c->bad;
    if (!phase(c,"command-db",false) || !resolve(c) || !phase(c,"voting-block",false)) return false;
    c->rsc_version=rd(c,IrisRsc,0);
    c->rsc_caps=rd(c,IrisRsc,0xc);
    if (!c->bad && (c->rsc_version!=0x20700 || c->rsc_caps==~0u || ((c->rsc_caps>>12)&63)<8 || (c->rsc_caps>>27)<3))
        return stop(c,"voting block layout",IrisRsc,0,c->rsc_version,0x20700);
    if (!phase(c,"smmu",false) || !route(c,route_look)) return false;
    // Its address only. The secure world may already guard it, so nothing reads it.
    if (iris_hw_memory_start()<IRIS_CARVEOUT+IRIS_CARVEOUT_BYTES) return stop(c,"macOS uses the firmware's memory",IrisWindows,0,(uint32_t)iris_hw_memory_start(),0);
    return !c->bad;
}
static bool survey_votes(struct iris_state *c)
{
    if (!phase(c,"votes",true)) return false;
    keep(c,IrisItemMxc,true,0,vote_read(c,IrisVoteMxc));
    c->mmcx=vote_read(c,IrisVoteMmcx);
    if (c->bad) return false;
    c->item[IrisItemMxc].known=true;
    // The display's rail. The display driver of the bootloader left our vote high, and nobody lowers it. We only depend on it.
    if (c->level[IrisVoteMmcx][c->mmcx]<rates[rate].mmcx)
        return stop(c,"mmcx.lvl is too low for this clock",IrisRsc,c->address[IrisVoteMmcx],c->level[IrisVoteMmcx][c->mmcx],rates[rate].mmcx);
    return true;
}
static void pll_look(struct iris_state *c,bool first)
{
    static const uint8_t reg[4]={PllMode,PllOpmode,PllUser,PllL};
    for (unsigned i=0;i<4;i++) keep(c,IrisItemPll,first,i,rd(c,IrisCc,reg[i]));
}
static void pll_words(struct iris_state *c,uint32_t *to) {for (unsigned i=0;i<IRIS_PLL_WORDS;i++) to[i]=rd(c,IrisCc,4*i);}
static bool survey_clocks(struct iris_state *c)
{
    if (!phase(c,"video-clocks",true) || !stand(c,0,2)) return false;
    pll_words(c,c->pll_before);
    pll_look(c,true);
    keep(c,IrisItemRcg,true,0,rd(c,IrisCc,Rcg+4));
    keep(c,IrisItemRcg,true,1,rd(c,IrisCc,Rcg));
    keep(c,IrisItemClkCtl,true,0,rd(c,IrisCc,ClkCtl));
    keep(c,IrisItemClkCore,true,0,rd(c,IrisCc,ClkCore));
    keep(c,IrisItemCtl,true,0,rd(c,IrisCc,CtlGdsc));
    keep(c,IrisItemCore,true,0,rd(c,IrisCc,CoreGdsc));
    c->dividers[0]=rd(c,IrisCc,DivCore);
    c->dividers[1]=rd(c,IrisCc,DivCtl);
    for (unsigned i=2;i<COUNT(standing);i++) {
        const uint32_t v=rd(c,IrisCc,standing[i].reg);
        keep(c,standing[i].item,!c->item[standing[i].item].known,0,v);
    }
    if (c->bad) return false;
    const struct iris_item_state *s=c->item;
    const uint32_t *p=s[IrisItemPll].before;
    if (p[0]==~0u || (p[0]&(PLL_OUT|PLL_LOCKED)) || (p[1]&7) || (p[2]&PLL_VOTED)) return stop(c,"PLL0 is not off",IrisCc,PllMode,p[0],0);
    if (s[IrisItemRcg].before[0]&CFG_SOURCE) return stop(c,"clock source is not the crystal",IrisCc,Rcg+4,s[IrisItemRcg].before[0],0);
    if (s[IrisItemRcg].before[1]&RCG_BUSY) return stop(c,"clock source has an unfinished change",IrisCc,Rcg,s[IrisItemRcg].before[1],0);
    if (s[IrisItemClkCtl].before[0]&5) return stop(c,"a video clock is already on",IrisCc,ClkCtl,s[IrisItemClkCtl].before[0],0);
    if (s[IrisItemClkCore].before[0]&5) return stop(c,"a video clock is already on",IrisCc,ClkCore,s[IrisItemClkCore].before[0],0);
    // Off, by register. The three waits may be the firmware's or Linux'.
    if ((s[IrisItemCtl].before[0]&(GDSC_ON|1))!=1) return stop(c,"MVS0C is not off",IrisCc,CtlGdsc,s[IrisItemCtl].before[0],1);
    if ((s[IrisItemCore].before[0]&(GDSC_ON|1))!=1) return stop(c,"MVS0 is not off",IrisCc,CoreGdsc,s[IrisItemCore].before[0],1);
    for (unsigned i=IrisItemPll;i<=IrisItemCore;i++) c->item[i].known=true;
    return true;
}

// ---- Single changes. Each marks its item as touched before the first write. ----
static bool raise_mxc(struct iris_state *c)
{
    struct iris_item_state *s=&c->item[IrisItemMxc];
    if (c->bad || s->before[0]>=c->mxc_target) return !c->bad;
    if (!phase(c,"mxc",true)) return false;
    begin(c,IrisItemMxc);
    vote_write(c,IrisVoteMxc,c->mxc_target);
    s->now[0]=vote_read(c,IrisVoteMxc);
    if (!c->bad && s->now[0]!=c->mxc_target) stop(c,"mxc.lvl vote did not take",IrisRsc,c->address[IrisVoteMxc],s->now[0],c->mxc_target);
    iris_hw_ms(1);
    return !c->bad;
}
static bool raise_mm1(struct iris_state *c)
{
    struct iris_item_state *s=&c->item[IrisItemMm1];
    if (c->bad || s->now[0]==MM1_ON) return !c->bad;            // sent earlier in this boot
    if (!phase(c,"mm1",true)) return false;
    begin(c,IrisItemMm1);
    if (vote_write(c,IrisVoteMm1,MM1_ON)) s->now[0]=MM1_ON;
    s->known=true;
    return !c->bad;
}
static const uint32_t pll_values[][2]={
    // Two calibration numbers stand above L in the same register. The rest is this chip's own set in Linux (sm8475_video_cc_pll0_config);
    // PLL0 of the camera block has the same type and values and runs with them on this phone.
    {PllConfig,0x20485699},{PllConfigU,0x00182261},{PllConfigU1,0x82aa299c},{PllUser,0},{PllUserU,5},{PllTest,0},{PllTestU,3},{PllTestU1,0x9000},{PllTestU2,0x34}};
static bool pll_on(struct iris_state *c)
{
    if (!phase(c,"pll0-on",true)) return false;
    const uint32_t l=rates[rate].l|0x44440000u;
    begin(c,IrisItemPll);
    wr(c,IrisCc,PllL,l);
    wr(c,IrisCc,PllAlpha,rates[rate].alpha);
    for (unsigned i=0;i<COUNT(pll_values);i++) wr(c,IrisCc,pll_values[i][0],pll_values[i][1]);
    c->pll_set=0;                       // only noted: the lock decides
    for (unsigned i=0;i<COUNT(pll_values);i++) if (rd(c,IrisCc,pll_values[i][0])!=pll_values[i][1]) c->pll_set|=1u<<pll_values[i][0]/4;
    poll(c,IrisCc,PllL,~0u,l,0,"PLL0 did not take its rate");
    poll(c,IrisCc,PllAlpha,0xffff,rates[rate].alpha,0,"PLL0 did not take its rate");
    wr(c,IrisCc,PllMode,rd(c,IrisCc,PllMode)&~PLL_OUT);
    wr(c,IrisCc,PllOpmode,0);
    wr(c,IrisCc,PllMode,rd(c,IrisCc,PllMode)|PLL_RESET_N);
    wr(c,IrisCc,PllOpmode,1);
    c->pll_us=0;
    while (!c->bad && !(rd(c,IrisCc,PllMode)&PLL_LOCKED)) {
        if (c->pll_us>=2000) {pll_words(c,c->pll_run);return stop(c,"PLL0 did not lock",IrisCc,PllMode,c->pll_run[0],PLL_LOCKED);}
        iris_hw_us(2);
        c->pll_us+=2;
    }
    wr(c,IrisCc,PllUser,rd(c,IrisCc,PllUser)|PLL_OUTPUTS);
    wr(c,IrisCc,PllMode,rd(c,IrisCc,PllMode)|PLL_OUT);
    poll(c,IrisCc,PllUser,PLL_OUTPUTS,PLL_OUTPUTS,0,"PLL0 has no output");
    poll(c,IrisCc,PllMode,PLL_LOCKED|PLL_RESET_N|PLL_OUT,PLL_LOCKED|PLL_RESET_N|PLL_OUT,0,"PLL0 did not stay locked");
    pll_words(c,c->pll_run);
    pll_look(c,false);
    return !c->bad;
}
static bool pll_off(struct iris_state *c)
{
    // A new setting that was written but never loaded counts as the old one.
    const uint32_t cfg=rd(c,IrisCc,Rcg+4),cmd=rd(c,IrisCc,Rcg);
    if (c->bad || (cfg&CFG_PARENT) || (cmd&RCG_BUSY)) return stop(c,"a clock still runs from PLL0, it stays on",IrisCc,Rcg+4,cfg,cmd);
    wr(c,IrisCc,PllMode,rd(c,IrisCc,PllMode)&~PLL_OUT);
    wr(c,IrisCc,PllUser,rd(c,IrisCc,PllUser)&~PLL_OUTPUTS);
    if (!set(c,IrisCc,PllOpmode,0,7)) return false;
    // It is in standby now, so its other words can go back as well. A word that will not is only noted.
    for (unsigned i=PllL/4;i<IRIS_PLL_WORDS;i++) wr(c,IrisCc,4*i,c->pll_before[i]);
    wr(c,IrisCc,PllMode,(rd(c,IrisCc,PllMode)&~PLL_RESET_N)|(c->pll_before[0]&PLL_RESET_N));
    c->pll_back=0;
    for (unsigned i=PllL/4;i<IRIS_PLL_WORDS;i++) if (rd(c,IrisCc,4*i)!=c->pll_before[i]) c->pll_back|=1u<<i;
    return !c->bad;
}
// Force the root on, load the new source, let go again: the order of Linux' shared clocks.
static bool source(struct iris_state *c,uint32_t cfg)
{
    uint32_t cmd=rd(c,IrisCc,Rcg);
    if (rd(c,IrisCc,Rcg+4)==cfg && !(cmd&RCG_BUSY)) return !c->bad;
    cmd&=~(CBCR_OFF|RCG_BUSY);
    wr(c,IrisCc,Rcg,cmd|2u);
    poll(c,IrisCc,Rcg,CBCR_OFF,0,500,"clock source did not start");
    wr(c,IrisCc,Rcg+4,cfg);
    wr(c,IrisCc,Rcg,cmd|3u);
    poll(c,IrisCc,Rcg,1,0,500,"clock source did not switch");
    // Also after a failure, so that the root is not left forced on.
    const bool failed=c->bad;
    c->bad=false;
    wr(c,IrisCc,Rcg,cmd&~3u);
    poll(c,IrisCc,Rcg+4,~0u,cfg,0,"clock source did not stick");
    c->bad|=failed;
    return !c->bad;
}
static bool power_on(struct iris_state *c,unsigned item,uint32_t reg)
{
    if (c->bad) return false;
    begin(c,item);
    const uint32_t v=(rd(c,IrisCc,reg)&~(GDSC_ON|GDSC_WAITS|6u))|GDSC_LINUX;    // still collapsed: the waits first
    if (!set(c,IrisCc,reg,v,GDSC_WAITS|7u)) return false;
    wr(c,IrisCc,reg,v&~1u);
    if (!poll(c,IrisCc,reg,GDSC_ON,GDSC_ON,2000,"power switch did not come up")) return false;
    iris_hw_us(1);
    wr(c,IrisCc,reg,(v&~1u)|GDSC_RETAIN);
    poll(c,IrisCc,reg,GDSC_MASK|GDSC_RETAIN,GDSC_LINUX|GDSC_ON|GDSC_RETAIN,100,"power switch did not stay up");
    keep(c,item,false,0,rd(c,IrisCc,reg));
    return !c->bad;
}
static bool power_off(struct iris_state *c,unsigned item,uint32_t reg)
{
    const uint32_t v=rd(c,IrisCc,reg)&~GDSC_ON;
    wr(c,IrisCc,reg,v|1u);
    if (!poll(c,IrisCc,reg,GDSC_ON|1u,1,2000,"power switch did not go off")) return false;
    return set(c,IrisCc,reg,c->item[item].before[0]&~GDSC_ON,GDSC_WAITS|7u);
}
static bool hwmode(struct iris_state *c,bool on)       // the firmware may switch MVS0 itself, or no longer
{
    const uint32_t v=rd(c,IrisCc,CoreGdsc)&~(GDSC_ON|GDSC_HW);
    if (on) c->hwmode=true;
    wr(c,IrisCc,CoreGdsc,on ? v|GDSC_HW : v);
    iris_hw_us(1);
    if (on) return !c->bad;
    if (!poll(c,IrisCc,CoreGdsc,GDSC_ON|GDSC_HW,GDSC_ON,2000,"MVS0 did not come back from the firmware")) return false;
    c->hwmode=false;
    return true;
}
static void settle(struct iris_state *c)    // after one power-down step
{
    if (c->bad) c->down_faults++;
    c->bad=false;
}
// Each step of a power-down runs even if one before it failed.
static void lower_step(struct iris_state *c,unsigned item,bool ok)
{
    if (ok && !c->bad) c->item[item].end=IrisRestored;          // the check at the end reads it again
    settle(c);
}

// ---- iris_vpu_power_on_controller, _power_on_hw and their counterparts, in Linux' order ----
static bool controller_on(struct iris_state *c)
{
    if (!phase(c,"mvs0c-on",true) || !power_on(c,IrisItemCtl,CtlGdsc) || !phase(c,"video-axi",true)) return false;
    begin(c,IrisItemGccAxi);
    const uint32_t axi=rd(c,IrisGcc,GccAxi);
    set(c,IrisGcc,GccAxi,axi|AXI_RESET,AXI_RESET);
    iris_hw_ms(1);
    // Let go again even if the last write is in doubt: a bus port must not stay in reset.
    const bool failed=c->bad;
    c->bad=false;
    set(c,IrisGcc,GccAxi,axi&~AXI_RESET,AXI_RESET);
    c->bad|=failed;
    if (!c->bad) set(c,IrisGcc,GccAxi,axi|1u,1);
    iris_hw_us(10);
    if (!pll_on(c) || !phase(c,"mvs0c-clock",false)) return false;
    begin(c,IrisItemRcg);
    if (!source(c,(c->item[IrisItemRcg].before[0]&~CFG_SOURCE)|CFG_PLL0)) return false;
    begin(c,IrisItemClkCtl);
    wr(c,IrisCc,ClkCtl,rd(c,IrisCc,ClkCtl)|1u);
    if (!poll(c,IrisCc,ClkCtl,CBCR_OFF|1u,1,200,"video clock did not start")) return false;
    c->ctl_on=true;
    return true;
}
static bool core_on(struct iris_state *c)
{
    if (!phase(c,"mvs0-on",true)) return false;
    c->core_on=true;
    if (!power_on(c,IrisItemCore,CoreGdsc)) return false;
    begin(c,IrisItemClkCore);
    set(c,IrisCc,ClkCore,rd(c,IrisCc,ClkCore)|1u,1);            // the block gates it, so its halt bit says nothing
    iris_hw_us(10);
    return !c->bad;
}
static void core_off(struct iris_state *c)
{
    phase(c,"mvs0-off",false);
    if (undone(c,IrisItemCore)) lower_step(c,IrisItemCore,(!c->hwmode || hwmode(c,false)) && power_off(c,IrisItemCore,CoreGdsc));
    if (undone(c,IrisItemClkCore)) lower_step(c,IrisItemClkCore,set(c,IrisCc,ClkCore,rd(c,IrisCc,ClkCore)&~1u,1));
    c->core_on=false;
}
// The registers of the video block that go before this are in qcom_iris_vpu_power_off_controller().
static void controller_off(struct iris_state *c)
{
    c->ctl_on=false;                    // from here on its registers are out of reach
    if (!undone(c,IrisItemClkCtl) && !undone(c,IrisItemRcg) && !undone(c,IrisItemPll) && !undone(c,IrisItemGccAxi) && !undone(c,IrisItemCtl)) return;
    phase(c,"mvs0c-off",false);
    // Nothing is taken from below something that still runs. What is left out here is tried again in the second pass, and if MVS0
    // never goes off, the block keeps its power, bus, route and memory until reboot.
    if (undone(c,IrisItemCore)) return;
    if (undone(c,IrisItemClkCtl)) {
        wr(c,IrisCc,ClkCtl,rd(c,IrisCc,ClkCtl)&~1u);
        lower_step(c,IrisItemClkCtl,poll(c,IrisCc,ClkCtl,CBCR_OFF|1u,CBCR_OFF,200,"video clock did not stop"));
    }
    if (undone(c,IrisItemClkCtl)) return;
    if (undone(c,IrisItemRcg)) lower_step(c,IrisItemRcg,source(c,c->item[IrisItemRcg].before[0]));
    if (undone(c,IrisItemPll)) lower_step(c,IrisItemPll,pll_off(c));
    if (undone(c,IrisItemGccAxi)) lower_step(c,IrisItemGccAxi,set(c,IrisGcc,GccAxi,c->item[IrisItemGccAxi].before[0]&~AXI_RESET,1u|AXI_RESET));
    if (undone(c,IrisItemCtl)) lower_step(c,IrisItemCtl,power_off(c,IrisItemCtl,CtlGdsc));
}

// What outlives an operation: something that is not back, voting slots that are lost.
#include "PongIrisRoute.h"
#include "PongIrisVideo.h"
#include "PongIrisServe.h"
#include "PongIrisCheck.h"

static bool work(struct iris_state *c)
{
    if (!raise_mxc(c)) return false;
    if (c->op==IrisOpPll) return pll_on(c);
    if (!raise_mm1(c)) return false;
    if (c->op==IrisOpController) return controller_on(c) && look(c);
    // Memory and route first, while nothing is switched on yet.
    if (!video_memory(c) || !phase(c,"smmu-route",true) || !route(c,route_install)) return false;
    if (c->op<=IrisOpFirmware) {
        if (!controller_on(c) || !core_on(c) || !preset(c) || !look(c)) return false;
        return c->op==IrisOpCore || firmware_on(c);
    }
    return talk(c) && (c->op==IrisOpTalk || (c->op==IrisOpDecode ? decode(c) : check(c)));
}

// ---- Down again ----
static void lower(struct iris_state *c)
{
    memset(streams,0,sizeof streams);   // their memory is in the list
    video_off(c);                       // the firmware, then MVS0 and MVS0C, if the message layer still has them
    firmware_off(c);
    if (c->core_on || undone(c,IrisItemCore) || undone(c,IrisItemClkCore)) core_off(c);
    if (c->ctl_on) {bridges_off(c);settle(c);}
    controller_off(c);
    // Last, and only without power: an access without a route would be a fault that the display driver sees, too.
    if (undone(c,IrisItemRoute)) {
        phase(c,"smmu-route-off",false);
        const bool off=poll(c,IrisCc,CtlGdsc,GDSC_ON|1u,1,0,"the video block still has power, its route stays") &&
            poll(c,IrisCc,CoreGdsc,GDSC_ON|1u,1,0,"the video block still has power, its route stays");
        lower_step(c,IrisItemRoute,off && route(c,route_withdraw));
    }
}
static bool same(const struct iris_state *c,unsigned item)
{
    const struct iris_item_state *s=&c->item[item];
    const uint32_t d=s->before[0]^s->now[0];
    switch (item) {
    case IrisItemMxc: return !d;
    case IrisItemGccAxi: return !(d&(1u|AXI_RESET));
    case IrisItemPll: return !(d&(PLL_OUT|PLL_RESET_N)) && !((s->before[1]^s->now[1])&7) && !((s->before[2]^s->now[2])&PLL_OUTPUTS);
    case IrisItemRcg: return !d && !(s->now[1]&RCG_BUSY);
    case IrisItemClkCtl: return !(d&(CBCR_OFF|1u));
    case IrisItemClkCore: return !(d&1u);
    case IrisItemCtl: case IrisItemCore: return !(d&GDSC_MASK);
    case IrisItemRoute: return !d && !((s->before[1]^s->now[1])|(s->before[2]^s->now[2])|(s->before[3]^s->now[3]));
    case IrisItemFirmware: return !c->alive;
    }
    return false;                       // MM1 and the standing clocks: once sent, they are raised
}
// Reads everything again. What cannot be read counts as lost.
static bool verify(struct iris_state *c)
{
    bool clean=true;
    phase(c,"check",false);
    for (unsigned n=0;n<IrisItems;n++) {
        struct iris_item_state *s=&c->item[n];
        bool raised=false;
        if (!s->touched) continue;
        switch (n) {
        // An MXC vote that never left, because its slot was refused, is simply still the old one.
        case IrisItemMxc: s->now[0]=vote_read(c,IrisVoteMxc);raised=s->now[0]==c->mxc_target;break;
        case IrisItemMm1: raised=s->now[0]==MM1_ON;break;
        case IrisItemGccAhb: case IrisItemGccXo: case IrisItemCcAhb: case IrisItemCcXo: case IrisItemCcSleep:
            for (unsigned i=0;i<COUNT(standing);i++) if (standing[i].item==n) {
                s->now[0]=rd(c,standing[i].window,standing[i].reg);
                raised=standing[i].window==IrisCc || (s->now[0]&1);     // sent, as MM1
            }
            break;
        case IrisItemGccAxi: s->now[0]=rd(c,IrisGcc,GccAxi);break;
        case IrisItemPll: pll_look(c,false);break;
        case IrisItemRcg: s->now[0]=rd(c,IrisCc,Rcg+4);s->now[1]=rd(c,IrisCc,Rcg);break;
        case IrisItemClkCtl: s->now[0]=rd(c,IrisCc,ClkCtl);break;
        case IrisItemClkCore: s->now[0]=rd(c,IrisCc,ClkCore);break;
        case IrisItemCtl: s->now[0]=rd(c,IrisCc,CtlGdsc);break;
        case IrisItemCore: s->now[0]=rd(c,IrisCc,CoreGdsc);break;
        case IrisItemRoute: route_note(c);break;
        case IrisItemFirmware: s->now[0]=c->alive;break;
        }
        s->end=c->bad ? IrisLost : same(c,n) ? IrisRestored : raised ? IrisRaised : IrisLost;
        clean&=s->end!=IrisLost;
        settle(c);
    }
    return clean;
}
static void power_down(struct iris_state *c)
{
    c->lowering=true;
    c->bad=false;
    bool clean=false;
    // A second pass repeats only what the check found missing.
    for (c->down_passes=0;c->down_passes<2 && !clean;c->down_passes++) {
        lower(c);
        clean=verify(c);
    }
    c->spent|=!clean || c->tcs_lost;
    memory_done(c,clean && !c->spent);
    c->lowering=false;
}

static const char *const op_names[IrisOps+1]={"none","look at bus clocks, command db and SMMU","read the votes","look at the video clock block","PLL0 on and off",
    "controller power on and off","core power on and off","firmware start and stop","firmware talks","decode the clip","streams as programs use them","a damaged stream next to a sound one","for programs"};
bool iris_op_known(unsigned op) {return op && op<IrisOps;}
const char *iris_op_name(unsigned op) {return op<=IrisOps ? op_names[op] : "?";}

static void reset(struct iris_state *c,unsigned op)
{
    for (unsigned i=0;i<COUNT(rates);i++) if (rates[i].mhz==iris_get(IrisRate)) rate=i;
    c->op=op;
    c->bad=c->lowering=c->looked=c->ctl_on=c->core_on=c->hwmode=c->alive=false;
    c->up=c->down=(struct iris_stop_at){0};
    c->down_faults=c->down_passes=0;
    c->fault_status=c->fault_address=c->global_fault=c->scm_fails=0;
    if (op>=IrisOpFirmware) {
        c->log_used=c->log_lost=0;
        c->version[0]=0;
        c->boot_us=c->system_error=c->unmaps=c->sync_us=0;
    }
    if (op==IrisOpDecode) memset(c->empties,0,sizeof c->empties);
    __atomic_store_n(&stop_wanted,0,__ATOMIC_RELEASE);
    for (unsigned i=0;i<IrisItems;i++) {c->item[i].touched=false;c->item[i].end=IrisUntouched;}
}
int iris_run(struct iris_state *c,unsigned op)
{
    if (!iris_op_known(op)) return EINVAL;
    if (c->spent) return ENXIO;                                 // something was not put back: reboot first
    const unsigned need=((1u<<op)-1)&~1u;                       // each operation adds one new kind of access
    c->refused=c->missing=0;
    if (need&~c->passed) {
        c->refused=op;
        c->missing=(unsigned)__builtin_ctz(need&~c->passed);
        return ENOTSUP;                                         // never EAGAIN: sysctl calls the handler again for ever
    }
    if (op>=IrisOpFirmware && !have_firmware()) return ENOENT;
    if (op>=IrisOpDecode && !have_clip()) return ENOENT;
    reset(c,op);
    c->running=true;
    bool ok=phase(c,"start",false) && (iris_hw_open() || stop(c,"cannot map the registers",IrisWindows,0,0,0));
    // A power-up looks at everything again first: that is the state it has to restore.
    if (ok && (op==IrisOpLook || op>=IrisOpClocks)) ok=survey_look(c);
    if (ok && (op==IrisOpVotes || op>=IrisOpPll)) ok=survey_votes(c);
    if (ok && op>=IrisOpClocks) ok=survey_clocks(c);
    if (op>=IrisOpClocks) {
        if (ok && op>=IrisOpPll) ok=stand(c,2,COUNT(standing)) && work(c);
        power_down(c);
        ok&=!c->spent && !c->down_faults;
    } else c->spent|=c->tcs_lost!=0;
    if (ok) c->passed|=1u<<op;
    else c->passed&=~(1u<<op);
    c->phase="done";
    iris_hw_say(ok ? "done" : "stopped",false);
    c->running=false;
    return ok ? 0 : EIO;
}

// ---- For programs: the same power-up in one go, without the ladder: every step of it looks at what it finds before it writes ----
int iris_serve_start(struct iris_state *c)
{
    if (c->spent) return ENXIO;
    if (!have_firmware()) return ENOENT;
    const char *why=iris_hw_leave(true);
    if (why) return EBUSY;
    reset(c,IrisOps);
    c->serving=c->running=true;
    iris_hw_say("start for programs",false);
    if (phase(c,"start",false) && (iris_hw_open() || stop(c,"cannot map the registers",IrisWindows,0,0,0)) && survey_look(c) && survey_votes(c) &&
        survey_clocks(c) && stand(c,2,COUNT(standing)) && raise_mxc(c) && raise_mm1(c) && video_memory(c) && phase(c,"smmu-route",false) &&
        route(c,route_install) && talk(c)) return 0;
    iris_serve_end(c);
    return EIO;
}
int iris_serve_end(struct iris_state *c)
{
    if (!c->serving) return 0;
    if (!c->bad) streams_close(c);
    power_down(c);
    c->phase="done";
    c->serving=c->running=false;
    kept=odd.pictures=0;
    iris_hw_say(c->spent ? "NOT all off after programs" : c->up.why ? c->up.why : "off after programs",false);
    return c->spent ? ENXIO : c->down_faults ? EIO : 0;
}

// ---- Text ----
struct text {char *to; size_t size, used;};
static void add(struct text *t,const char *format,...) __attribute__((format(printf,2,3)));
static void add(struct text *t,const char *format,...)
{
    va_list args;
    if (t->used+1>=t->size) return;
    va_start(args,format);
    const int n=vsnprintf(t->to+t->used,t->size-t->used,format,args);
    va_end(args);
    if (n>0) t->used+=(size_t)n<t->size-t->used ? (size_t)n : t->size-t->used-1;
}
static void add_stop(struct text *t,const char *word,const struct iris_stop_at *s)
{
    if (!s->why) return;
    add(t," %s=\"%s\" at %s",word,s->why,s->phase ? s->phase : "?");
    if (s->window<IrisWindows) add(t," %s+%x (%x)",iris_window_name[s->window],s->reg,(uint32_t)iris_base[s->window]+s->reg);
    else if (s->reg) add(t," %u",s->reg);
    add(t," got=%x want=%x",s->got,s->want);
}
static const char *const codec_names[3]={"H.264","HEVC","VP9"};
static void add_decode(struct text *t,const struct iris_decode *d)
{
    const uint64_t ms=(d->end_ns-d->begin_ns)/1000000,first=d->first_ns ? (d->first_ns-d->begin_ns)/1000000 : 0;
    const uint64_t run=d->first_ns && d->end_ns>d->first_ns ? d->end_ns-d->first_ns : 0;
    add(t,"%s %ux%u: %u of %u pictures right, %u wrong, first after %llu ms, all %llu ms",d->codec<3 ? codec_names[d->codec] : "?",d->width,d->height,
        d->good,d->frames,d->bad,(unsigned long long)first,(unsigned long long)ms);
    if (run && d->shown>1) add(t,", %llu fps with checking",(unsigned long long)((d->shown-1)*1000000000ull/run));
}
static void add_check(struct text *t,const struct iris_check *k)
{
    add(t,"part %u (%s)",k->part,k->name ? k->name : "?");
    for (unsigned i=0;i<COUNT(k->part_of);i++)
        if (k->part_of[i].pictures) add(t,", %u: %u of %u right",i+1,k->part_of[i].right,k->part_of[i].pictures);
    add(t,"; order of %s%s",k->decode_order ? "decoding" : "DISPLAY",k->reordered ? "" : " (this clip has only one)");
}
size_t iris_summary(const struct iris_state *c,char *text,size_t size)
{
    struct text t={text,size,0};
    if (size) *text=0;
    if (c->refused) add(&t,"op=%u REFUSED: operation %u (%s) has not passed since boot, run it first | before that: ",c->refused,c->missing,iris_op_name(c->missing));
    add(&t,"op=%u (%s) %s passed=%x",c->op,iris_op_name(c->op),!c->op ? "nothing yet" : c->running ? "running" :
        c->op==IrisOps ? (c->up.why ? "STOPPED" : "off") : c->passed>>c->op&1 ? "OK" : "STOPPED",c->passed);
    if (c->spent) add(&t," LOCKED UNTIL REBOOT");
    add_stop(&t,"stop",&c->up);
    if (c->op>=IrisOpClocks) add(&t," undone in %u pass%s, %u faults",c->down_passes,c->down_passes==1 ? "" : "es",c->down_faults);
    add_stop(&t,"down",&c->down);
    if (c->op>=IrisOpTalk && c->version[0]) add(&t," firmware=\"%s\" up in %u us",c->version,c->boot_us);
    if (c->op==IrisOpDecode && c->decode.ran) {add(&t," | ");add_decode(&t,&c->decode);}
    if (c->op==IrisOpStreams || c->op==IrisOpDamage) {add(&t," | ");add_check(&t,&c->check);}
    return t.used;
}
size_t iris_detail(const struct iris_state *c,char *text,size_t size)
{
    static const char *const item_names[IrisItems]={
#define X(name,shown) shown,
        IRIS_ITEM_LIST(X)
#undef X
    };
    static const char *const ends[]={"","restored","raised until reboot","LOST"};
    struct text t={text,size,0};
    iris_summary(c,text,size);
    t.used=strnlen(text,size);
    add(&t,"\nrate %u MHz, firmware messages %x, resources mxc=%x mmcx=%x MM1=%x, our mmcx vote %u (level %u), mxc target %u\n",iris_get(IrisRate),iris_get(IrisDebug),
        c->address[IrisVoteMxc],c->address[IrisVoteMmcx],c->address[IrisVoteMm1],c->mmcx,c->mmcx<16 ? c->level[IrisVoteMmcx][c->mmcx] : 0,c->mxc_target);
    for (unsigned i=0;i<IrisItems;i++) {
        const struct iris_item_state *s=&c->item[i];
        if (!s->known && !s->touched) continue;
        add(&t,"%-16s %08x",item_names[i],i==IrisItemMm1 && !s->touched ? s->now[0] : s->before[0]);
        if (i==IrisItemRcg || i==IrisItemRoute) add(&t," %08x",s->before[1]);
        if (s->touched) {
            add(&t," -> %08x",s->now[0]);
            if (i==IrisItemRcg || i==IrisItemRoute) add(&t," %08x",s->now[1]);
            add(&t," %s",ends[s->end]);
        }
        add(&t,"\n");
    }
    add(&t,"dividers mvs0=%x mvs0c=%x\npll0 before",c->dividers[0],c->dividers[1]);
    for (unsigned i=0;i<IRIS_PLL_WORDS;i++) add(&t," %x",c->pll_before[i]);
    add(&t,"\npll0 ran   ");
    for (unsigned i=0;i<IRIS_PLL_WORDS;i++) add(&t," %x",c->pll_run[i]);
    add(&t,"\npll0 locked after %u us, words that differ: set %x, back %x\n",c->pll_us,c->pll_set,c->pll_back);
    if (c->looked) {
        add(&t,"vpu");
        for (unsigned i=0;i<IRIS_LOOK;i++) add(&t," %x=%x",look_at[i],c->look[i]);
        add(&t,"\n");
    }
    add(&t,"bridges on the way down %x %x %x (good: 1 1 0)\n",c->lpi[0],c->lpi[1],c->lpi[2]);
    add(&t,"smmu groups %u %u bank %u, fault %x at %x, global %x\n",c->slot[0],c->slot[1],c->bank,c->fault_status,c->fault_address,c->global_fault);
    add(&t,"memory at most %u buffers, %llu KiB; pas answer %u, refusals %u (%d), system error %x\n",c->buffers,(unsigned long long)(c->mapped/1024),
        c->supported,c->scm_fails,c->scm_last,c->system_error);
    if (c->unmaps) add(&t,"unmapped %u times while the firmware ran, the SMMU took at most %u us\n",c->unmaps,c->sync_us);
    if (c->op==IrisOpStreams || c->op==IrisOpDamage) {
        const struct iris_check *k=&c->check;
        add_check(&t,k);
        add(&t,"\nopened in %u us, closed in %u us, stream error %x; begun again after a drain %u times, reference buffers that did not come back then %u\n",
            k->open_us,k->close_us,k->stream_error,k->again,k->kept);
        for (unsigned i=0;i<COUNT(k->part_of);i++) if (k->part_of[i].pictures)
            add(&t,"part %u: %u pictures, %u right, %u twice, %u unknown, %u marked broken, %u late\n",i+1,k->part_of[i].pictures,k->part_of[i].right,
                k->part_of[i].twice,k->part_of[i].strange,k->part_of[i].broken,k->part_of[i].late);
    }
    const struct iris_decode *d=&c->decode;
    if (d->ran) {
        add_decode(&t,d);
        add(&t,"%s\nstream %ux%u depth %x -> %ux%u, %u buffers of %u; units %u queued %u taken of %u; shown %u, empty %u, marked bad %u; checking took %llu ms\n",
            d->stopped ? " (stopped early)" : "",d->coded_width,d->coded_height,d->bit_depth,d->out_width,d->out_height,d->out_count,d->out_bytes,
            d->queued,d->taken,d->units,d->shown,d->empty,d->errors,(unsigned long long)(d->crc_ns/1000000));
        if (d->bad) add(&t,"first wrong picture %u: crc %08x instead of %08x\n",d->first_bad,d->got,d->want);
        if (d->good) add(&t,"colour starts at line %u of the buffer\n",d->colour_line);
        if (d->last_error) add(&t,"session error %x\n",d->last_error);
        for (unsigned i=0;i<IRIS_EMPTIES && i<d->empty;i++)
            add(&t,"empty: unit %llu flags %x type %x after %u pictures\n",(unsigned long long)c->empties[i].stamp,c->empties[i].flags,c->empties[i].type,c->empties[i].after);
    }
    if (c->log_used) {
        add(&t,"firmware says%s:\n",c->log_lost ? " (the end of it)" : "");
        for (unsigned at=0;at<c->log_used;) {
            unsigned n=0;
            while (at+n<c->log_used && c->log[at+n]!='\n') n++;
            add(&t,"  %.*s\n",(int)n,c->log+at);
            at+=n+1;
        }
    }
    return t.used;
}
