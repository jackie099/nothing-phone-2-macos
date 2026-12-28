// SPDX-License-Identifier: BSD-2-Clause-Patent
// The camera sequence itself: plain C, no kernel calls, so that tests/media/camera runs exactly this file against a register model.
#include "PongCamera.h"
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
#include "PongCameraSensor.h"
#include "PongCameraFront.h"
#include "PongCameraMain.h"

const uint64_t cam_base[CamWindows]={
    [CamGcc]=0x00100000, [CamCc]=0x0ade0000, [CamCci]=0x0ac16000, [CamTlmm]=CAM_TLMM, [CamRsc]=0x17a20000, [CamDb]=0x80860000,
    [CamPhy]=0x0ace8000, [CamCsid]=0x0acc6000, [CamIfe]=0x0acc7000, [CamSmmu]=0x15000000,
    [CamCci0]=0x0ac15000, [CamPhy5]=0x0acee000, [CamPhy1]=0x0ace6000,
};
const char *const cam_window_name[CamWindows]={
    [CamGcc]="gcc", [CamCc]="camcc", [CamCci]="cci1", [CamTlmm]="tlmm", [CamRsc]="rsc", [CamDb]="cmd-db",
    [CamPhy]="csiphy2", [CamCsid]="csid-lite0", [CamIfe]="ife-lite0", [CamSmmu]="smmu",
    [CamCci0]="cci0", [CamPhy5]="csiphy5", [CamPhy1]="csiphy1",
};
const struct cam_page cam_pages[CAM_PAGES]={
    {CamGcc,0x00134000,0x4000},{CamCc,0x0adf0000,0x8000},{CamCci,0x0ac14000,0x4000},
    {CamTlmm,CAM_PIN_PAGE(CamPinMclk),0x4000},{CamTlmm,CAM_PIN_PAGE(CamPinSda),0x4000},{CamTlmm,CAM_PIN_PAGE(CamPinReset),0x4000},
    {CamRsc,0x17a20000,0x4000},{CamDb,0x80860000,0x20000},
    // PLL0; CSIPHY2; CSID-lite0 with its write engine; the SMMU's registers up to its last bank.
    {CamCc,0x0ade0000,0x4000},{CamPhy,0x0ace8000,0x4000},{CamCsid,0x0acc4000,0x4000},{CamIfe,0x0acc4000,0x4000},{CamSmmu,0x15000000,0x100000},
    // The front camera: its pins (118 is in the page of 117), CCI0 and CSIPHY5.
    {CamTlmm,CAM_PIN_PAGE(CamPinFrontMclk),0x4000},{CamTlmm,CAM_PIN_PAGE(CamPinFrontSda),0x4000},{CamCci0,0x0ac14000,0x4000},{CamPhy5,0x0acec000,0x4000},
    // The main camera: its reset pin (GPIO 24 to 27 share a page, 28 begins the next one) and CSIPHY1. Its other pins and CCI0 are above.
    {CamTlmm,CAM_PIN_PAGE(CamPinMainReset),0x4000},{CamPhy1,0x0ace4000,0x4000},
};
CAM_ASSERT(CAM_PIN_PAGE(CamPinSda)==CAM_PIN_PAGE(CamPinScl) && CAM_PIN_PAGE(CamPinFrontSda)==CAM_PIN_PAGE(CamPinFrontScl) &&
           CAM_PIN_PAGE(CamPinReset)==CAM_PIN_PAGE(CamPinFrontReset) && CAM_PIN_PAGE(CamPinMainMclk)==CAM_PIN_PAGE(CamPinMclk) &&
           CAM_PIN_PAGE(CamPinMainSda)==CAM_PIN_PAGE(CamPinSda) && CAM_PIN_PAGE(CamPinMainScl)==CAM_PIN_PAGE(CamPinSda),"these pins share a page");

// GCC (gcc-sm8450.c). The first two are always on in Linux and are only read here.
enum {GccAhb=0x36004, GccXo=0x36020, GccAxi=0x36010};
// CAMCC (camcc-sm8450.c). An RCG has CMD at +0 and CFG at +4.
enum {Titan=0x131dc, GdscClk=0x1320c, RcgAhb=0x10034, RcgNoc=0x13194, RcgCci=0x13148, RcgMclk=0x15038,
      ClkNoc=0x131ac, ClkAhb=0x13164, ClkCci=0x13160, ClkMclk=0x15050,
      RcgRx=0x1104c, RcgTimer=0x15124, RcgLite=0x13000, RcgCsid=0x13024,
      ClkLiteAhb=0x13048, ClkCpasLite=0x13020, ClkLite=0x13018, ClkCsid=0x1303c, ClkRx=0x13044, ClkPhy=0x15140, ClkTimer=0x1513c,
      // the front camera's own
      RcgCci0=0x1312c, ClkCci0=0x13144, RcgMclk5=0x1508c, ClkMclk5=0x150a4, RcgTimer5=0x1518c, ClkTimer5=0x151a4, ClkPhy5=0x151a8,
      // the main camera's own. CCI0 it shares with the front
      RcgMclk1=0x1501c, ClkMclk1=0x15034, RcgTimer1=0x15104, ClkTimer1=0x1511c, ClkPhy1=0x15120};
// PLL0 (clk-alpha-pll.c, Lucid OLE), at the start of CAMCC
enum {PllMode=0, PllOpmode=4, PllState=8, PllStatus=0xc, PllL=0x10, PllAlpha=0x14, PllUser=0x18, PllUserU=0x1c, PllConfig=0x20, PllConfigU=0x24,
      PllConfigU1=0x28, PllTest=0x2c, PllTestU=0x30, PllTestU1=0x34, PllTestU2=0x38};
// CSIPHY v2.1.3, numbers 1, 2 and 5 alike (camss-csiphy-3ph-1-0.c): control and status words behind the lanes, which are at 0, 0x400, 0x800, 0xc00 and 0xe00.
// As three trios of C-PHY, the main camera's way: at 0, 0x400 and 0x800, with other registers.
#define PHY(n) (0x1000u+4u*(n))
#define PHY_STATUS(n) (0x10b0u+4u*(n))
#define PHY_LANES(X) X(0x000) X(0x400) X(0x800) X(0xc00) X(0xe00)
#define PHY_TRIOS(X) X(0x000) X(0x400) X(0x800)
#define TRIO_STATUS(n) (0x358u+0x400u*(n))
// CSID-lite0 (camss-csid-680.c, cam_ife_csid_lite680.h)
enum {CsidVersion=0, CsidResetCfg=0xc, CsidResetCmd=0x10, CsidIrqCmd=0x14, CsidUpdate=0x18, CsidTopIrq=0x7c, CsidTopMask=0x80, CsidTopClear=0x84,
      CsidDoneIrq=0x8c, CsidDoneMask=0x90, CsidDoneClear=0x94, CsidRxIrq=0x9c, CsidRxMask=0xa0, CsidRxClear=0xa4, Rdi0Irq=0xec, Rdi0Mask=0xf0,
      Rdi0Clear=0xf4, CsidRxCfg0=0x200, CsidRxCfg1=0x204, CsidCapture=0x208, CsidShortPacket=0x218, CsidLongPacket=0x220, CsidCphyHeader=0x22c, CsidPackets=0x240,
      CsidEcc=0x244, CsidCrc=0x248, Rdi0Cfg0=0x500, Rdi0Ctrl=0x504, Rdi0Cfg1=0x510, Rdi0DropPeriod=0x544, Rdi0IrqPattern=0x548, Rdi0IrqPeriod=0x54c};
#define RAW10 0x2bu
#define DONE_RDI0 (1u<<1)
// Its write engine, IFE-lite0 (camss-vfe-680.c, cam_vfe_lite68x.h), 0x1000 further on
enum {IfeVersion=0, IfeTopIrq=0x1c, IfeTopMask=0x24, IfeBusMask=0x218, IfeBusIrq=0x228, IfeViolation=0x264, IfeOverflow=0x268, IfeImage=0x270,
      WmCfg=0x400, WmAddress=0x404, WmIncrement=0x408, WmImage0=0x40c, WmImage1=0x410, WmImage2=0x414, WmPacker=0x418, WmIrqPeriod=0x430,
      WmIrqPattern=0x434, WmDropPeriod=0x438, WmDropPattern=0x43c, WmPrefetch=0x460, WmAt=0x470};
// CCI v2, master 0 of CCI1 or CCI0, or master 1 of CCI0: its bus registers are 0x100 further on, its queues 0x200 (i2c-qcom-cci.c)
enum {CciVersion=0, CciReset=4, CciStart=8, CciHalt=0x34, CciScl=0x100, CciSda0=0x104, CciSda1=0x108, CciSda2=0x10c,
      CciMisc=0x110, CciData=0x118, CciLevel=0x11c, CciBus=0x100, CciExec=0x300, CciCount=0x304, CciLoad=0x310, CciQueue=0x100, CciQueues=0x200,
      CciGlobalClear=0xc00, CciMask=0xc04, CciClear=0xc08, CciStatus=0xc0c};
// DRV2 active TCS 0-2. Never look at 3-7, they belong to sleep and wake.
enum {TcsIrq=0xd00, TcsPending=0xd04, TcsAck=0xd08, TcsSpan=0x2a0, TcsWait=0x10, TcsCtl=0x14, TcsIdle=0x18, TcsEnable=0x1c,
      TcsCmd=0x30, TcsAddr=0x34, TcsData=0x38, TcsDone=0x3c, TcsAnswer=0x40, TcsSlots=3};
#define TCS_ARM (1u<<16)
#define TCS_GO (1u<<24)
#define TCS_DONE 0x10100u

