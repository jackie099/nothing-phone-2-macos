// SPDX-License-Identifier: BSD-2-Clause-Patent
// A register model of the parts of the phone that the camera sequence touches. It includes the shipped core file unchanged,
// plays the hardware behind cam_hw_*, and stops the test at once if the code does something that could hurt the phone.
// All three cameras are there, with all their pins, rails, clocks and buses. The model knows by itself what belongs to which.
#define EARLIER(op) (((1u<<(op))-1)&~1u)      // the passed bits of all operations before this one
#include "PongCameraCore.c"
#include <stdlib.h>
#include <string.h>

#define CHECK(x,...) do {if (!(x)) {printf("FAIL %s:%d: %s: ",__FILE__,__LINE__,#x);printf(__VA_ARGS__);printf("\n  %s\n",story());exit(1);}} while (0)

enum fault {None, Access, Stop, LeaseGone, TitanStuckOff, TitanStuckOn, ClockStuckOff, ClockStuckOn, SourceNoStart, SourceNoSwitch,
    TcsNeverDone, TcsBusy, VoltIgnored, OnIgnored, OffIgnored, MxcIgnored, PinIgnored, CciDead, CciNoReset, CciSilent, CciNack,
    CciBusError, CciShort, WrongId, GccOff, XoOff, NoMap, TitanWasOn, SourceNotXo, RailWasOn, PinInUse, NoResource, ClockWasOn,
    // the picture path
    PllNoLock, PllWasOn, SmmuTaken, SmmuFull, SmmuNoBank, SmmuGlobal, SmmuOther, RouteLeaseGone, NoMemory, BadMemory, ReceiverDead, ReceiverOther,
    EngineDead, ReceiverNoReset, SensorSilent, Crc, ShortLines, FewPackets, NoDone, EngineIdle, EngineWild, EngineBefore, EngineMoving, HalfFrame, SmmuBusy, RouteEdited, NoPadding, TooSlow, NoHeader, Faults};
static const char *const fault_name[Faults]={"none","access","stop","lease","titan-stuck-off","titan-stuck-on","clock-stuck-off",
    "clock-stuck-on","source-no-start","source-no-switch","tcs-never-done","tcs-busy","volt-ignored","on-ignored","off-ignored","mxc-ignored",
    "pin-ignored","cci-dead","cci-no-reset","cci-silent","cci-nack","cci-bus-error","cci-short","wrong-id","gcc-off","xo-off","no-map",
    "titan-was-on","source-not-xo","rail-was-on","pin-in-use","no-resource","clock-was-on",
    "pll-no-lock","pll-was-on","smmu-taken","smmu-full","smmu-no-bank","smmu-global","smmu-other","route-lease","no-memory","bad-memory","receiver-dead",
    "receiver-other","engine-dead","receiver-no-reset","sensor-silent","crc","short-lines","few-packets","no-done","engine-idle","engine-wild",
    "engine-before","engine-moving","half-frame","smmu-busy","route-edited","no-padding","too-slow","no-header"};
enum {Rcgs=13, Clks=18, Rails=9, Pins=12, Motor=8};       // of the model: the first ones are the back camera's and the common ones
// What belongs to which camera, written down again here and not taken from the code. Numbers are places in the lists below.
static const struct part {
    uint8_t rcg[8],clk[11],rail[5],pin[4],rails,feeds;                  // feeds: how many of the rails the sensor itself needs
    uint32_t slave,id_reg,id,phy_select,width,height,line,stride,iova_step,settle_low,settle_high;
    const char *on,*off;
} parts[CamSensors]={
    {{0,1,2,3,4,5,6,7},{0,1,2,3,4,5,6,7,8,9,10},{0,1,2},{0,1,2,3},3,3,0x2d,0,0x38e1,0x332103,2032,1536,2540,2544,0x800000,26,36,
     "ldoi2+ ldoi6+ ldoj3+ bus-pins mclk-pin mclk+ reset+ address id ","reset- mclk- ldoj3- ldoi6- ldoi2- mclk-pin-back bus-pins-back"},
    {{0,1,8,9,4,10,6,7},{0,1,11,12,4,5,6,7,8,13,14},{3,4,2},{4,5,6,7},3,3,0x10,0x16,0x0615,0x632103,3280,2464,4100,4112,0x1000000,24,35,
     "ldoi3+ ldoj1+ ldoj3+ bus-pins mclk-pin mclk+ reset+ address id ","mclk- reset- ldoj3- ldoj1- ldoi3- mclk-pin-back bus-pins-back"},
    {{0,1,8,11,4,12,6,7},{0,1,11,15,4,5,6,7,8,16,17},{5,6,2,7,Motor},{8,9,10,11},5,4,0x10,0x16,0x0890,0x1202102,4096,3072,5120,5120,0x1000000,22,34,
     "ldoi5+ ldoj5+ ldoi1+ ldoj3+ bus-pins mclk-pin reset+ mclk+ address id ","reset- mclk- ldoj3- ldoi1- ldoj5- ldoi5- mclk-pin-back bus-pins-back"}};