enum {OnlyBack=1u<<CamBack, OnlyFront=1u<<CamFront, OnlyMain=1u<<CamMain, OnCci0=OnlyFront|OnlyMain, All=OnlyBack|OnCci0};     // whose register it is
struct cam_reg {uint8_t window; bool write; uint32_t first,last; uint8_t whose;};
#define PIN_BACK(name,number) {CamTlmm,true,0x1000u*(number),0x1000u*(number)+4,OnlyBack},
#define PIN_FRONT(name,number) {CamTlmm,true,0x1000u*(number),0x1000u*(number)+4,OnlyFront},
#define PIN_MAIN(name,number) {CamTlmm,true,0x1000u*(number),0x1000u*(number)+4,OnlyMain},
#define TCS(i) {CamRsc,true,TcsIrq+TcsSpan*(i)+TcsWait,TcsIrq+TcsSpan*(i)+TcsCtl,All},{CamRsc,false,TcsIrq+TcsSpan*(i)+TcsIdle,TcsIrq+TcsSpan*(i)+TcsIdle,All}, \
    {CamRsc,true,TcsIrq+TcsSpan*(i)+TcsEnable,TcsIrq+TcsSpan*(i)+TcsEnable,All},{CamRsc,true,TcsIrq+TcsSpan*(i)+TcsCmd,TcsIrq+TcsSpan*(i)+TcsData,All}, \
    {CamRsc,false,TcsIrq+TcsSpan*(i)+TcsDone,TcsIrq+TcsSpan*(i)+TcsAnswer,All}
#define LANE(base) {CamPhy,true,(base),(base)+0x3c,OnlyBack},{CamPhy,true,(base)+0x90,(base)+0xa0,OnlyBack}, \
    {CamPhy5,true,(base),(base)+0x3c,OnlyFront},{CamPhy5,true,(base)+0x90,(base)+0xa0,OnlyFront},
#define TRIO(base) {CamPhy1,true,(base)+0x204,(base)+0x22c,OnlyMain},{CamPhy1,true,(base)+0x240,(base)+0x244,OnlyMain},{CamPhy1,true,(base)+0x254,(base)+0x254,OnlyMain}, \
    {CamPhy1,true,(base)+0x260,(base)+0x278,OnlyMain},{CamPhy1,true,(base)+0x284,(base)+0x294,OnlyMain},{CamPhy1,true,(base)+0x2bc,(base)+0x2bc,OnlyMain}, \
    {CamPhy1,true,(base)+0x2e4,(base)+0x2fc,OnlyMain},{CamPhy1,true,(base)+0x310,(base)+0x310,OnlyMain},{CamPhy1,false,(base)+0x358,(base)+0x358,OnlyMain},
#define CCI(window,whose) {window,false,CciVersion,CciVersion,whose},{window,true,CciReset,CciStart,whose},{window,true,CciHalt,CciHalt,whose}, \
    {window,true,CciGlobalClear,CciClear,whose},{window,false,CciStatus,CciStatus,whose},
#define CCI_QUEUE(window,at,whose) {window,true,(at)+CciExec,(at)+CciExec,whose},{window,false,(at)+CciCount,(at)+CciCount,whose},{window,true,(at)+CciLoad,(at)+CciLoad,whose},
#define CCI_BUS(window,m,whose) {window,true,CciBus*(m)+CciScl,CciBus*(m)+CciMisc,whose},{window,false,CciBus*(m)+CciData,CciBus*(m)+CciLevel,whose}, \
    CCI_QUEUE(window,CciQueues*(m),whose) CCI_QUEUE(window,CciQueues*(m)+CciQueue,whose)
static const struct cam_reg registers[]={
    {CamGcc,false,GccAhb,GccAhb,All},{CamGcc,false,GccXo,GccXo,All},{CamGcc,true,GccAxi,GccAxi,All},
    {CamCc,true,Titan,Titan,All},{CamCc,true,GdscClk,GdscClk,All},
    {CamCc,true,RcgAhb,RcgAhb+4,All},{CamCc,true,RcgNoc,RcgNoc+4,All},{CamCc,true,RcgCci,RcgCci+4,OnlyBack},{CamCc,true,RcgMclk,RcgMclk+4,OnlyBack},
    {CamCc,true,ClkNoc,ClkNoc,All},{CamCc,true,ClkAhb,ClkAhb,All},{CamCc,true,ClkCci,ClkCci,OnlyBack},{CamCc,true,ClkMclk,ClkMclk,OnlyBack},
    CCI(CamCci,OnlyBack) CCI_BUS(CamCci,0,OnlyBack) CCI(CamCci0,OnCci0) CCI_BUS(CamCci0,0,OnlyFront) CCI_BUS(CamCci0,1,OnlyMain)
    CAM_PIN_LIST_BACK(PIN_BACK) CAM_PIN_LIST_FRONT(PIN_FRONT) CAM_PIN_LIST_MAIN(PIN_MAIN)
    {CamRsc,false,0,0,All},{CamRsc,false,0xc,0xc,All},{CamRsc,true,TcsIrq,TcsIrq,All},{CamRsc,false,TcsPending,TcsPending,All},{CamRsc,true,TcsAck,TcsAck,All},
    TCS(0),TCS(1),TCS(2),
    {CamDb,false,0,0x1fffc,All},
    {CamCc,true,PllMode,PllOpmode,All},{CamCc,false,PllState,PllStatus,All},{CamCc,true,PllL,PllTestU2,All},
    {CamCc,true,RcgRx,RcgRx+4,All},{CamCc,true,RcgTimer,RcgTimer+4,OnlyBack},{CamCc,true,RcgLite,RcgLite+4,All},{CamCc,true,RcgCsid,RcgCsid+4,All},
    {CamCc,true,ClkLiteAhb,ClkLiteAhb,All},{CamCc,true,ClkCpasLite,ClkCpasLite,All},{CamCc,true,ClkLite,ClkLite,All},{CamCc,true,ClkCsid,ClkCsid,All},
    {CamCc,true,ClkRx,ClkRx,All},{CamCc,true,ClkPhy,ClkPhy,OnlyBack},{CamCc,true,ClkTimer,ClkTimer,OnlyBack},
    {CamCc,true,RcgCci0,RcgCci0+4,OnCci0},{CamCc,true,RcgMclk5,RcgMclk5+4,OnlyFront},{CamCc,true,RcgTimer5,RcgTimer5+4,OnlyFront},
    {CamCc,true,ClkCci0,ClkCci0,OnCci0},{CamCc,true,ClkMclk5,ClkMclk5,OnlyFront},{CamCc,true,ClkPhy5,ClkPhy5,OnlyFront},{CamCc,true,ClkTimer5,ClkTimer5,OnlyFront},
    {CamCc,true,RcgMclk1,RcgMclk1+4,OnlyMain},{CamCc,true,RcgTimer1,RcgTimer1+4,OnlyMain},{CamCc,true,ClkMclk1,ClkMclk1,OnlyMain},
    {CamCc,true,ClkPhy1,ClkPhy1,OnlyMain},{CamCc,true,ClkTimer1,ClkTimer1,OnlyMain},
    PHY_LANES(LANE) PHY_TRIOS(TRIO)
    {CamPhy,true,PHY(0),PHY(0),OnlyBack},{CamPhy,true,PHY(5),PHY(7),OnlyBack},{CamPhy,true,PHY(11),PHY(21),OnlyBack},{CamPhy,false,PHY_STATUS(0),PHY_STATUS(15),OnlyBack},
    {CamPhy5,true,PHY(0),PHY(0),OnlyFront},{CamPhy5,true,PHY(5),PHY(7),OnlyFront},{CamPhy5,true,PHY(11),PHY(21),OnlyFront},{CamPhy5,false,PHY_STATUS(0),PHY_STATUS(15),OnlyFront},
    {CamPhy1,true,PHY(0),PHY(0),OnlyMain},{CamPhy1,true,PHY(5),PHY(7),OnlyMain},{CamPhy1,true,PHY(11),PHY(21),OnlyMain},{CamPhy1,true,PHY(33),PHY(33),OnlyMain},
    {CamPhy1,true,PHY(35),PHY(35),OnlyMain},{CamPhy1,false,PHY_STATUS(0),PHY_STATUS(15),OnlyMain},{CamCsid,false,CsidCphyHeader,CsidCphyHeader,OnlyMain},
    {CamCsid,false,CsidVersion,CsidVersion,All},{CamCsid,true,CsidResetCfg,CsidUpdate,All},{CamCsid,false,CsidTopIrq,CsidTopIrq,All},{CamCsid,true,CsidTopMask,CsidTopClear,All},
    {CamCsid,false,CsidDoneIrq,CsidDoneIrq,All},{CamCsid,true,CsidDoneMask,CsidDoneClear,All},{CamCsid,false,CsidRxIrq,CsidRxIrq,All},{CamCsid,true,CsidRxMask,CsidRxClear,All},
    {CamCsid,false,Rdi0Irq,Rdi0Irq,All},{CamCsid,true,Rdi0Mask,Rdi0Clear,All},{CamCsid,true,CsidRxCfg0,CsidCapture,All},{CamCsid,false,CsidShortPacket,CsidShortPacket,All},
    {CamCsid,false,CsidLongPacket,CsidLongPacket,All},{CamCsid,false,CsidPackets,CsidCrc,All},{CamCsid,true,Rdi0Cfg0,Rdi0Ctrl,All},{CamCsid,true,Rdi0Cfg1,Rdi0Cfg1,All},
    {CamCsid,true,Rdi0DropPeriod,Rdi0IrqPeriod,All},
    {CamIfe,false,IfeVersion,IfeVersion,All},{CamIfe,false,IfeTopIrq,IfeTopIrq+4,All},{CamIfe,true,IfeTopMask,IfeTopMask+4,All},{CamIfe,true,IfeBusMask,IfeBusMask+4,All},
    {CamIfe,false,IfeBusIrq,IfeBusIrq+4,All},{CamIfe,false,IfeViolation,IfeOverflow,All},{CamIfe,false,IfeImage,IfeImage,All},{CamIfe,true,WmCfg,WmPacker,All},
    {CamIfe,true,WmIrqPeriod,WmDropPattern,All},{CamIfe,true,WmPrefetch,WmPrefetch,All},{CamIfe,false,WmAt,WmAt,All},
};
#undef PIN_BACK
#undef PIN_FRONT
#undef PIN_MAIN
#undef TCS
#undef LANE
#undef TRIO
#undef CCI
#undef CCI_BUS
#undef CCI_QUEUE
static bool smmu_allowed(uint32_t offset,bool write);           // PongCameraRoute.h: reads for the survey, writes only to our group and bank

static bool listed(unsigned whose,unsigned window,uint32_t offset,bool write)    // All: for any of them
{
    if (offset&3) return false;
    if (window==CamSmmu) return smmu_allowed(offset,write);
    for (size_t i=0;i<sizeof registers/sizeof *registers;i++) {
        const struct cam_reg *r=&registers[i];
        if (r->window==window && offset>=r->first && offset<=r->last) return (r->write || !write) && (r->whose&whose);
    }
    return false;
}
bool cam_allowed(unsigned window,uint32_t offset,bool write) {return listed(All,window,offset,write);}
static bool ours(const struct cam_state *c,unsigned window,uint32_t offset,bool write)
{
    return listed(1u<<c->sensor,window,offset,write);
}
#include "PongCameraPart.h"

// ---- Access. After the first trouble c->bad is set and nothing more is read or written until someone clears it. ----
static bool stop(struct cam_state *c,const char *why,unsigned window,uint32_t reg,uint32_t got,uint32_t want)
{
    struct cam_stop *s=c->lowering ? &c->down : &c->up;
    if (!s->why) *s=(struct cam_stop){.phase=c->phase,.why=why,.window=(uint8_t)window,.reg=reg,.got=got,.want=want};
    c->bad=true;
    return false;
}
static uint32_t rd(struct cam_state *c,unsigned window,uint32_t reg)
{
    uint32_t v=~0u;
    if (c->bad) return ~0u;
    if (!ours(c,window,reg,false)) {stop(c,"register is not on the list",window,reg,0,0);return ~0u;}
    if (cam_hw_read(window,reg,&v)) {stop(c,"read fault",window,reg,0,0);return ~0u;}
    return v;
}
static void wr(struct cam_state *c,unsigned window,uint32_t reg,uint32_t v)
{
    if (c->bad) return;
    if (!ours(c,window,reg,true)) stop(c,"register is not on the list",window,reg,0,v);
    else if (cam_hw_write(window,reg,v)) stop(c,"write fault",window,reg,0,v);
}
static bool poll(struct cam_state *c,unsigned window,uint32_t reg,uint32_t mask,uint32_t want,unsigned us,const char *why)
{
    uint32_t v=0;
    for (unsigned t=0;;t+=2) {
        v=rd(c,window,reg);
        if (c->bad) return false;
        if ((v&mask)==want) return true;
        if (t>=us) return stop(c,why,window,reg,v,want);
        cam_hw_us(2);
    }
}
static bool set(struct cam_state *c,unsigned window,uint32_t reg,uint32_t v,uint32_t mask)
{
    wr(c,window,reg,v);
    return poll(c,window,reg,mask,v&mask,100,"value did not stick");
}
// Names the step and, on the way up, checks that the desktop is still in charge. `drain` lets the console empty first.
static bool phase(struct cam_state *c,const char *name,bool drain)
{
    c->phase=name;
    cam_hw_say(name,drain);
    if (c->bad) return false;
    const char *why=c->lowering ? NULL : cam_hw_stop();
    return !why || stop(c,why,CamWindows,0,0,0);
}

// ---- Command database ----
static bool resolve(struct cam_state *c)
{
    // The names this sensor needs, eight letters each, filled up with zeros.
    uint32_t id[CamVotes][2]={{0}};
    for (unsigned v=0;v<votes(c);v++) {
        const char *name=vote_name(c,v);
        for (unsigned i=0;i<8 && name[i];i++) id[v][i/4]|=(uint32_t)(uint8_t)name[i]<<8*(i%4);
    }
    const uint32_t version=rd(c,CamDb,0),magic=rd(c,CamDb,4);
    if (!c->bad && (!version || version==~0u || magic!=0x0c0330db)) return stop(c,"no command database",CamDb,4,magic,0x0c0330db);
    uint32_t address[CamVotes]={0};
    for (uint32_t h=8;h<136 && !c->bad;h+=16) {
        const uint32_t head=rd(c,CamDb,h),meta=rd(c,CamDb,h+4),type=head&0xffff,aux=144+(meta&0xffff),count=meta>>16;
        if (c->bad || !type) break;
        if (type!=3 && type!=4) continue;
        uint32_t at=144+(head>>16);
        if ((at&3) || !count || count>(0x20000-at)/24) return stop(c,"command database layout",CamDb,h,head,0);
        for (uint32_t i=0;i<count && !c->bad;i++,at+=24) {
            const uint32_t id0=rd(c,CamDb,at),id1=rd(c,CamDb,at+4);
            for (unsigned v=0;v<votes(c);v++) {
                if (vote_type(v)!=type || id[v][0]!=id0 || id[v][1]!=id1) continue;
                const uint32_t a=rd(c,CamDb,at+16),data=rd(c,CamDb,at+20);
                if (address[v]) return stop(c,"resource is listed twice",CamDb,at,a,address[v]);
                if (type==4 ? (a&0xffff000f)!=0x40000 : (a&0xffff0003)!=0x30000) return stop(c,"resource address",CamDb,at+16,a,0);
                address[v]=a;
                if (type!=3) continue;
                const uint32_t from=aux+(data>>16),bytes=data&0xffff;
                if ((from&1) || !bytes || (bytes&1) || bytes>32 || from+bytes>0x20000) return stop(c,"level table",CamDb,at+20,data,0);
                c->levels[v]=0;
                for (unsigned n=0;n<bytes/2;n++) {
                    const uint32_t p=from+2*n,word=rd(c,CamDb,p&~3u),level=p&2 ? word>>16 : word&0xffff;
                    if (n && !level) break;             // zero-padded
                    c->level[v][n]=level;
                    c->levels[v]=n+1;
                }
            }
        }
    }
    if (c->bad) return false;
    for (unsigned v=0;v<votes(c);v++) {
        if (!address[v]) return stop(c,"resource is missing",CamDb,0,v,0);
        for (unsigned w=0;w<v;w++) if (address[w]==address[v]) return stop(c,"two resources share an address",CamDb,0,address[v],0);
        c->address[v]=address[v];
    }
    // LOW_SVS (64) is what Linux asks for on this phone. The lowest entry that reaches it.
    c->mxc_target=0;
    for (unsigned n=c->levels[CamVoteMxc];n--;) if (c->level[CamVoteMxc][n]>=64) c->mxc_target=n;
    return c->mxc_target ? true : stop(c,"mxc.lvl has no low_svs entry",CamDb,0,0,64);
}