static const char *const part_name[CamSensors]={"back","front","main"};
static unsigned cam;                            // the camera that the test asks for
#define P (&parts[cam])
#define PIECES ((P->stride*P->height+4095)/4096)
static bool has(const uint8_t *list,unsigned n,unsigned what) {for (unsigned i=0;i<n;i++) if (list[i]==what) return true;return false;}
struct bus {uint32_t mask, status, timing[5], load[2][8], loaded[2], count_word[2], data; bool level, reg_set; uint16_t reg_at;};

struct vrm {uint32_t mv,on,mode;};
static struct model {
    enum fault fault; unsigned at,count;        // inject from the at-th matching event on, `count` times (0: for good)
    unsigned hits, accesses, stops, leases;
    bool leased, was_live;
    uint64_t ns;
    uint32_t gcc[3];                            // ahb, xo, axi
    uint32_t titan, gdsc_clk, cmd[Rcgs], cfg[Rcgs], live[Rcgs], cbcr[Clks];
    uint32_t pin[Pins][2];
    uint32_t irq, pending; struct {uint32_t wait,ctl,enable,cmd[3],done,answer; uint64_t ready; bool busy;} tcs[3];
    uint32_t mxc, mmcx; struct vrm rail[Rails];
    uint32_t db[0x8000];
    struct bus bus[2];                          // CCI1, CCI0
    struct {bool awake; unsigned position,top,moves; uint64_t since;} motor;
    uint64_t said, reset_at, mclk_at;           // said: spent on letting the console empty. The sensor's waits must do without it.
    char log[4096]; size_t used;
#include "picture.h"
} m;
#ifndef state                                   // apps/device.c has the driver's own two here
static struct cam_state state;
#endif
static const char *story(void)
{
    static char text[8192];
    size_t n=(size_t)snprintf(text,sizeof text,"fault=%s at=%u | ",fault_name[m.fault],m.at);
    cam_summary(&state,text+n,sizeof text-n);
    return text;
}
static void event(const char *what)
{
    const int n=snprintf(m.log+m.used,sizeof m.log-m.used,"%s%s",m.used ? " " : "",what);
    if (n>0 && m.used+(size_t)n<sizeof m.log) m.used+=(size_t)n;
}
static bool hit(enum fault f)       // counts matching events and says whether this one goes wrong
{
    if (m.fault!=f) return false;
    const unsigned n=m.hits++;
    return n>=m.at && (!m.count || n<m.at+m.count);
}