// ---- RPMh votes: one command per transaction, every staged word read back, the slot left as found ----
static bool tcs_run(struct cam_state *c,uint32_t address,uint32_t data,uint32_t *answer)
{
    const uint32_t pending=rd(c,CamRsc,TcsPending);
    unsigned slot=TcsSlots;
    for (unsigned i=0;i<TcsSlots;i++) {
        const uint32_t t=TcsIrq+TcsSpan*i,idle=rd(c,CamRsc,t+TcsIdle),ctl=rd(c,CamRsc,t+TcsCtl),on=rd(c,CamRsc,t+TcsEnable);
        if (c->bad) return false;
        if (c->tcs_lost&(1u<<i)) continue;
        if (!idle || idle==~0u || (ctl&TCS_GO)) return stop(c,"another owner's command is in flight",CamRsc,t+TcsCtl,ctl,0);
        if (!(pending&(1u<<i)) && !ctl && !on) slot=i;
    }
    if (slot==TcsSlots) return stop(c,"no free voting slot",CamRsc,TcsPending,pending,0);
    const uint32_t t=TcsIrq+TcsSpan*slot,bit=1u<<slot,op=answer ? 0x108u : 0x10108u;
    const uint32_t irq=rd(c,CamRsc,TcsIrq),wait=rd(c,CamRsc,t+TcsWait);
    uint32_t saved[3];
    for (unsigned i=0;i<3;i++) saved[i]=rd(c,CamRsc,t+TcsCmd+4*i);
    if (!c->bad && (irq==~0u || wait==~0u)) stop(c,"voting block does not answer",CamRsc,TcsIrq,irq,0);
    if (c->bad) return false;
    bool fired=false,done=false;
    set(c,CamRsc,TcsIrq,irq&~bit,~0u);
    set(c,CamRsc,t+TcsCmd,op,~0u);
    set(c,CamRsc,t+TcsAddr,address,~0u);
    if (!answer) set(c,CamRsc,t+TcsData,data,~0u);
    set(c,CamRsc,t+TcsWait,1,~0u);
    set(c,CamRsc,t+TcsEnable,1,~0u);
    // The complete command once more before it can leave.
    poll(c,CamRsc,t+TcsCmd,~0u,op,0,"staged command changed");
    poll(c,CamRsc,t+TcsAddr,~0u,address,0,"staged command changed");
    if (!answer) poll(c,CamRsc,t+TcsData,~0u,data,0,"staged command changed");
    poll(c,CamRsc,TcsPending,bit,0,0,"voting slot became busy");
    set(c,CamRsc,t+TcsCtl,TCS_ARM,~0u);
    if (!c->bad) {
        bool progress=(rd(c,CamRsc,t+TcsDone)&TCS_DONE)!=TCS_DONE;
        uint32_t status=0;
        if (!c->bad) {
            fired=true;
            wr(c,CamRsc,t+TcsCtl,TCS_ARM|TCS_GO);
        }
        for (unsigned n=0;n<10000 && !c->bad;n++) {        // 100 ms
            const uint32_t idle=rd(c,CamRsc,t+TcsIdle);
            status=rd(c,CamRsc,t+TcsDone);
            if (c->bad) break;
            if (!idle || (status&TCS_DONE)!=TCS_DONE) progress=true;
            else if (progress || (rd(c,CamRsc,TcsPending)&bit)) {done=!c->bad;break;}
            cam_hw_us(10);
        }
        if (fired && !done) {
            c->tcs_lost|=bit;
            return stop(c,"vote completion uncertain, slot kept",CamRsc,t+TcsDone,status,TCS_DONE);
        }
        if (answer) *answer=rd(c,CamRsc,t+TcsAnswer);
    }
    // Put the slot back, also after a refused command. Trouble here takes the slot out of use.
    const bool failed=c->bad;
    c->bad=false;
    if (fired) set(c,CamRsc,t+TcsCtl,TCS_ARM,~0u);
    set(c,CamRsc,t+TcsCtl,0,~0u);
    set(c,CamRsc,t+TcsEnable,0,~0u);
    if (fired) wr(c,CamRsc,TcsAck,bit);
    for (unsigned i=0;i<3;i++) set(c,CamRsc,t+TcsCmd+4*i,saved[i],~0u);
    set(c,CamRsc,t+TcsWait,wait,~0u);
    if (!c->bad) {
        const uint32_t now=rd(c,CamRsc,TcsIrq);
        set(c,CamRsc,TcsIrq,(now&~bit)|(irq&bit),bit);
    }
    if (c->bad) c->tcs_lost|=bit;
    c->bad|=failed;
    return !c->bad;
}
static bool tcs(struct cam_state *c,uint32_t address,uint32_t data,uint32_t *answer)
{
    if (c->bad) return false;
    if (!cam_hw_lease()) return stop(c,"voting slots are held by another driver",CamRsc,0,0,0);
    const bool ok=tcs_run(c,address,data,answer);
    cam_hw_unlease();
    return ok;
}
// VRM: +0 millivolts, +4 enable, +8 mode. ARC: +0 level index. A read answers with this processor's own vote.
enum {VrmVolt=0, VrmOn=4, VrmMode=8};
static uint32_t vote_read(struct cam_state *c,unsigned v,uint32_t field)
{
    static const uint32_t mask[3]={0x1fff,1,7};
    uint32_t answer=~0u;
    if (!tcs(c,c->address[v]+field,0,&answer)) return ~0u;
    if (answer==~0u) {stop(c,"vote read gave nothing",CamRsc,c->address[v]+field,answer,0);return ~0u;}
    return vote_type(v)==4 ? answer&mask[field/4] : answer;
}
// The only door for a vote. MMCX has no case here, and MXC can only go up, to low_svs.
static bool vote_write(struct cam_state *c,unsigned v,uint32_t field,uint32_t value)
{
    bool ok=false;
    switch (v) {
    case CamVoteMxc:
        ok=!field && value==c->mxc_target && c->item[CamItemMxc].known && value>c->item[CamItemMxc].before[0];
        break;
    case CamVoteCore: case CamVoteAnalog: case CamVoteIo: case CamVoteCustom: case CamVoteFocus:
        ok=v<votes(c) && ((field==VrmVolt && value==rail_mv(c,v-CamVoteCore)) || (field==VrmOn && value<=1) || (field==VrmMode && value==7));
        break;
    }
    if (!ok) return stop(c,"this vote is not allowed",CamRsc,c->address[v]+field,value,0);
    return tcs(c,c->address[v]+field,value,NULL);
}

// ---- Look: fills in `before`, or `now` for the check at the end ----
#define COUNT(a) (sizeof(a)/sizeof *(a))
#define CFG_SOURCE 0x0000371fu      // mode, source, divider: all zero is the 19.2 MHz crystal, undivided
#define CFG_HW (1u<<20)
#define RCG_BUSY 0xf3u              // CMD: update, forced root, and the four "changed but not loaded" bits
#define CBCR_OFF (1u<<31)
#define GDSC_ON (1u<<31)
#define GDSC_MASK 0x80fff007u       // PWR_ON, the three waits, SW_OVERRIDE, HW_CONTROL, SW_COLLAPSE
#define GDSC_FIRMWARE 0x0022f001u   // as the firmware leaves it on Cape: off, waits 2/2/15. Linux uses the same waits.
#define GDSC_RETAIN (1u<<11)

static void keep(struct cam_state *c,unsigned item,bool first,unsigned word,uint32_t v)
{
    struct cam_item_state *s=&c->item[item];
    s->now[word]=v;
    if (first) s->before[word]=v;
}
static void look_gcc(struct cam_state *c,bool first)
{
    c->gcc_ahb=rd(c,CamGcc,GccAhb);
    c->gcc_xo=rd(c,CamGcc,GccXo);
    keep(c,CamItemGccAxi,first,0,rd(c,CamGcc,GccAxi));
}
// The camera block hangs off these two. Without them an access can reset the phone, so both must run.
static bool gate(struct cam_state *c)
{
    look_gcc(c,false);
    if (c->bad) return false;
    if ((c->gcc_ahb&(1u|CBCR_OFF))!=1) return stop(c,"camera AHB clock is off",CamGcc,GccAhb,c->gcc_ahb,1);
    if ((c->gcc_xo&(1u|CBCR_OFF))!=1) return stop(c,"camera XO clock is off",CamGcc,GccXo,c->gcc_xo,1);
    return true;
}
static void look_pins(struct cam_state *c,bool first)
{
    for (unsigned i=0;i<PinCount;i++) {
        keep(c,CamItemPinMclk+i,first,0,rd(c,CamTlmm,pin_reg(c,i)));
        keep(c,CamItemPinMclk+i,first,1,rd(c,CamTlmm,pin_reg(c,i)+4));
    }
}
static void look_rail(struct cam_state *c,unsigned i,bool first)
{
    for (unsigned f=0;f<3;f++) keep(c,CamItemRailCore+i,first,f,vote_read(c,CamVoteCore+i,4*f));
}

static bool survey_bus(struct cam_state *c)
{
    if (!phase(c,"gcc",false) || !gate(c) || !phase(c,"command-db",false) || !resolve(c) || !phase(c,"voting-block",false)) return false;
    c->rsc_version=rd(c,CamRsc,0);
    c->rsc_caps=rd(c,CamRsc,0xc);
    if (!c->bad && (c->rsc_version!=0x20700 || c->rsc_caps==~0u || ((c->rsc_caps>>12)&63)<8 || (c->rsc_caps>>27)<3))
        return stop(c,"voting block layout",CamRsc,0,c->rsc_version,0x20700);
    if (!phase(c,"pins",false)) return false;
    look_pins(c,true);
    look_gcc(c,true);
    for (unsigned i=0;i<PinCount && !c->bad;i++) {
        const uint32_t cfg=c->item[CamItemPinMclk+i].before[0];
        if (cfg&~0x1c3u) return stop(c,"pin is in use",CamTlmm,pin_reg(c,i),cfg,cfg&0x1c3u);   // only pull and drive may be set
    }
    for (unsigned i=0;i<PinCount;i++) c->item[CamItemPinMclk+i].known=!c->bad;
    c->item[CamItemGccAxi].known=!c->bad;
    return !c->bad;
}
// All sources on the crystal and at rest, all clocks off. The picture path's own ones are a second set.
static bool survey_clock_set(struct cam_state *c,bool picture)
{
    const unsigned r0=picture ? BaseRcgs : 0,r1=picture ? RcgCount : BaseRcgs,c0=picture ? BaseClocks : 0,c1=picture ? ClkCount : BaseClocks;
    for (unsigned i=r0;i<r1;i++) {
        keep(c,CamItemRcgAhb+i,true,0,rd(c,CamCc,rcg_reg(c,i)+4));
        keep(c,CamItemRcgAhb+i,true,1,rd(c,CamCc,rcg_reg(c,i)));
    }
    for (unsigned i=c0;i<c1;i++) keep(c,CamItemClkNoc+i,true,0,rd(c,CamCc,clk_reg_of(c,i)));
    if (c->bad) return false;
    for (unsigned i=r0;i<r1;i++) {
        const uint32_t *b=c->item[CamItemRcgAhb+i].before;
        if (b[0]&CFG_SOURCE) return stop(c,"clock source is not the crystal",CamCc,rcg_reg(c,i)+4,b[0],0);
        if (b[1]&RCG_BUSY) return stop(c,"clock source has an unfinished change",CamCc,rcg_reg(c,i),b[1],0);
    }
    for (unsigned i=c0;i<c1;i++)
        if (c->item[CamItemClkNoc+i].before[0]&1) return stop(c,"camera clock is already on",CamCc,clk_reg_of(c,i),c->item[CamItemClkNoc+i].before[0],0);
    for (unsigned i=r0;i<r1;i++) c->item[CamItemRcgAhb+i].known=true;
    for (unsigned i=c0;i<c1;i++) c->item[CamItemClkNoc+i].known=true;
    return true;
}
static bool survey_clocks(struct cam_state *c)
{
    if (!phase(c,"camera-clocks",true) || !gate(c)) return false;
    keep(c,CamItemGdscClk,true,0,rd(c,CamCc,GdscClk));
    keep(c,CamItemTitan,true,0,rd(c,CamCc,Titan));
    if (!survey_clock_set(c,false)) return false;
    const uint32_t titan=c->item[CamItemTitan].before[0];
    if ((titan&GDSC_MASK)!=GDSC_FIRMWARE) return stop(c,"TITAN_TOP is not as the firmware leaves it",CamCc,Titan,titan,GDSC_FIRMWARE);
    c->item[CamItemGdscClk].known=c->item[CamItemTitan].known=true;
    return true;
}
static bool survey_votes(struct cam_state *c)
{
    if (!phase(c,"votes",true)) return false;
    const uint32_t mxc=vote_read(c,CamVoteMxc,0);
    c->mmcx=vote_read(c,CamVoteMmcx,0);
    keep(c,CamItemMxc,true,0,mxc);
    for (unsigned i=0;i<rails(c);i++) look_rail(c,i,true);
    if (c->bad) return false;
    if (mxc>=c->levels[CamVoteMxc]) return stop(c,"mxc.lvl vote is not a level",CamRsc,c->address[CamVoteMxc],mxc,c->levels[CamVoteMxc]);
    for (unsigned i=0;i<rails(c);i++)
        if (c->item[CamItemRailCore+i].before[1]) return stop(c,"camera rail is already on",CamRsc,c->address[CamVoteCore+i]+VrmOn,1,0);
    for (unsigned i=0;i<rails(c);i++) c->item[CamItemRailCore+i].known=true;
    c->item[CamItemMxc].known=true;
    return true;
}

// ---- Single changes. Each marks its item as touched before the first write. ----
static bool raise_mxc(struct cam_state *c)
{
    struct cam_item_state *s=&c->item[CamItemMxc];
    if (c->bad || s->before[0]>=c->mxc_target) return !c->bad;
    s->touched=true;
    vote_write(c,CamVoteMxc,0,c->mxc_target);
    s->now[0]=vote_read(c,CamVoteMxc,0);
    if (!c->bad && s->now[0]!=c->mxc_target) stop(c,"mxc.lvl vote did not take",CamRsc,c->address[CamVoteMxc],s->now[0],c->mxc_target);
    cam_hw_ms(1);
    return !c->bad;
}
static bool titan_on(struct cam_state *c)
{
    if (c->bad) return false;
    c->item[CamItemTitan].touched=true;
    const uint32_t v=rd(c,CamCc,Titan);
    if (!c->bad && (v&GDSC_MASK)!=GDSC_FIRMWARE) return stop(c,"TITAN_TOP changed",CamCc,Titan,v,GDSC_FIRMWARE);
    wr(c,CamCc,Titan,v&~1u);
    if (!poll(c,CamCc,Titan,GDSC_ON,GDSC_ON,2000,"TITAN_TOP did not come up")) return false;
    cam_hw_us(1);
    wr(c,CamCc,Titan,(v&~1u&~GDSC_ON)|GDSC_RETAIN);
    return poll(c,CamCc,Titan,GDSC_MASK|GDSC_RETAIN,(GDSC_FIRMWARE&~1u)|GDSC_ON|GDSC_RETAIN,100,"TITAN_TOP did not stay up");
}
static bool titan_off(struct cam_state *c)
{
    const uint32_t v=rd(c,CamCc,Titan);
    wr(c,CamCc,Titan,(v&~GDSC_ON)|1u);
    return poll(c,CamCc,Titan,GDSC_ON|1u,1,2000,"TITAN_TOP did not go off");
}
// Force the root on, load the new source, let go again: the order of Linux' shared clocks.
static bool source(struct cam_state *c,uint32_t reg,uint32_t cfg)
{
    uint32_t cmd=rd(c,CamCc,reg);
    if (rd(c,CamCc,reg+4)==cfg && !(cmd&RCG_BUSY)) return !c->bad;
    cmd&=~(CBCR_OFF|RCG_BUSY);
    wr(c,CamCc,reg,cmd|2u);
    poll(c,CamCc,reg,CBCR_OFF,0,500,"clock source did not start");
    wr(c,CamCc,reg+4,cfg);
    wr(c,CamCc,reg,cmd|3u);
    poll(c,CamCc,reg,1,0,500,"clock source did not switch");
    // Also after a failure, so that the root is not left forced on.
    const bool failed=c->bad;
    c->bad=false;
    wr(c,CamCc,reg,cmd&~3u);
    poll(c,CamCc,reg+4,~0u,cfg,0,"clock source did not stick");
    c->bad|=failed;
    return !c->bad;
}
static bool rcg_on(struct cam_state *c,unsigned i,uint32_t cfg)
{
    struct cam_item_state *s=&c->item[CamItemRcgAhb+i];
    if (c->bad) return false;
    s->touched=true;
    return source(c,rcg_reg(c,i),(s->before[0]&~(CFG_HW|CFG_SOURCE))|cfg|(rcg_hw(c,i) ? CFG_HW : 0));
}
static bool clock_on(struct cam_state *c,unsigned i)
{
    if (c->bad) return false;
    c->item[CamItemClkNoc+i].touched=true;
    wr(c,CamCc,clk_reg_of(c,i),rd(c,CamCc,clk_reg_of(c,i))|1u);
    return poll(c,CamCc,clk_reg_of(c,i),CBCR_OFF|1u,1,200,"camera clock did not start");
}
static bool clock_off(struct cam_state *c,unsigned i)
{
    wr(c,CamCc,clk_reg_of(c,i),rd(c,CamCc,clk_reg_of(c,i))&~1u);
    return poll(c,CamCc,clk_reg_of(c,i),CBCR_OFF|1u,CBCR_OFF,200,"camera clock did not stop");
}
static bool rail_on(struct cam_state *c,unsigned i,bool mode)
{
    const unsigned v=CamVoteCore+i;
    const uint32_t mv=rail_mv(c,i);
    struct cam_item_state *s=&c->item[CamItemRailCore+i];
    if (c->bad) return false;
    s->touched=true;
    vote_write(c,v,VrmVolt,mv);
    s->now[0]=vote_read(c,v,VrmVolt);
    if (!c->bad && s->now[0]!=mv) return stop(c,"rail voltage did not take",CamRsc,c->address[v],s->now[0],mv);
    if (mode) vote_write(c,v,VrmMode,7);
    vote_write(c,v,VrmOn,1);
    look_rail(c,i,false);
    if (!c->bad && s->now[0]!=mv) return stop(c,"rail voltage changed",CamRsc,c->address[v],s->now[0],mv);
    if (!c->bad && !s->now[1]) return stop(c,"rail did not turn on",CamRsc,c->address[v]+VrmOn,0,1);
    return !c->bad;
}
static bool rail_off(struct cam_state *c,unsigned i)
{
    const unsigned v=CamVoteCore+i;
    vote_write(c,v,VrmOn,0);
    const uint32_t on=vote_read(c,v,VrmOn);
    return !c->bad && (!on || stop(c,"rail did not turn off",CamRsc,c->address[v]+VrmOn,on,0));
}
// CFG: pull 0-1 (1 down, 3 up), function 2-5, drive 6-8 ((mA/2)-1), output enable 9. IO: input 0, output 1.
#define PIN_CFG(pull,function,ma,out) ((uint32_t)(pull)|(uint32_t)(function)<<2|((uint32_t)(ma)/2-1)<<6|(uint32_t)(out)<<9)
static bool pin_set(struct cam_state *c,unsigned item,uint32_t cfg)
{
    struct cam_item_state *s=&c->item[item];
    if (c->bad) return false;
    s->touched=true;
    return set(c,CamTlmm,pin_reg(c,item-CamItemPinMclk),(s->before[0]&~0x3ffu)|cfg,~0u);
}
static bool reset_drive(struct cam_state *c,bool high)
{
    if (c->bad) return false;
    c->item[CamItemPinReset].touched=true;
    set(c,CamTlmm,pin_reg(c,CamItemPinReset-CamItemPinMclk)+4,high ? 2u : 0,2);       // the level first, then the driver
    return pin_set(c,CamItemPinReset,PIN_CFG(0,0,2,1));
}