static const char *const rail_id[Rails]={"ldoi2","ldoi6","ldoj3","ldoj1","ldoi3","ldoi1","ldoj5","ldoi5","ldoi7"};
static const uint32_t rail_volts[Rails]={1056,2800,1800,1104,2904,1104,2800,1780,2800};
static unsigned database=Rails;                 // rails in it: fewer for the comparison with camera2 and camera4 (trace.c)
enum {MxcAddress=0x30080, MmcxAddress=0x30050, RailAddress=0x41000};
static void entry(uint32_t *at,const char *name,uint32_t address,uint32_t len,uint32_t offset)
{
    char id[8]={0};
    memcpy(id,name,strlen(name));               // "mmcx.lvl" fills all eight bytes
    memcpy(&m.db[*at/4],id,8);
    m.db[*at/4+4]=address;
    m.db[*at/4+5]=offset<<16|len;
    *at+=24;
}
static void picture_power_on(void),picture_fault(enum fault f,unsigned at);
static void power_on(void)
{
    memset(&m,0,sizeof m);
    m.gcc[0]=m.gcc[1]=1;
    m.gcc[2]=CBCR_OFF;
    m.titan=GDSC_FIRMWARE;
    for (unsigned i=0;i<Rcgs;i++) m.cmd[i]=CBCR_OFF;
    for (unsigned i=0;i<Clks;i++) m.cbcr[i]=CBCR_OFF;
    for (unsigned i=0;i<Pins;i++) m.pin[i][0]=1;
    m.mmcx=4;
    m.irq=7;
    for (unsigned i=0;i<3;i++) {m.tcs[i].cmd[1]=0x1234+i;m.tcs[i].wait=i;}
    m.db[0]=0x00020001;m.db[1]=0x0c0330db;
    // ARC entries at data+0, VRM entries at data+0x400, level tables at data+0x800
    m.db[2]=0u<<16|3;m.db[3]=3u<<16|0x800;
    m.db[6]=0x400u<<16|4;m.db[7]=(database+2)<<16|0xc00;
    uint32_t at=144;
    entry(&at,"cx.lvl",0x30000,4,0);entry(&at,"mmcx.lvl",MmcxAddress,16,0);entry(&at,"mxc.lvl",MxcAddress,16,16);
    at=144+0x400;
    entry(&at,"ldob5",0x40000,0,0);
    for (unsigned i=0;i<database;i++) entry(&at,rail_id[i],RailAddress+0x100*i,0,0);
    entry(&at,"ldoc10",0x40f00,0,0);
    static const uint16_t levels[8]={0,48,56,64,128,192,256,0};
    memcpy((uint8_t *)m.db+144+0x800,levels,16);memcpy((uint8_t *)m.db+144+0x810,levels,16);
    picture_power_on();
}
static void set_fault(enum fault f,unsigned at,unsigned count)
{
    m.fault=f;m.at=at;m.count=count;m.hits=0;
    if (f==GccOff) m.gcc[0]=CBCR_OFF;
    if (f==XoOff) m.gcc[1]=1|CBCR_OFF;
    if (f==TitanWasOn) m.titan=(GDSC_FIRMWARE&~1u)|GDSC_ON;
    if (f==SourceNotXo) m.cfg[P->rcg[at%RcgCount]]=0x101;
    if (f==RailWasOn) m.rail[P->rail[at%P->rails]].on=1;
    if (f==PinInUse) m.pin[P->pin[at%4]][0]=0x205;
    if (f==NoResource) m.db[(144+0x400+24*(1+P->rail[0]))/4+1]^=1;
    if (f==ClockWasOn) m.cbcr[P->clk[at%ClkCount]]=1;
    picture_fault(f,at);
}