// ---- CCI1 or CCI0, one of its buses, polled. The block's interrupt stays off at the GIC. ----
#define CCI_RESET_DONE (1u<<24)
#define CCI_READ 1u                 // done, for bus 0. Those of bus 1 are 12 bits further up
#define CCI_WRITTEN (1u<<4)         // queue 0 has reported
static uint32_t cci_done(const struct cam_state *c,uint32_t bits) {return bits<<12*master(c);}
static uint32_t cci_error(const struct cam_state *c) {return master(c) ? 0x60ee6000 : 0x18000ee6;}
static uint32_t cci_nack(const struct cam_state *c) {return 3u<<(27+2*master(c));}
static uint32_t cci_halted(const struct cam_state *c) {return 1u<<(25+master(c));}
static uint32_t cci_bus(const struct cam_state *c,uint32_t reg) {return reg+CciBus*master(c);}
static uint32_t cci_at(const struct cam_state *c,unsigned q,uint32_t reg) {return reg+CciQueues*master(c)+CciQueue*q;}
static bool cci_wait(struct cam_state *c,uint32_t want,unsigned us,const char *late)
{
    uint32_t v=0;
    for (unsigned t=0;!c->bad;t+=10) {
        v=rd(c,cci(c),CciStatus);
        if (c->bad) break;
        if (v&(want|cci_error(c))) {
            c->cci_status=v;
            wr(c,cci(c),CciClear,v);
            wr(c,cci(c),CciGlobalClear,1);
            if (v&cci_nack(c)) return stop(c,no_answer(c),cci(c),CciStatus,v,want);
            if (v&cci_error(c)) return stop(c,"I2C bus error",cci(c),CciStatus,v,want);
            return !c->bad;
        }
        if (t>=us) return stop(c,late,cci(c),CciStatus,v,want);
        cam_hw_us(10);
    }
    return false;
}
static bool cci_queue(struct cam_state *c,unsigned q,const uint32_t *words,unsigned count,uint32_t want)
{
    poll(c,cci(c),cci_at(c,q,CciCount),~0u,0,0,"I2C queue is not empty");
    for (unsigned i=0;i<count;i++) wr(c,cci(c),cci_at(c,q,CciLoad),words[i]);
    wr(c,cci(c),cci_at(c,q,CciExec),rd(c,cci(c),cci_at(c,q,CciCount)));
    wr(c,cci(c),CciStart,1u<<(2*master(c)+q));
    return cci_wait(c,cci_done(c,want),100000,"I2C transfer timed out");
}
static bool cci_start(struct cam_state *c)
{
    if (!phase(c,"i2c-start",true)) return false;
    c->cci_version=rd(c,cci(c),CciVersion);
    if (!c->bad && (!c->cci_version || c->cci_version==~0u)) return stop(c,"I2C block does not answer",cci(c),CciVersion,c->cci_version,0);
    if (c->bad) return false;
    c->cci_open=true;
    wr(c,cci(c),CciReset,0x0f73f3f7);
    if (!cci_wait(c,CCI_RESET_DONE,100000,"I2C block reset timed out")) return false;
    wr(c,cci(c),CciMask,cci_error(c)|CCI_RESET_DONE|cci_halted(c)|cci_done(c,CCI_READ|CCI_WRITTEN|1u<<8));
    // The 100 kHz set of the stock tree and of Linux, made for 37.5 MHz. From the 19.2 MHz crystal the bus runs at about 51 kHz.
    wr(c,cci(c),cci_bus(c,CciScl),201u<<16|174);
    wr(c,cci(c),cci_bus(c,CciSda0),204u<<16|231);
    wr(c,cci(c),cci_bus(c,CciSda1),22u<<16|162);
    wr(c,cci(c),cci_bus(c,CciSda2),227);
    wr(c,cci(c),cci_bus(c,CciMisc),6u<<4|3);
    return !c->bad;
}
// Two bytes, high byte first.
static uint32_t sensor_read(struct cam_state *c,uint16_t reg)
{
    const uint32_t at[]={1u|slave(c)<<4, 9u|2u<<4|(uint32_t)(reg>>8)<<8|(uint32_t)(reg&255)<<16, 8u|1u<<8};
    const uint32_t get[]={1u|slave(c)<<4, 10u|2u<<4};
    if (!cci_queue(c,0,at,COUNT(at),CCI_WRITTEN) || !cci_queue(c,1,get,COUNT(get),CCI_READ)) return ~0u;
    if (!poll(c,cci(c),cci_bus(c,CciLevel),~0u,1,100,"I2C read length")) return ~0u;
    const uint32_t v=rd(c,cci(c),cci_bus(c,CciData));              // byte 0 is the address byte
    return c->bad ? ~0u : ((v>>8)&0xff)<<8|((v>>16)&0xff);
}
static bool read_id(struct cam_state *c)
{
    if (!phase(c,"sensor-id",false)) return false;
    const uint32_t scl=rd(c,CamTlmm,pin_reg(c,CamItemPinScl-CamItemPinMclk)+4)&1,sda=rd(c,CamTlmm,pin_reg(c,CamItemPinSda-CamItemPinMclk)+4)&1;
    c->bus=scl<<1|sda;
    const uint32_t id=sensor_read(c,id_reg(c));
    if (c->bad) return false;
    c->id=id;
    c->id_read=true;
    return id==id_want(c) || stop(c,"unexpected chip ID",cci(c),cci_bus(c,CciData),id,id_want(c));
}
static void cci_end(struct cam_state *c,bool trouble)
{
    if (trouble) {
        wr(c,cci(c),CciHalt,1u<<master(c));
        for (unsigned t=0;t<1000 && !c->bad && !(rd(c,cci(c),CciStatus)&cci_halted(c));t+=10) cam_hw_us(10);
    }
    wr(c,cci(c),CciReset,0x0f73f3f7);
    poll(c,cci(c),CciStatus,CCI_RESET_DONE,CCI_RESET_DONE,1000,"I2C block reset timed out");
    wr(c,cci(c),CciMask,0);
    wr(c,cci(c),CciClear,~0u);
    wr(c,cci(c),CciGlobalClear,1);
}

static bool step(struct cam_state *c,const struct cam_order *o,struct cam_step s)
{
    switch (s.what) {
    case ResetLow: return phase(c,"reset-low",false) && reset_drive(c,false);
    case ResetHigh: return phase(c,"reset-high",false) && reset_drive(c,true);
    case Rail: return phase(c,rail_text(c,s.arg,RailUp),false) && rail_on(c,s.arg,o->modes>>s.arg&1);
    case RailOff: return phase(c,rail_text(c,s.arg,RailDown),false) && rail_off(c,s.arg);
    case MclkPin: return phase(c,"mclk-pin",false) && pin_set(c,CamItemPinMclk,PIN_CFG(0,1,o->mclk_ma,0));
    case BusPins: return phase(c,"i2c-pins",false) && pin_set(c,CamItemPinSda,PIN_CFG(3,1,2,0)) && pin_set(c,CamItemPinScl,PIN_CFG(3,1,2,0));
    case MclkOn: return phase(c,"mclk-on",false) && clock_on(c,CamItemClkMclk-CamItemClkNoc);
    case MclkOff: return phase(c,"mclk-off",false) && clock_off(c,CamItemClkMclk-CamItemClkNoc);
    case Wait: cam_hw_ms(s.arg); return !c->bad;
    }
    return stop(c,"unknown step",CamWindows,0,s.what,0);
}
// What the cameras share besides the hardware: something that is not back, voting slots that are lost, the SMMU bank that is kept.
static struct {bool spent,parked; unsigned tcs_lost;} shared;
bool cam_locked(void) {return shared.spent;}
static void settle(struct cam_state *c)    // after one power-down step
{
    if (c->bad) c->down_faults++;
    c->bad=false;
}
#include "PongCameraRoute.h"
#include "PongCameraPipe.h"

static bool camera_up(struct cam_state *c)
{
    if (!phase(c,"gcc-axi",false)) return false;
    c->item[CamItemGccAxi].touched=true;
    set(c,CamGcc,GccAxi,c->item[CamItemGccAxi].before[0]|1u,1);
    cam_hw_us(10);
    if (!phase(c,"mxc",true) || !raise_mxc(c) || !phase(c,"titan-on",true)) return false;
    c->item[CamItemGdscClk].touched=true;
    set(c,CamCc,GdscClk,c->item[CamItemGdscClk].before[0]|1u,1);
    if (!titan_on(c) || !phase(c,"clock-sources",false)) return false;
    for (unsigned i=0;i<BaseRcgs;i++) if (!rcg_on(c,i,0)) return false;
    if (!phase(c,"clocks-on",false)) return false;
    for (unsigned i=0;i<BaseClocks;i++) if (CamItemClkNoc+i!=CamItemClkMclk && !clock_on(c,i)) return false;
    return true;
}
static bool sensor_up(struct cam_state *c,const struct cam_order *o)
{
    // The console empties once here and not between the rails: their spacing stays close to the source's.
    if (!phase(c,"sensor-power",true)) return false;
    for (const struct cam_step *s=o->up;s->what!=End;s++) if (!step(c,o,*s)) return false;
    return cci_start(c) && read_id(c);
}
static bool work(struct cam_state *c,const struct cam_order *o)
{
    const unsigned slots=c->op==CamOpFrame ? 1 : c->op==CamOpRing ? CAM_SLOTS : 0;
    struct cam_shot shot={0};
    // Memory and tables first, while nothing is switched on yet.
    if ((slots && !memory(c,slots)) || !camera_up(c)) return false;
    if (c->op<CamOpLook) return sensor_up(c,o);
    if (c->op==CamOpLook) return picture_clocks(c,false) && look(c);
    if (!pll_on(c) || !picture_clocks(c,true) || !phase(c,"versions",true) || !versions(c)) return false;
    if (c->op==CamOpPll) return true;
    if (!sensor_up(c,o) || !focus_on(c) || !sensor_setup(c,&shot) || !receiver_on(c)) return false;
    if (slots && !engine_on(c)) return false;
    if (!phy_on(c) || !sensor_stream(c)) return false;
    return slots ? capture(c,&shot,slots,slots==1 ? 1 : cam_get(c->sensor,CamFrames)) : measure_stream(c);
}

// ---- Down again. Every step runs even if one before it failed. ----
static bool same(const struct cam_state *c,unsigned item)
{
    const struct cam_item_state *s=&c->item[item];
    const uint32_t d=s->before[0]^s->now[0];
    switch (item) {
    case CamItemMxc: return !d;
    case CamItemGccAxi: case CamItemGdscClk: return !(d&1);
    case CamItemTitan: return !(d&GDSC_MASK);
    case CamItemPll0: return !(d&(PLL_OUT|PLL_RESET_N)) && !((s->before[1]^s->now[1])&7) && !((s->before[2]^s->now[2])&PLL_OUTPUTS);
    // Without the camera's power nothing of them is left. Only the power switch can be asked.
    case CamItemPhy: case CamItemCsid: case CamItemEngine: return c->item[CamItemTitan].end==CamRestored;
    case CamItemRoute: return !d && s->before[1]==s->now[1] && s->before[2]==s->now[2];
    case CamItemRailCore: case CamItemRailAnalog: case CamItemRailIo: case CamItemRailCustom: case CamItemRailFocus:
        return s->before[1]==s->now[1];                 // the vote's enable
    }
    if (item>=CamItemPinMclk) return !d && !((s->before[1]^s->now[1])&2);
    if (item>=CamItemClkNoc) return !(d&(CBCR_OFF|1u));
    return item>=CamItemRcgAhb && !d && !(s->now[1]&RCG_BUSY);
}
static bool undone(const struct cam_state *c,unsigned item) {return c->item[item].touched && c->item[item].end!=CamRestored;}
static bool wanted(const struct cam_state *c,struct cam_step s)
{
    switch (s.what) {
    case ResetLow: return undone(c,CamItemPinReset);
    case MclkOff: return undone(c,CamItemClkMclk);
    case RailOff: return undone(c,CamItemRailCore+s.arg);
    }
    return true;
}
static void lower(struct cam_state *c,const struct cam_order *o)
{
    picture_down(c);
    if (undone(c,CamItemRailFocus)) {                   // the motor first: it needs the bus and the sensor's I/O rail
        focus_off(c);
        phase(c,rail_text(c,RailFocus,RailDown),false);
        rail_off(c,RailFocus);
        settle(c);
    }
    if (c->cci_open) {
        c->cci_open=false;
        phase(c,"i2c-end",false);
        cci_end(c,c->up.why!=NULL);
        settle(c);
    }
    for (const struct cam_step *s=o->down;s->what!=End;s++) if (wanted(c,*s)) {step(c,o,*s);settle(c);}
    phase(c,"pins-back",false);
    for (unsigned i=0;i<PinCount;i++) if (undone(c,CamItemPinMclk+i)) {
        set(c,CamTlmm,pin_reg(c,i),c->item[CamItemPinMclk+i].before[0],~0u);
        if (CamItemPinMclk+i==CamItemPinReset) set(c,CamTlmm,pin_reg(c,i)+4,c->item[CamItemPinReset].before[1]&2,2);
        settle(c);
    }
    phase(c,"clocks-off",false);
    for (unsigned i=ClkCount;i--;)                      // the sensor's own clock went off in the list above
        if (CamItemClkNoc+i!=CamItemClkMclk && undone(c,CamItemClkNoc+i)) {clock_off(c,i);settle(c);}
    for (unsigned i=RcgCount;i--;) if (undone(c,CamItemRcgAhb+i)) {source(c,rcg_reg(c,i),c->item[CamItemRcgAhb+i].before[0]);settle(c);}
    if (undone(c,CamItemPll0)) {phase(c,"pll0-off",false);pll_off(c);settle(c);}
    phase(c,"titan-off",false);
    if (undone(c,CamItemTitan)) {titan_off(c);settle(c);}
    if (undone(c,CamItemGdscClk)) {set(c,CamCc,GdscClk,c->item[CamItemGdscClk].before[0],1);settle(c);}
    if (undone(c,CamItemGccAxi)) {set(c,CamGcc,GccAxi,c->item[CamItemGccAxi].before[0],1);settle(c);}
    // Last, and only without camera power: a write without a route would be a fault that the display driver sees, too.
    if (undone(c,CamItemRoute)) {
        phase(c,"smmu-route-off",false);
        if (poll(c,CamCc,Titan,GDSC_ON|1u,1,0,"camera power is still on, the SMMU route stays")) route(c,route_withdraw);
        settle(c);
    }
}
// Reads everything again. What cannot be read counts as lost.
static bool verify(struct cam_state *c)
{
    bool clean=true;
    phase(c,"check",false);
    for (unsigned n=0;n<CamItems;n++) {
        struct cam_item_state *s=&c->item[n];
        if (!s->touched || s->end==CamRestored || s->end==CamRaised) continue;
        if (n>=CamItemPinMclk) {
            s->now[0]=rd(c,CamTlmm,pin_reg(c,n-CamItemPinMclk));
            s->now[1]=rd(c,CamTlmm,pin_reg(c,n-CamItemPinMclk)+4);
        } else if (n>=CamItemRailCore) look_rail(c,n-CamItemRailCore,false);
        else if (n>=CamItemClkNoc) s->now[0]=rd(c,CamCc,clk_reg_of(c,n-CamItemClkNoc));
        else if (n>=CamItemRcgAhb) {
            s->now[0]=rd(c,CamCc,rcg_reg(c,n-CamItemRcgAhb)+4);
            s->now[1]=rd(c,CamCc,rcg_reg(c,n-CamItemRcgAhb));
        } else if (n==CamItemRoute) route_note(c);
        else if (n==CamItemPll0) pll_look(c,false);
        else if (n>=CamItemPhy) ;                       // see same()
        else if (n==CamItemTitan) s->now[0]=rd(c,CamCc,Titan);
        else if (n==CamItemGdscClk) s->now[0]=rd(c,CamCc,GdscClk);
        else if (n==CamItemGccAxi) s->now[0]=rd(c,CamGcc,GccAxi);
        else s->now[0]=vote_read(c,CamVoteMxc,0);
        // An MXC vote that never left, because its slot was refused, is simply still the old one.
        s->end=c->bad ? CamLost : same(c,n) ? CamRestored : n==CamItemMxc && s->now[0]==c->mxc_target ? CamRaised : CamLost;
        clean&=s->end!=CamLost;
        settle(c);
    }
    return clean;
}
static void power_down(struct cam_state *c,const struct cam_order *o)
{
    c->lowering=true;
    c->bad=false;
    bool clean=false;
    // A second pass repeats only what the check found missing.
    for (c->down_passes=0;c->down_passes<2 && !clean;c->down_passes++) {
        lower(c,o);
        clean=verify(c);
    }
    c->spent|=!clean || c->tcs_lost;
    c->lowering=false;
}

static const char *const op_names[CamOps]={"none","look at bus clocks, command db and pins","look at the camera clock block","read the votes",
    "chip ID, Linux order","chip ID, stock order","look at the picture path","PLL0 on and off","sensor stream, counted only","one frame","stream of frames"};
bool cam_op_known(unsigned op) {return op && op<CamOps;}
const char *cam_op_name(unsigned op) {return op<CamOps ? op_names[op] : "?";}

int cam_run(struct cam_state *c,unsigned op)
{
    if (!cam_op_known(op) || c->sensor>=CamSensors) return EINVAL;
    if (c->spent || shared.spent) return ENXIO;                 // something was not put back, by any of them: reboot first
    // Each operation adds one new kind of access and needs the ones before it. The other power order (5) leads nowhere.
    unsigned need=((1u<<op)-1)&~1u;
    if (op>=CamOpIdLinux) need&=op>=CamOpLook ? ~(1u<<CamOpIdStock) : 1u<<CamOpBus|1u<<CamOpClocks|1u<<CamOpVotes;
    if ((c->passed&need)!=need) return EAGAIN;
    // The first frame in memory is a test pattern: known data, whatever the light.
    if (op==CamOpFrame && !cam_get(c->sensor,CamPattern) && !(c->passed&1u<<CamOpFrame)) return EAGAIN;
    const struct cam_order order=power_order(c->sensor,op==CamOpIdStock),*o=&order;
    c->op=op;
    c->bad=c->lowering=c->id_read=c->cci_open=false;
    c->up=c->down=(struct cam_stop){0};
    c->down_faults=c->down_passes=0;
    c->id=c->bus=c->cci_status=c->focus=0;
    c->shape=cam_shape(c->sensor);
    c->tcs_lost=shared.tcs_lost;
    if (op>=CamOpLook) c->pipe=(struct cam_pipe){.parked=shared.parked};
    __atomic_store_n(&stream_stop,0,__ATOMIC_RELEASE);
    for (unsigned i=0;i<CamItems;i++) {c->item[i].touched=false;c->item[i].end=CamUntouched;}
    c->running=true;
    bool ok=phase(c,"start",false) && (cam_hw_open() || stop(c,"cannot map the registers",CamWindows,0,0,0));
    // A power-up looks at everything again first: that is the state it has to restore.
    if (ok && (op==CamOpBus || op>=CamOpIdLinux)) ok=survey_bus(c);
    if (ok && (op==CamOpClocks || op>=CamOpIdLinux)) ok=survey_clocks(c);
    if (ok && op>=CamOpLook) ok=survey_pipe(c);
    if (ok && (op==CamOpVotes || op>=CamOpIdLinux)) ok=survey_votes(c);
    if (ok && op>=CamOpIdLinux) {
        ok=work(c,o);
        power_down(c,o);
        ok&=!c->spent && !(op>=CamOpLook && c->down_faults);
        if (op>=CamOpFrame) measure(c);
    } else c->spent|=c->tcs_lost!=0;
    shared.spent|=c->spent;
    shared.tcs_lost|=c->tcs_lost;
    if (op>=CamOpLook) shared.parked=c->pipe.parked;
    if (ok) c->passed|=1u<<op;
    else c->passed&=~(1u<<op);
    c->phase="done";
    cam_hw_say(ok ? "done" : "stopped",false);
    c->running=false;
    return ok ? 0 : EIO;
}