// ---- The camera block ----
enum {MAhb, MNoc, MCci, MMclk, MRx, MTimer, MLite, MCsid, MCci0, MMclk5, MTimer5, MMclk1, MTimer1};
static const uint32_t rcg_at[Rcgs]={RcgAhb,RcgNoc,RcgCci,RcgMclk,RcgRx,RcgTimer,RcgLite,RcgCsid,RcgCci0,RcgMclk5,RcgTimer5,RcgMclk1,RcgTimer1};
static const uint32_t clk_at[Clks]={ClkNoc,ClkAhb,ClkCci,ClkMclk,ClkLiteAhb,ClkCpasLite,ClkLite,ClkCsid,ClkRx,ClkPhy,ClkTimer,ClkCci0,ClkMclk5,ClkPhy5,ClkTimer5,ClkMclk1,ClkPhy1,ClkTimer1};
static const unsigned clk_source[Clks]={MNoc,MAhb,MCci,MMclk,MAhb,MLite,MLite,MCsid,MRx,MRx,MTimer,MCci0,MMclk5,MRx,MTimer5,MMclk1,MRx,MTimer1};
// What each source may be set to besides the crystal, and the rate in MHz that this gives with PLL0 at 1200 MHz.
static const struct {uint32_t cfg,mhz;} rcg_quick[Rcgs]={[MNoc]={0x203|CFG_HW,300},[MRx]={0x105|CFG_HW,400},[MTimer]={0x301,400},[MTimer5]={0x301,400},[MTimer1]={0x301,400},[MLite]={0x301,400},[MCsid]={0x301,400}};
static uint32_t pll_block(uint32_t reg,bool write,uint32_t v);
static bool pll_runs(void);
static void before_titan_off(void);
static bool domain(void) {return m.titan>>31;}
static bool clocked(unsigned i) {return (m.cbcr[i]&(1u|CBCR_OFF))==1;}
static void update_clocks(void)
{
    for (unsigned i=0;i<Clks;i++) {
        // All of them live in the domain.
        if (m.fault==ClockStuckOff && (m.cbcr[i]&1) && (m.cbcr[i]>>31) && i==P->clk[m.at%ClkCount]) continue;
        if (m.fault==ClockStuckOn && !(m.cbcr[i]&1) && !(m.cbcr[i]>>31) && i==P->clk[m.at%ClkCount]) continue;
        const bool fed=m.fault!=SourceNoStart || !m.at || clk_source[i]!=P->rcg[m.at%RcgCount];
        m.cbcr[i]=(m.cbcr[i]&~CBCR_OFF)|((m.cbcr[i]&1) && domain() && fed ? 0 : CBCR_OFF);
    }
    for (unsigned s=0;s<Rcgs;s++) {
        bool on=m.cmd[s]&2;
        for (unsigned i=0;i<Clks;i++) if (clk_source[i]==s && clocked(i)) on=true;
        if (m.fault==SourceNoStart && s==P->rcg[m.at%RcgCount]) on=false;
        m.cmd[s]=(m.cmd[s]&~CBCR_OFF)|(on ? 0 : CBCR_OFF);
    }
    const bool mclk=clocked(P->clk[3]) && (m.pin[P->pin[0]][0]&0x3c)==4;
    if (mclk && !m.mclk_at) m.mclk_at=m.ns-m.said;
    if (!mclk) m.mclk_at=0;
}
static bool sensor_powered(void)
{
    for (unsigned k=0;k<P->feeds;k++) {const unsigned i=P->rail[k];if (!m.rail[i].on || m.rail[i].mv!=rail_volts[i]) return false;}
    return true;
}
static bool sensor_answers(void)
{
    const bool pins_ok=(m.pin[P->pin[1]][0]&0x3f)==7 && (m.pin[P->pin[2]][0]&0x3f)==7;
    return sensor_powered() && pins_ok && m.reset_at && m.mclk_at && m.ns-m.said-m.reset_at>=5000000 && m.ns-m.said-m.mclk_at>=5000000;
}
static uint32_t camcc(uint32_t reg,bool write,uint32_t v)
{
    CHECK((m.gcc[0]&(1u|CBCR_OFF))==1 && (m.gcc[1]&(1u|CBCR_OFF))==1,"camera clock block touched without its bus clocks, reg=%x",reg);
    if (reg==Titan) {
        if (write) {
            CHECK(!(v&6),"TITAN_TOP hardware control");
            CHECK((v&0xfff000)==0x22f000,"TITAN_TOP waits changed: %x",v);
            if (!(v&1) && !domain()) for (unsigned i=0;i<Rcgs;i++) CHECK(!m.live[i],"TITAN_TOP switched with source %u off the crystal",i);
            if ((v&1) && domain()) before_titan_off();
            if ((v&1) && domain()) for (unsigned i=0;i<Clks;i++) CHECK(m.fault!=None || !clocked(i),"TITAN_TOP off with clock %u running",i);
            if (!(v&1)) CHECK(m.gdsc_clk&1,"TITAN_TOP without cam_cc_gdsc_clk");
            bool on=!(v&1);
            // Seen on this phone under Linux: without an MXC vote the switch never closes.
            if (on && (m.mxc<3 || m.fault==TitanStuckOff)) on=false;
            if (!on && domain() && m.fault==TitanStuckOn) on=true;
            m.titan=(v&~GDSC_ON)|(on ? GDSC_ON : 0);
            m.was_live|=on;
            update_clocks();
        }
        return m.titan;
    }
    if (reg==GdscClk) {if (write) m.gdsc_clk=v; return m.gdsc_clk;}
    if (reg<0x40) return pll_block(reg,write,v);
    for (unsigned i=0;i<Rcgs;i++) {
        if ((reg&~4u)==rcg_at[i]) CHECK(has(P->rcg,8,i),"another camera's clock source %u was touched",i);
        if (reg==rcg_at[i]) {
            if (write) {
                CHECK(!(v&0x800000f0u),"write to status bits of source %u",i);
                m.cmd[i]=(m.cmd[i]&~3u)|(v&3);
                if ((v&1) && !(m.fault==SourceNoSwitch && i==P->rcg[m.at%RcgCount])) {
                    CHECK(!(m.cfg[i]&0x700) || pll_runs(),"source %u switched to PLL0, which does not run",i);
                    CHECK(!m.live[i] || pll_runs(),"source %u switched away from a dead PLL0",i);
                    m.live[i]=(m.cfg[i]>>8)&7;
                    m.cmd[i]&=~(1u|0x10u);
                }
                update_clocks();
            }
            return m.cmd[i];
        }
        if (reg==rcg_at[i]+4) {
            if (write) {
                CHECK(!(v&CFG_SOURCE) || v==rcg_quick[i].cfg,"source %u leaves the crystal: %x",i,v);
                CHECK(!(v&CFG_HW) || (i && i<MTimer) || i==MCci0,"source %u has no hardware control",i);
                if (m.cfg[i]!=v) m.cmd[i]|=0x10;
                m.cfg[i]=v;
            }
            return m.cfg[i];
        }
    }
    for (unsigned i=0;i<Clks;i++) {
        if (reg==clk_at[i]) {
            CHECK(has(P->clk,11,i),"another camera's clock %u was touched",i);
            if (write) {
                CHECK(!(v&1) || domain(),"camera clock %u without its power domain",i);
                m.cbcr[i]=(m.cbcr[i]&CBCR_OFF)|(v&1);
                if (i==P->clk[3]) event(v&1 ? "mclk+" : "mclk-");
                update_clocks();
            }
            return m.cbcr[i];
        }
    }
    CHECK(false,"unknown camcc register %x",reg);
    return 0;
}

// ---- RPMh ----
static uint32_t *vote_word(uint32_t address)
{
    if (address==MxcAddress) return &m.mxc;
    if (address==MmcxAddress) return &m.mmcx;
    for (unsigned i=0;i<Rails;i++) {
        if (address==RailAddress+0x100*i) return &m.rail[i].mv;
        if (address==RailAddress+0x100*i+4) return &m.rail[i].on;
        if (address==RailAddress+0x100*i+8) return &m.rail[i].mode;
    }
    CHECK(false,"request to unknown resource %x",address);
    return NULL;
}
static void command(unsigned slot)
{
    const uint32_t op=m.tcs[slot].cmd[0],address=m.tcs[slot].cmd[1],data=m.tcs[slot].cmd[2];
    uint32_t *word=vote_word(address);
    CHECK(op==0x108 || op==0x10108,"message id %x",op);
    if (op==0x108) {m.tcs[slot].answer=*word;return;}
    CHECK(address!=MmcxAddress,"MMCX WAS WRITTEN: %u",data);
    if (address==MxcAddress) {
        CHECK(data>m.mxc && data==3,"MXC may only be raised to low_svs: %u -> %u",m.mxc,data);
        if (!hit(MxcIgnored)) m.mxc=data;
        return;
    }
    const unsigned i=(address-RailAddress)/0x100,field=address&0xff;
    char text[32];
    CHECK(has(P->rail,P->rails,i),"a rail that only another camera has: %s",rail_id[i]);
    if (!field) {
        CHECK(data==rail_volts[i],"%s voted to %u mV",rail_id[i],data);
        if (hit(VoltIgnored)) return;
    } else if (field==8) CHECK(data==7,"%s mode %u",rail_id[i],data);
    else {
        CHECK(data<=1,"%s enable %u",rail_id[i],data);
        if (data) {
            CHECK(m.rail[i].mv==rail_volts[i],"%s enabled at %u mV",rail_id[i],m.rail[i].mv);
            CHECK(i==Motor || ((m.pin[P->pin[3]][0]&0x200) && !(m.pin[P->pin[3]][1]&2)),"%s enabled while reset is not held low",rail_id[i]);
            if (hit(OnIgnored)) return;
        } else if (hit(OffIgnored)) return;
        if (*word!=data) {
            if (i==Motor) {
                if (!data) CHECK(m.fault!=None || !m.motor.awake,"the focus motor lost its power at %u",m.motor.position);
                m.motor.awake=false;m.motor.position=0;m.motor.since=m.ns-m.said;
            }
            snprintf(text,sizeof text,"%s%c",rail_id[i],data ? '+' : '-');
            event(text);
        }
    }
    *word=data;
}
static uint32_t rsc(uint32_t reg,bool write,uint32_t v)
{
    if (reg==0) return 0x20700;
    if (reg==0xc) return 3u<<27|16u<<12;
    if (write) CHECK(m.leased,"voting block written without the lease");
    if (reg==TcsIrq) {if (write) m.irq=v; return m.irq;}
    if (reg==TcsPending) return m.pending;
    if (reg==TcsAck) {m.pending&=~v;return 0;}
    const unsigned slot=(reg-TcsIrq)/TcsSpan,at=(reg-TcsIrq)%TcsSpan;
    CHECK(slot<3,"sleep or wake slot %u",slot);
    if (m.tcs[slot].busy && m.ns>=m.tcs[slot].ready && !(m.fault==TcsNeverDone && m.tcs[slot].ready==~0ull)) {
        m.tcs[slot].busy=false;
        command(slot);
        m.tcs[slot].done=0x10100;
        m.pending|=1u<<slot;
    }
    switch (at) {
    case TcsWait: if (write) m.tcs[slot].wait=v; return m.tcs[slot].wait;
    case TcsEnable: if (write) m.tcs[slot].enable=v; return m.tcs[slot].enable;
    case TcsCmd: case TcsAddr: case TcsData:
        if (write) {CHECK(!m.tcs[slot].busy && !(m.tcs[slot].ctl&TCS_GO),"command changed in flight");m.tcs[slot].cmd[(at-TcsCmd)/4]=v;}
        return m.tcs[slot].cmd[(at-TcsCmd)/4];
    case TcsCtl:
        if (write) {
            if ((v&TCS_GO) && !(m.tcs[slot].ctl&TCS_GO)) {
                CHECK((m.tcs[slot].ctl&TCS_ARM) && m.tcs[slot].enable==1,"trigger without arm");
                CHECK(m.tcs[slot].wait==1,"trigger without wait mask");
                m.tcs[slot].busy=true;
                m.tcs[slot].done=0;
                m.tcs[slot].ready=hit(TcsNeverDone) ? ~0ull : m.ns+25000;
            }
            m.tcs[slot].ctl=v;
        }
        return m.tcs[slot].ctl|(m.fault==TcsBusy && slot==1 && hit(TcsBusy) ? TCS_GO : 0);
    case TcsIdle: return !m.tcs[slot].busy;
    case TcsDone: return m.tcs[slot].done;
    case TcsAnswer: return m.tcs[slot].answer;
    }
    CHECK(false,"unknown rsc register %x",reg);
    return 0;
}