// ---- Text ----
static size_t add(char *text,size_t size,size_t at,const char *format,...) __attribute__((format(printf,4,5)));
static size_t add(char *text,size_t size,size_t at,const char *format,...)
{
    if (at>=size) return size;
    va_list args;
    va_start(args,format);
    const int n=vsnprintf(text+at,size-at,format,args);
    va_end(args);
    return n<0 ? at : at+(size_t)n<size ? at+(size_t)n : size-1;
}
static size_t add_stop(char *text,size_t size,size_t at,const char *label,const struct cam_stop *s)
{
    if (!s->why) return at;
    at=add(text,size,at,"; %s phase=%s: %s",label,s->phase ? s->phase : "?",s->why);
    if (s->window<CamWindows) at=add(text,size,at," (%s+%x got=%x want=%x)",cam_window_name[s->window],s->reg,s->got,s->want);
    return at;
}
static size_t add_picture(const struct cam_state *c,char *text,size_t size,size_t at)
{
    const struct cam_pipe *p=&c->pipe;
    if (p->csid_version) at=add(text,size,at,"; receiver=%08x write-engine=%08x",p->csid_version,p->ife_version);
    if (c->op==CamOpLook && p->slot && !c->up.why) at=add(text,size,at,"; smmu group %u and bank %u are free",p->slot,p->bank);
    if (p->pll_run[0]&PLL_LOCKED) at=add(text,size,at,"; PLL0 locked in %u us",p->pll_us);
    if (p->window_ms) at=add(text,size,at,"; %u packets in %u ms, ecc=%x crc=%x, line=%u bytes type=%02x",p->packets,p->window_ms,p->ecc,p->crc,
                             line_header(c)&0xffff,line_header(c)>>16&0x3f);
    if (is_main(c) && p->rx_irq&RX_TROUBLE) at=add(text,size,at,", RECEIVER TROUBLE %x",p->rx_irq&RX_TROUBLE);
    if (c->focus) at=add(text,size,at,"; focus motor at %u",c->focus);
    if (c->op<CamOpFrame) return at;
    at=add(text,size,at,"; frames=%u",p->frames);
    if (p->frames>1 && p->last_ns>p->first_ns) {
        const uint64_t rate=(uint64_t)(p->frames-1)*10000000000ull/(p->last_ns-p->first_ns);
        at=add(text,size,at," at %u.%u/s",(unsigned)(rate/10),(unsigned)(rate%10));
    }
    at=add(text,size,at," partial=%u not-kept=%u unreported=%u",p->partial,p->reused,p->no_done);
    if (p->leaves) at=add(text,size,at,"; last frame: %u of %u pieces, mean G=%u %c=%u %c=%u G=%u, %u of %u lines repeat",p->leaves,c->shape.pieces,
                          p->mean[0],c->shape.bayer ? 'B' : 'R',p->mean[1],c->shape.bayer ? 'R' : 'B',p->mean[2],p->mean[3],p->same_rows,c->shape.shown-2);
    if (p->faults) at=add(text,size,at,"; SMMU REFUSED %u: status=%x address=%x",p->faults,p->fault_status,p->fault_address);
    if (p->global_fault) at=add(text,size,at,"; SMMU GLOBAL FAULT %x",p->global_fault);
    return at;
}
size_t cam_summary(const struct cam_state *c,char *text,size_t size)
{
    size_t at=add(text,size,0,"%sop=%u (%s) result=%s passed=%x",cam_who(c->sensor),c->op,cam_op_name(c->op),!c->op ? "none" : c->up.why ? "STOPPED" : c->spent ? "NOT ALL PUT BACK" : c->op>=CamOpLook && c->down_faults ? "TROUBLE ON THE WAY DOWN" : "ok",c->passed);
    if (c->id_read) at=add(text,size,at," chip-id=%04x",c->id);
    if (c->id_read && c->id==id_want(c)) at=add(text,size,at," (%s)",chip_name(c));
    if (c->op>=CamOpLook) at=add_picture(c,text,size,at);
    at=add_stop(text,size,at,"stopped at",&c->up);
    if (c->op>=CamOpIdLinux) {
        unsigned touched=0,back=0,raised=0;
        for (unsigned i=0;i<CamItems;i++) {
            touched+=c->item[i].touched;
            back+=c->item[i].end==CamRestored;
            raised+=c->item[i].end==CamRaised;
        }
        at=add(text,size,at,"; power-down %s: %u of %u back, %u raised until reboot, %u faults",
               back+raised==touched && !c->tcs_lost ? "clean" : "INCOMPLETE",back,touched,raised,c->down_faults);
        for (unsigned i=0;i<CamItems;i++) if (c->item[i].end==CamLost) at=add(text,size,at,"; NOT BACK: %s",item_name(c,i));
        at=add_stop(text,size,at,"first power-down trouble at",&c->down);
    }
    if (c->tcs_lost) at=add(text,size,at,"; voting slots kept busy=%x",c->tcs_lost);
    if (c->spent || shared.spent) at=add(text,size,at,"; LOCKED until reboot%s",c->spent ? "" : " (by another camera)");
    return at;
}
static size_t add_words(char *text,size_t size,size_t at,const char *label,const uint32_t *w,unsigned n)
{
    at=add(text,size,at,"%s",label);
    for (unsigned i=0;i<n;i++) at=add(text,size,at," %x",w[i]);
    return add(text,size,at,"\n");
}
static size_t detail_picture(const struct cam_state *c,char *text,size_t size,size_t at)
{
    const struct cam_pipe *p=&c->pipe;
    at=add_words(text,size,at,"pll0 before ",p->pll_before,CAM_PLL_WORDS);
    if (p->pll_run[0]) {
        at=add_words(text,size,at,"pll0 running",p->pll_run,CAM_PLL_WORDS);
        at=add(text,size,at,"pll0 words that read back differently: running=%x afterwards=%x\n",p->pll_set,p->pll_back);
    }
    if (p->looked) for (unsigned i=0;i<CAM_LOOK;i++) {
        if (!i || looks[i].window!=looks[i-1].window) at=add(text,size,at,"%s%s",i ? "\n" : "",cam_window_name[look_window(c,i)]);
        at=add(text,size,at," %s=%x",looks[i].name,p->look[i]);
    }
    if (p->looked) at=add(text,size,at,"\n");
    if (p->sensor_writes) at=add(text,size,at,"sensor writes=%u says %ux%u order=%u frame-counter %u to %u\n",p->sensor_writes,p->sensor_size[0],
                                 p->sensor_size[1],p->sensor_order,p->sensor_frame[0],p->sensor_frame[1]);
    if (p->phy_version) at=add(text,size,at,"%s version=%08x\n",phy_text(c,PhyName),p->phy_version);
    if (p->rx_irq || (is_main(c) && p->phy_version)) {      // also when nothing arrived: then the trios are what counts
        at=add(text,size,at,"%s status",phy_text(c,PhyName));
        at=add_words(text,size,at,"",p->phy_status,COUNT(p->phy_status));
        if (is_main(c)) at=add(text,size,at,"trios after the start=%x %x %x, last=%x %x %x, c-phy header=%x capture=%x\n",p->trio[0],p->trio[1],p->trio[2],
                               p->trio[3],p->trio[4],p->trio[5],p->cphy_header,p->capture);
        at=add(text,size,at,"receiver irq=%x long-packet=%x short-packet=%x\n",p->rx_irq,p->long_packet,p->short_packet);
    }
    if (c->op>=CamOpFrame) at=add(text,size,at,"smmu group=%u bank=%u tables=%llx\nengine done=%x path=%x violation=%x overflow=%x image=%x last address=%x\n",
        p->slot,p->bank,(unsigned long long)p->tables,p->buf_done,p->rdi_irq,p->violation[0],p->violation[1],p->violation[2],p->engine_at);
    return at;
}
size_t cam_detail(const struct cam_state *c,char *text,size_t size)
{
    static const char *const ends[]={"-","back","RAISED until reboot","NOT BACK"};
    size_t at=add(text,size,0,"gcc ahb=%08x xo=%08x\nrsc version=%x caps=%08x\n",c->gcc_ahb,c->gcc_xo,c->rsc_version,c->rsc_caps);
    at=add(text,size,at,"cmd-db mxc=%x mmcx=%x",c->address[0],c->address[1]);
    for (unsigned i=0;i<rails(c);i++) at=add(text,size,at," %s=%x",rail_text(c,i,RailName),c->address[CamVoteCore+i]);
    at=add(text,size,at,"\n");
    for (unsigned v=0;v<2;v++) {
        at=add(text,size,at,"%s levels",v ? "mmcx" : "mxc");
        for (unsigned n=0;n<c->levels[v];n++) at=add(text,size,at," %u",c->level[v][n]);
        at=add(text,size,at,"\n");
    }
    at=add(text,size,at,"mxc target index=%u, mmcx vote index=%u (read only)\n",c->mxc_target,c->mmcx);
    at=add(text,size,at,"cci version=%x status=%x bus(scl,sda)=%u%u\n",c->cci_version,c->cci_status,c->bus>>1,c->bus&1);
    if (c->op>=CamOpLook) at=detail_picture(c,text,size,at);
    for (unsigned i=0;i<CamItems;i++) {
        const struct cam_item_state *s=&c->item[i];
        if (!s->known) continue;
        const char *end=ends[s->end<=CamLost ? s->end : 0];
        if (i>=CamItemRailCore && i<=CamItemRailFocus)
            at=add(text,size,at,"%-18s before %u mV on=%u mode=%u, last %u mV on=%u mode=%u, %s\n",item_name(c,i),
                   s->before[0],s->before[1],s->before[2],s->now[0],s->now[1],s->now[2],end);
        else at=add(text,size,at,"%-18s before %08x %08x, last %08x %08x, %s\n",item_name(c,i),s->before[0],s->before[1],s->now[0],s->now[1],end);
    }
    return at;
}