// ---- Pins ----
static void sensor_off(void),advance(void);
static uint32_t tlmm(uint32_t reg,bool write,uint32_t v)
{
    static const unsigned number[Pins]={102,114,115,117,105,110,111,118,101,112,113,24};
    unsigned i=0;
    while (i<Pins && number[i]!=reg>>12) i++;
    CHECK(i<Pins && (reg&0xfff)<=4,"GPIO %u touched",reg>>12);
    CHECK(has(P->pin,4,i),"GPIO %u of another camera was touched",reg>>12);
    uint32_t *p=m.pin[i];
    if (write) {
        if ((reg&4) || !hit(PinIgnored)) p[(reg&4)/4]=v;
        if (i==P->pin[3]) {
            const bool high=(p[0]&0x200) && (p[1]&2);
            if (high && !m.reset_at) {
                m.reset_at=m.ns-m.said;
                event("reset+");
                CHECK(sensor_powered(),"reset released without all rails");
            }
            if (!high && m.reset_at) {m.reset_at=0;event("reset-");sensor_off();}
        }
        if (i==P->pin[0] && !(reg&4)) event((v&0x3c)==4 ? "mclk-pin" : "mclk-pin-back");
        if (i==P->pin[1] && !(reg&4)) event((v&0x3c)==4 ? "bus-pins" : "bus-pins-back");
        update_clocks();
    }
    if (!(reg&4)) return p[0];
    const bool out=p[0]&0x200;
    return (p[1]&2)|(out ? p[1]>>1&1 : (p[0]&3)==3);
}

// ---- CCI1, CCI0 and the sensor ----
static void sensor_gets(uint16_t reg,const uint8_t *data,unsigned n);
static uint16_t sensor_says(uint16_t reg);
static void motor_gets(struct bus *b)
{
    const uint32_t *w=b->load[0];
    const unsigned n=w[1]>>4&15,reg=w[1]>>8&255,v=n==2 ? w[1]>>16&255 : (w[1]>>8&0xff00)|w[1]>>24;
    const struct vrm *r=&m.rail[Motor],*io=&m.rail[2];
    CHECK((w[1]&15)==9 && w[1]>>4>>4==w[1]>>8 && (n==2 || n==3) && b->loaded[0]==3 && w[2]==0x108 && (n==3 || !(w[1]>>24)),"motor words %x",w[1]);
    m.ns+=(uint64_t)(n+1)*176000;
    if (hit(CciNack) || !r->on || r->mv!=2800 || !io->on || m.ns-m.said-m.motor.since<20000000) {b->status|=1u<<29;return;}
    if (n==2) {
        CHECK(reg==2 && (!v || v==0x40),"motor register %u gets %x",reg,v);
        if (v) CHECK(m.motor.awake && !m.motor.position,"the motor is put to sleep at %u",m.motor.position);
        m.motor.awake=!v;
        event(v ? "motor-" : "motor+");
    } else {
        const unsigned to=v>>4,far=to>m.motor.position ? to-m.motor.position : m.motor.position-to;
        CHECK(!reg && !(v&15) && m.motor.awake,"motor register %u gets %x",reg,v);
        CHECK(far<=64 || m.streaming,"the lens knocks: from %u to %u",m.motor.position,to);
        m.motor.position=to;
        m.motor.moves++;
        if (to>m.motor.top) m.motor.top=to;
    }
    b->status|=1u<<16;
}
static void transfer(struct bus *b,unsigned q)
{
    const uint32_t *w=b->load[q];
    const unsigned up=cam==CamMain ? 12 : 0;            // its bits are those of the second bus
    if (m.fault==CciSilent && hit(CciSilent)) return;
    if (m.fault==CciBusError && hit(CciBusError)) {b->status|=up ? 1u<<13 : 1u<<1;return;}
    CHECK(b->timing[0]==(201u<<16|174) && b->timing[1]==(204u<<16|231) && b->timing[2]==(22u<<16|162) && b->timing[3]==227 && b->timing[4]==0x63,"bus timing");
    if (cam==CamMain && w[0]==(0x0c<<4|1)) {
        CHECK(!q,"the motor is not read");
        motor_gets(b);
        b->count_word[q]=b->loaded[q]=0;
        return;
    }
    CHECK(w[0]==(P->slave<<4|1),"slave %x",w[0]);
    if (!sensor_answers() || hit(CciNack)) {b->status|=1u<<((up ? 29 : 27)+q);return;}
    if (!q) {
        // A write command: length, then the bytes, low byte first in each word, and the request for a report.
        const unsigned n=w[1]>>4&15,words=(1+n+3)/4;
        CHECK((w[1]&15)==9 && w[1]>>4>>4==w[1]>>8 && n>=2 && n<=4 && b->loaded[0]==2+words && w[1+words]==0x108,"write words %x",w[1]);
        const uint8_t *byte=(const uint8_t *)&w[1]+1;
        for (unsigned i=1+n;i<4*words;i++) CHECK(!((const uint8_t *)&w[1])[i],"rubbish behind a write");
        m.ns+=(uint64_t)(n+1)*176000;                   // nine bits a byte at 51 kHz
        b->reg_at=(uint16_t)(byte[0]<<8|byte[1]);
        b->reg_set=true;
        if (n>2) sensor_gets(b->reg_at,byte+2,n-2);
        else if (b->reg_at==P->id_reg) event("address");
        b->status|=1u<<4<<up;
    } else {
        CHECK(b->loaded[1]==2 && w[1]==0x2a && b->reg_set,"read words %x",w[1]);
        const uint16_t v=sensor_says(b->reg_at);
        b->data=(P->slave<<1|1)|(uint32_t)(v>>8)<<8|(uint32_t)(v&255)<<16;
        b->level=!hit(CciShort);
        b->status|=1u<<up;
        if (b->reg_at==P->id_reg) event("id");
    }
    b->count_word[q]=b->loaded[q]=0;
}
static uint32_t i2c(unsigned which,uint32_t reg,bool write,uint32_t v)
{
    struct bus *const b=&m.bus[which];
    CHECK(which==(cam!=CamBack),"another camera's I2C block was touched");
    if (which) {                                        // two buses in one block: the front's, and the main camera's further on
        const bool second=(reg>=0x200 && reg<0x300) || (reg>=0x500 && reg<0x700),first=(reg>=0x100 && reg<0x200) || (reg>=0x300 && reg<0x500);
        CHECK(!(cam==CamMain ? first : second),"another camera's I2C bus was touched, reg=%x",reg);
        if (second) reg-=reg<0x300 ? 0x100 : 0x200;
    }
    const unsigned up=cam==CamMain;                     // the second bus has the next bit, or pair of bits
    CHECK(domain() && clocked(0) && clocked(1) && clocked(P->clk[2]) && m.live[P->rcg[2]]==0,"camera I2C touched without power or clocks, reg=%x",reg);
    switch (reg) {
    case CciVersion: return m.fault==CciDead ? 0 : 0x10020005;
    case CciReset: CHECK(v==0x0f73f3f7,"reset mask");b->count_word[0]=b->count_word[1]=b->loaded[0]=b->loaded[1]=0;b->mask=0;if (!hit(CciNoReset)) b->status|=1u<<24;return 0;
    case CciHalt: CHECK(v==1u<<up,"halt %x",v);b->status|=1u<<(25+up);return 0;
    case CciMask: CHECK(!v || v==(up ? 0x65ff7000u : 0x1b000ff7u),"mask %x",v);b->mask=v;return 0;
    case CciClear: b->status&=~v;return 0;
    case CciGlobalClear: return 0;
    case CciStatus: return b->status;
    case CciScl: case CciSda0: case CciSda1: case CciSda2: case CciMisc: b->timing[(reg-CciScl)/4]=v;return 0;
    case CciLoad: case CciLoad+CciQueue: {
        const unsigned q=reg!=CciLoad;
        CHECK(b->loaded[q]<8,"queue overflow");
        b->load[q][b->loaded[q]++]=v;
        b->count_word[q]=b->loaded[q];
        return 0;
    }
    case CciCount: return b->count_word[0];
    case CciCount+CciQueue: return b->count_word[1];
    case CciExec: case CciExec+CciQueue: CHECK(v==b->loaded[reg!=CciExec],"word count %u",v);return 0;
    case CciStart: CHECK(v==1u<<2*up || v==2u<<2*up,"start %x",v);transfer(b,(v>>2*up)-1);return 0;
    case CciLevel: return b->level;
    case CciData: return b->data;
    }
    CHECK(false,"unknown cci register %x",reg);
    (void)write;
    return 0;
}

static bool between;             // the next slot is chosen, the finished frame not yet shown
static void (*tick)(void);       // what others do while the sequence sleeps
#include "picture.c"

// ---- cam_hw_* ----
static int access_hw(unsigned window,uint32_t offset,bool write,uint32_t *v)
{
    m.accesses++;
    m.ns+=100;
    advance();
    CHECK(state.sensor==cam,"the wrong camera");
    CHECK(cam_allowed(window,offset,write),"access outside the list");
    const uint64_t pa=cam_base[window]+offset;
    bool in=false;
    for (unsigned i=0;i<CAM_PAGES;i++) in|=cam_pages[i].window==window && pa>=cam_pages[i].pa && pa+4<=cam_pages[i].pa+cam_pages[i].bytes;
    CHECK(in,"no page for %llx",(unsigned long long)pa);
    if (hit(Access)) return 1;
    uint32_t r=0;
    switch (window) {
    case CamGcc:
        if (offset==GccAxi) {if (write) m.gcc[2]=(*v&1)|(*v&1 ? 0 : CBCR_OFF); r=m.gcc[2];}
        else r=m.gcc[offset!=GccAhb];
        break;
    case CamCc: r=camcc(offset,write,*v);break;
    case CamCci: r=i2c(0,offset,write,*v);break;
    case CamCci0: r=i2c(1,offset,write,*v);break;
    case CamTlmm: r=tlmm(offset,write,*v);break;
    case CamRsc: r=rsc(offset,write,*v);break;
    case CamDb: r=m.db[offset/4];break;
    case CamPhy: r=lanes(0,offset,write,*v);break;
    case CamPhy5: r=lanes(1,offset,write,*v);break;
    case CamPhy1: r=lanes(2,offset,write,*v);break;
    case CamCsid: r=receiver(offset,write,*v);break;
    case CamIfe: r=engine(offset,write,*v);break;
    case CamSmmu: r=smmu_block(offset,write,*v);break;
    }
    if (!write) *v=r;
    return 0;
}
int cam_hw_read(unsigned w,uint32_t o,uint32_t *v) {return access_hw(w,o,false,v);}
int cam_hw_write(unsigned w,uint32_t o,uint32_t v) {return access_hw(w,o,true,&v);}
void cam_hw_us(unsigned us) {m.ns+=us*1000ull;}
void cam_hw_ms(unsigned ms) {CHECK(ms<=100,"long sleep %u",ms);m.ns+=ms*1000000ull;if (tick) tick();}
const char *cam_hw_stop(void) {m.stops++;return hit(Stop) ? "test stop" : NULL;}
bool cam_hw_lease(void) {m.leases++;CHECK(!m.leased,"lease taken twice");if (hit(LeaseGone)) {m.ns+=250000000;return false;}return m.leased=true;}
void cam_hw_unlease(void) {CHECK(m.leased,"lease dropped twice");m.leased=false;}
void cam_hw_say(const char *phase,bool drain) {CHECK(phase && *phase,"no phase name");if (drain) m.ns+=20000000,m.said+=20000000;}
bool cam_hw_open(void) {return m.fault!=NoMap;}
static void survey(void)
{
    state=(struct cam_state){.sensor=cam};
    for (unsigned op=1;op<=3;op++) {
        const int rc=cam_run(&state,op);
        CHECK(!rc,"survey %u gave %d",op,rc);
    }
}
