/* SPDX-License-Identifier: BSD-2-Clause-Patent AND GPL-2.0-only
 * The host role of the phone's USB port: a keyboard, a mouse or a stick on an adapter. Included by PongUsb.cpp inside namespace PongUsb.
 *
 * The code is Chengdong-Yu/UniXNU-pong's (93c2abb, drivers/PongUsb): the functions between the two lines below are PongUsbCdc.cpp's as they
 * are, the PHY is PongHostPhy.h, the controller PongUsbHost.cpp on Apple's AppleUSBXHCI, the connector PongUsbUcsi.cpp, which asks the
 * charger firmware. hostRole() at the end is the part of their worker() that changes roles.
 *
 * Off unless the boot arguments pong_usb_host=1 and pong-active=1 are there. With them nothing changes either before kern.pong_usb_host is
 * set, see Adsp/PongUsbRole.c. Device mode stays the default, because the console and the internet run over it:
 *  - Our device mode goes on while nothing is plugged in. Theirs stops on a detach.
 *  - What can fail without touching the controller (memory map, repeater, clocks) comes before device mode is stopped.
 *  - Whatever fails later goes back to device mode, and so do the switch, a time limit and 30 seconds without any device: two phones, or a
 *    computer that let us be the host. There is no second attempt before the connector or the switch changes.
 *  - The interrupt line belongs to the host controller, so device mode polls for as long as the boot arguments are there.
 *
 * Nobody here switches the 5 V. The charger firmware does that by itself when it sees a device on the connector; this code only reads who
 * supplies (docs/upstream-parts.md). No UCSI command that changes a role is ever sent.
 */
extern "C" bool pong_usb_host_start(bool vbusSource);
extern "C" bool pong_usb_host_root_awake(void);
extern "C" bool pong_usb_host_stop(void);
extern "C" unsigned long pong_usb_host_power_state(void);
extern "C" uint32_t pong_usb_host_irq_count(void);
extern "C" void pong_usb_host_irq_mask_counts(uint32_t &, uint32_t &);
extern "C" void pong_usb_host_poll_diagnostics(void);
extern "C" IOReturn pong_usb_host_run_action(IOWorkLoop::Action,void *);
extern "C" bool arm_vm_excluded_range(pmap_paddr_t, pmap_paddr_t *, pmap_paddr_t *);
extern "C" bool arm_vm_outside_range(unsigned int, pmap_paddr_t *, pmap_paddr_t *);
// Theirs guards the choice of a free stream slot and context bank. Ours changes nothing but the slot and the bank that USB has already, see
// installIdentity().
static bool pong_smmu_lease_lock() { return true; }
static void pong_smmu_lease_unlock() {}
#include "PongUsbIdentityDma.h"
#include "PongHostPhy.h"
static PongUsbNative::IdentityDma identity;
static bool hostEventTraceEnabled;
static uint32_t deviceUserControl, deviceUserControl1, deviceUserControl3, deviceBusCfg0;
static bool hostUserControlInstalled;

// ---- PongUsbCdc.cpp ----------------------------------------------------------------------------------------
static uint32_t pongHostQuirksMask() {
 uint32_t q=0x0eu;
 PE_parse_boot_argn("pong_usb_host_quirks",&q,sizeof(q));
 return q;
}
static bool prepareHostDma() {
 struct Range {pmap_paddr_t start,end;};
 Range ranges[256];
 unsigned count=0;
 uint64_t total=0;
 bool consoleMapped=false;
 auto append=[&](pmap_paddr_t start,pmap_paddr_t end) {
  if(end<=start || count==sizeof(ranges)/sizeof(ranges[0]))return false;
  if(start<physical+kDmaBytes && physical<end) {
   if(start>physical || end<physical+kDmaBytes)return false;
   consoleMapped=true;
  }
  ranges[count++]={start,end};
  total+=end-start;
  return true;
 };
 pmap_paddr_t cursor=gPhysBase, limit=gPhysBase+gPhysSize, start, end;
 if(!cursor || limit<=cursor)return false;
 while(cursor<limit && arm_vm_excluded_range(cursor,&start,&end) && start<limit) {
  if(end<=cursor || (start>cursor && !append(cursor,start)))return false;
  cursor=end;
 }
 if(cursor<limit && !append(cursor,limit))return false;
 for(unsigned index=0;arm_vm_outside_range(index,&start,&end);++index)
  if(!append(start,end))return false;
 if(!consoleMapped && !append(physical,physical+kDmaBytes))return false;
 if(identity.make(ranges,count,total))return true;
 identity.releaseUnpublished();
 return false;
}

static bool setCoreRole(unsigned role) {
 constexpr uint32_t phyPolicy=DWC3_GUSB2PHYCFG_SUSPHY|DWC3_GUSB2PHYCFG_ENBLSLPM;
 const uint32_t previousPhy=core.r(DWC3_GUSB2PHYCFG(0));
 core.w(DWC3_GUSB2PHYCFG(0),previousPhy&~phyPolicy);
 core.w(DWC3_GUSB3PIPECTL(0),core.r(DWC3_GUSB3PIPECTL(0))&~(DWC3_GUSB3PIPECTL_SUSPENDENABLE|DWC3_GUSB3PIPECTL_UX_EXIT_PX));
 const uint32_t previous=core.r(DWC3_GCTL);
 const uint32_t signature=core.r(DWC3_GSNPSID)&DWC3_GSNPSID_MASK;
 const bool usb31=signature==DWC3_GSNPSID_DWC_USB31 || signature==DWC3_GSNPSID_DWC_USB31_3331;
 const uint32_t revision=usb31?core.r(DWC3_VER_NUMBER):0;
 if(DWC3_GCTL_PRTCAP(previous)!=role && (signature==DWC3_GSNPSID_DWC_USB3 ||
    (usb31 && revision && revision<DWC31_REVISION_190A))) {
  core.w(DWC3_GCTL,previous|DWC3_GCTL_CORESOFTRESET);
  core.w(DWC3_GUSB2PHYCFG(0),core.r(DWC3_GUSB2PHYCFG(0))|DWC3_GUSB2PHYCFG_PHYSOFTRST);
  IOSleep(50);
  core.w(DWC3_GUSB2PHYCFG(0),core.r(DWC3_GUSB2PHYCFG(0))&~DWC3_GUSB2PHYCFG_PHYSOFTRST);
  IOSleep(50);
  core.w(DWC3_GCTL,core.r(DWC3_GCTL)&~DWC3_GCTL_CORESOFTRESET);
 }
 if(role==DWC3_GCTL_PRTCAP_HOST) {
  const uint32_t q=pongHostQuirksMask();
  deviceUserControl=core.r(DWC3_GUCTL);
  deviceUserControl1=core.r(DWC3_GUCTL1);
  deviceUserControl3=core.r(DWC3_GUCTL3);
  deviceBusCfg0=core.r(DWC3_GSBUSCFG0);
  uint32_t hostControl=deviceUserControl;
  uint32_t hostControl1=deviceUserControl1;
  uint32_t hostControl3=deviceUserControl3;
  uint32_t hostGctl=core.r(DWC3_GCTL);
  if(q&(1u<<1))hostGctl|=DWC3_GCTL_DSBLCLKGTNG;
  if(q&(1u<<2)) {
   hostControl1|=DWC3_GUCTL1_HOST_L1_SUSPEND_THRESHOLD|DWC3_GUCTL1_PARKMODE_DISABLE_SS|DWC3_GUCTL1_PARKMODE_DISABLE_HS;
   if(usb31 && revision>=DWC31_REVISION_170A) {
    hostControl1=(hostControl1&~DWC3_GUCTL1_INTER_PACKET_GAP_MASK)|DWC3_GUCTL1_INTER_PACKET_GAP_1;
    hostControl3&=~DWC3_GUCTL3_USB20_RETRY_DISABLE;
   }
  }
  if(q&(1u<<3))hostControl|=DWC3_GUCTL_SPRSCTRLTRANSEN;
  if(q&(1u<<4))hostControl3|=DWC3_GUCTL3_USB20_RETRY_DISABLE;
  if(q&(1u<<6))core.w(DWC3_GFLADJ,(core.r(DWC3_GFLADJ)&~0x3fu)|0x20u|(1u<<7));
  if(q&(1u<<10)) {
   hostGctl|=DWC3_GCTL_U2RSTECN;
   hostControl1|=DWC3_GUCTL1_TX_IPGAP_LINECHECK_DIS|DWC3_GUCTL1_RESUME_OPMODE_HS_HOST;
  }
  if(q&(1u<<11))core.w(DWC3_GSBUSCFG0,deviceBusCfg0&0x0000ffffu);
  if(!(q&(1u<<13)))core.w(DWC3_LLUCTL,core.r(DWC3_LLUCTL)|DWC3_LLUCTL_FORCE_GEN1);
  else core.w(DWC3_LLUCTL,core.r(DWC3_LLUCTL)&~DWC3_LLUCTL_FORCE_GEN1);
  core.w(DWC3_GCTL,hostGctl);
  core.w(DWC3_GUCTL,hostControl);
  core.w(DWC3_GUCTL1,hostControl1);
  core.w(DWC3_GUCTL3,hostControl3);
  if(q&(1u<<12)) {
   core.w(DWC3_GUSB2PHYCFG(0),core.r(DWC3_GUSB2PHYCFG(0))|DWC3_GUSB2PHYCFG_PHYSOFTRST);
   IOSleep(10);
   core.w(DWC3_GUSB2PHYCFG(0),core.r(DWC3_GUSB2PHYCFG(0))&~DWC3_GUSB2PHYCFG_PHYSOFTRST);
  }
  const uint32_t hostPhy=core.r(DWC3_GUSB2PHYCFG(0))&~phyPolicy;
  core.w(DWC3_GUSB2PHYCFG(0),hostPhy);
  hostUserControlInstalled=true;
  IOLog("Pong USB host: Synopsys rev=%#x quirks=%#x PHY=%#x GUCTL=%#x GUCTL1=%#x GUCTL3=%#x GSBUSCFG0=%#x LLUCTL=%#x\n",
        revision,q,core.r(DWC3_GUSB2PHYCFG(0)),core.r(DWC3_GUCTL),core.r(DWC3_GUCTL1),core.r(DWC3_GUCTL3),core.r(DWC3_GSBUSCFG0),core.r(DWC3_LLUCTL));
 } else if(hostUserControlInstalled) {
  core.w(DWC3_GUCTL,deviceUserControl);
  core.w(DWC3_GUCTL1,deviceUserControl1);
  core.w(DWC3_GUCTL3,deviceUserControl3);
  core.w(DWC3_GSBUSCFG0,deviceBusCfg0);
  core.w(DWC3_LLUCTL,core.r(DWC3_LLUCTL)&~DWC3_LLUCTL_FORCE_GEN1);
  hostUserControlInstalled=false;
 }
 const uint32_t current=core.r(DWC3_GCTL);
 core.w(DWC3_GCTL,(current&~DWC3_GCTL_PRTCAPDIR(3)) |
                  DWC3_GCTL_PRTCAPDIR(role)|DWC3_GCTL_DSBLCLKGTNG);
 return DWC3_GCTL_PRTCAP(core.r(DWC3_GCTL))==role;
}

static bool stopHost() {
 if(!pong_usb_host_stop())return false;
 const unsigned capabilities=core.r(0)&0xff;
 if(capabilities<0x20 || (capabilities&3))return false;
 if(!wait(capabilities+4,1u<<11,0,250))return false;
 const auto command=core.r(capabilities);
 if(command&5u)core.w(capabilities,command&~5u);
 return wait(capabilities+4,1u,1u,250);
}

struct HostStatus {
 uint32_t command,status,ports[4],smmuFault,irqCount;
 unsigned long power;
 uint64_t tracedTable,tracedDequeue;
 unsigned tracedEvents;
 uint64_t sampledDescriptor;
 uint64_t resumeEndpoint;
 uint64_t resumeDequeue;
 uint64_t resumeStarted;
 unsigned resumeSlot;
 unsigned resumeAttempts;
 unsigned phyLossReports;
 uint32_t connectedUsb2,connectedUsb3;
 uint8_t repeaterDevice,repeaterLink;
 bool repeaterObserved;
};

static uint64_t hostRegister64(unsigned offset) {
 const uint64_t low=core.r(offset);
 return low | (uint64_t(core.r(offset+4))<<32);
}

static uint64_t hostDma64(uint64_t address) {
 return uint64_t(ml_phys_read_word_64(address)) |
        (uint64_t(ml_phys_read_word_64(address+4))<<32);
}

static void traceHostEvents(HostStatus &status,unsigned interrupter) {
 constexpr unsigned TrbBytes=16, MaxEvents=32;
 if(status.tracedEvents>=MaxEvents || (core.r(interrupter+8)&0xffffu)!=1)return;
 const uint64_t table=hostRegister64(interrupter+0x10)&~63ull;
 const uint64_t dequeue=hostRegister64(interrupter+0x18)&~15ull;
 if(!identity.mapsAddress(table) || !identity.mapsAddress(dequeue) ||
    (table==status.tracedTable && dequeue==status.tracedDequeue))return;
 const uint64_t base=hostDma64(table);
 const unsigned entries=ml_phys_read_word_64(table+8)&0xffffu;
 if(!entries || entries>4096 || (base&63u) || !identity.mapsAddress(base))return;
 const uint64_t end=base+entries*TrbBytes;
 if(dequeue<base || dequeue>=end)return;
 uint64_t cursor=table==status.tracedTable ? status.tracedDequeue : base;
 if(cursor<base || cursor>=end)return;
 while(cursor!=dequeue && status.tracedEvents<MaxEvents) {
  if(!identity.mapsAddress(cursor))break;
  const uint32_t result=ml_phys_read_word_64(cursor+8);
  const uint32_t control=ml_phys_read_word_64(cursor+12);
  const unsigned type=(control>>10)&63u;
  if(type<32)break;
  const uint64_t parameter=hostDma64(cursor);
  IOLog("Pong USB host event: index=%llu type=%u code=%u slot=%u endpoint=%u residue=%u parameter=%#llx flags=%#x\n",
        (cursor-base)/TrbBytes,type,result>>24,control>>24,(control>>16)&31u,result&0xffffffu,
        parameter,control&0x3ff);
  if((type==33 || (type==32 && (control>>16)==0x101 && !(control&4u))) &&
     !(parameter&15u) && identity.mapsAddress(parameter)) {
   const uint32_t trb=ml_phys_read_word_64(parameter+12);
   IOLog("Pong USB host source TRB: type=%u flags=%#x status=%#x dma_mapped=%u\n",
         (trb>>10)&63u,trb&0x3ff,ml_phys_read_word_64(parameter+8),
         unsigned(identity.mapsAddress(hostDma64(parameter))));
  }
  ++status.tracedEvents;
  cursor+=TrbBytes;
  if(cursor==end)cursor=base;
 }
 status.tracedTable=table;
 status.tracedDequeue=dequeue;
}

struct HostControlResume {
 unsigned portRegister;
 unsigned doorbell;
 uint64_t slotEntry;
 uint64_t endpoint;
 uint64_t dequeue;
 bool finish;
};

static IOReturn resumeHostControl(OSObject *,void *context,void *,void *,void *) {
 constexpr uint32_t ConnectedEnabled=3, PortReset=1u<<4, Power=1u<<9;
 constexpr uint32_t LinkMask=15u<<5, U3=3u<<5, Resume=15u<<5, LinkStrobe=1u<<16;
 constexpr uint32_t Preserve=(1u<<0)|(1u<<3)|Power|(15u<<10)|(3u<<14)|(7u<<25)|(1u<<30);
 constexpr uint32_t Check=ConnectedEnabled|PortReset|Power;
 constexpr uint32_t Ready=ConnectedEnabled|Power;
 const auto &request=*static_cast<const HostControlResume *>(context);
 uint32_t port=core.r(request.portRegister);
 const auto speed=(port>>10)&15u;
 if(pong_usb_host_power_state()!=3 || (port&Check)!=Ready || !speed || speed>3)
  return kIOReturnNotReady;
 const unsigned stride=(core.r(0x10)&4u)?64:32;
 const bool pending=request.slotEntry && identity.mapsAddress(request.slotEntry+7) &&
                    (hostDma64(request.slotEntry)&~63ull)+stride==request.endpoint &&
                    identity.mapsAddress(request.endpoint+15) &&
                    (ml_phys_read_word_64(request.endpoint)&7u)==1 &&
                    hostDma64(request.endpoint+8)==request.dequeue;
 if(!request.finish) {
  if(!pending || (port&LinkMask)!=U3)return kIOReturnNotReady;
  core.w(request.portRegister,(port&Preserve)|LinkStrobe|Resume);
  return (core.r(request.portRegister)&LinkMask)==Resume ? kIOReturnSuccess : kIOReturnNotReady;
 }
 if((port&LinkMask)==Resume)core.w(request.portRegister,(port&Preserve)|LinkStrobe);
 if((core.r(request.portRegister)&(Check|LinkMask))!=Ready)return kIOReturnNotReady;
 if(pending && (ml_phys_read_word_64(request.endpoint)&7u)==1 &&
    hostDma64(request.endpoint+8)==request.dequeue) {
  __asm__ volatile("dsb oshst" ::: "memory");
  core.w(request.doorbell,1);
 }
 return kIOReturnSuccess;
}

static bool hostControlTrb(uint64_t &address,unsigned &cycle,unsigned type) {
 for(unsigned link=0;link<4;++link) {
  if(!identity.mapsAddress(address+15))return false;
  const uint32_t flags=ml_phys_read_word_64(address+12);
  if((flags&1u)!=cycle)return false;
  const unsigned kind=(flags>>10)&63u;
  if(kind!=6)return kind==type;
  address=hostDma64(address)&~15ull;
  cycle^=(flags>>1)&1u;
 }
 return false;
}

static bool hostControlSetup(uint64_t dequeue,uint64_t &descriptor) {
 uint64_t setup=dequeue&~15ull;
 unsigned cycle=dequeue&1u;
 if(!hostControlTrb(setup,cycle,2))return false;
 const bool hasData=((ml_phys_read_word_64(setup+12)>>16)&3u)!=0;
 descriptor=hostDma64(setup);
 uint64_t next=setup+16;
 if(hasData) {
  if(!hostControlTrb(next,cycle,3) || !identity.mapsAddress(hostDma64(next)))return false;
  next+=16;
 }
 return hostControlTrb(next,cycle,4);
}

static void sampleHostControl(HostStatus &status,unsigned capabilities,uint64_t deviceContexts) {
 if((status.ports[0]&3u)!=3u) {
  status.sampledDescriptor=status.resumeEndpoint=status.resumeDequeue=status.resumeStarted=0;
  status.resumeAttempts=0;
  return;
 }
 const uint64_t table=deviceContexts&~63ull;
 const unsigned stride=(core.r(0x10)&4u)?64:32;
 const unsigned doorbells=core.r(0x14)&~3u;
 if(doorbells<capabilities || doorbells>=0x8000)return;
 const uint64_t now=phyNow();
 if(status.resumeStarted) {
  if(now-status.resumeStarted<20)return;
  HostControlResume request{capabilities+0x400,doorbells+4*status.resumeSlot,
     table?table+8*status.resumeSlot:0,status.resumeEndpoint,status.resumeDequeue,true};
  const auto result=pong_usb_host_run_action(resumeHostControl,&request);
  if(result==kIOReturnNotReady && now-status.resumeStarted<60)return;
  if(hostEventTraceEnabled)IOLog("Pong USB EP0 resume: slot=%u result=%#x PORTSC=%#x\n",
                                status.resumeSlot,result,core.r(request.portRegister));
  if(result==kIOReturnSuccess)status.resumeAttempts=2;
  status.resumeStarted=0;
  return;
 }
 const unsigned link=(status.ports[0]>>5)&15u;
 if((link!=3u && !hostEventTraceEnabled) || !table)return;
 const unsigned slots=core.r(capabilities+0x38)&255u;
 for(unsigned id=1;id<=slots && doorbells+4*id<0x8000;++id) {
  const uint64_t entry=table+8*id;
  if(!identity.mapsAddress(entry+7))break;
  const uint64_t slot=hostDma64(entry)&~63ull;
  const uint64_t endpoint=slot+stride;
  if(!slot || !identity.mapsAddress(slot) || !identity.mapsAddress(endpoint+15) ||
     ((ml_phys_read_word_64(slot+4)>>16)&0xffu)!=1 || (ml_phys_read_word_64(endpoint)&7u)!=1)continue;
  const uint64_t dequeue=hostDma64(endpoint+8);
  uint64_t descriptor;
  if(!hostControlSetup(dequeue,descriptor))continue;
  if(hostEventTraceEnabled && (descriptor&0xffffu)==0x0680u && status.sampledDescriptor!=descriptor) {
   IOLog("Pong USB EP0 GET_DESCRIPTOR: slot=%u PLS=%u type=%#x index=%u lang=%#x bytes=%u\n",
         id,link,unsigned((descriptor>>24)&255),unsigned((descriptor>>16)&255),
         unsigned((descriptor>>32)&0xffff),unsigned(descriptor>>48));
   status.sampledDescriptor=descriptor;
  }
  if(link!=3u)continue;
  const bool sameTransfer=status.resumeEndpoint==endpoint && status.resumeDequeue==dequeue;
  if(sameTransfer && status.resumeAttempts>=2)continue;
  HostControlResume request{capabilities+0x400,doorbells+4*id,entry,endpoint,dequeue,false};
  if(pong_usb_host_run_action(resumeHostControl,&request)!=kIOReturnSuccess)return;
  status.resumeEndpoint=endpoint;
  status.resumeDequeue=dequeue;
  status.resumeSlot=id;
  status.resumeAttempts=sameTransfer?status.resumeAttempts+1:1;
  status.resumeStarted=now;
  return;
 }
}

static void sampleHost(HostStatus &previous) {
 const unsigned capabilities=core.r(0)&0xff;
 if(capabilities<0x20 || (capabilities&3))return;
 const unsigned ports=core.r(4)>>24;
 const unsigned runtime=core.r(0x18)&~0x1fu;
 const bool hasInterrupter=runtime>=capabilities && runtime<0x8000-0x40;
 HostStatus status=previous;
 status.command=core.r(capabilities);
 if(hostEventTraceEnabled && hasInterrupter && (status.command&1u))traceHostEvents(status,runtime+0x20);
 status.status=core.r(capabilities+4);
 status.power=pong_usb_host_power_state();
 const unsigned context=(identity.pages+identity.bank)*4096;
 status.smmuFault=smmu.r(context+0x58);
 status.irqCount=pong_usb_host_irq_count();
 for(unsigned port=0;port<ports && port<4;++port)
  status.ports[port]=core.r(capabilities+0x400+port*0x10);
 if(status.ports[0]&1u)status.connectedUsb2=status.ports[0];
 if(status.ports[1]&1u)status.connectedUsb3=status.ports[1];
 if((status.command&1u) && ports)
  sampleHostControl(status,capabilities,hostRegister64(capabilities+0x30));
 if(status.command==previous.command && status.status==previous.status && status.power==previous.power &&
    status.smmuFault==previous.smmuFault && (status.irqCount!=0)==(previous.irqCount!=0) &&
    !memcmp(status.ports,previous.ports,sizeof(status.ports))) {
  previous=status;
  return;
 }
 uint32_t enables,disables;
 pong_usb_host_irq_mask_counts(enables,disables);
 IOLog("Pong USB host: PM=%lu USBCMD=%#x USBSTS=%#x irq=%u unmask/mask=%u/%u ports=%u PORTSC=%#x/%#x/%#x/%#x SID0_FSR=%#x\n",
       status.power,status.command,status.status,status.irqCount,enables,disables,ports,status.ports[0],status.ports[1],
       status.ports[2],status.ports[3],status.smmuFault);
 if(hasInterrupter) {
  const unsigned interrupter=runtime+0x20;
  const uint64_t commandRing=hostRegister64(capabilities+0x18),deviceContexts=hostRegister64(capabilities+0x30);
  const uint64_t eventTable=hostRegister64(interrupter+0x10),eventDequeue=hostRegister64(interrupter+0x18);
  IOLog("Pong USB host rings: CRCR=%#llx DCBAAP=%#llx ERSTBA=%#llx ERDP=%#llx IMAN=%#x ERSTSZ=%#x SID0 mapped=%u/%u/%u/%u\n",
        commandRing,deviceContexts,eventTable,eventDequeue,core.r(interrupter),core.r(interrupter+8),
        unsigned(identity.mapsAddress(commandRing&~63ull)),unsigned(identity.mapsAddress(deviceContexts&~63ull)),
        unsigned(identity.mapsAddress(eventTable&~63ull)),unsigned(identity.mapsAddress(eventDequeue&~15ull)));
  if(hostEventTraceEnabled && (status.ports[0]&3u)==3u && ports &&
     identity.mapsAddress((deviceContexts&~63ull)+8)) {
   const uint64_t slotContext=hostDma64((deviceContexts&~63ull)+8)&~63ull;
   const unsigned stride=(core.r(0x10)&4u)?64:32;
   const uint64_t endpoint=slotContext+stride;
   if(slotContext && identity.mapsAddress(slotContext) && identity.mapsAddress(endpoint+16)) {
    const uint64_t dequeue=hostDma64(endpoint+8);
    IOLog("Pong USB host EP0: slot=%#llx stride=%u state=%#x type_maxpkt=%#x dequeue=%#llx mapped=%u PORTPMSC=%#x\n",
          slotContext,stride,ml_phys_read_word_64(endpoint),ml_phys_read_word_64(endpoint+4),
          dequeue,unsigned(identity.mapsAddress(dequeue&~15ull)),core.r(capabilities+0x404));
   }
  }
 }
 if(status.smmuFault&0xc00001feu) {
  const uint64_t low=smmu.r(context+0x60),high=smmu.r(context+0x64);
  IOLog("Pong USB host SID0 fault: FAR=%#llx FSYNR0=%#x\n",low|(high<<32),smmu.r(context+0x68));
 }
 previous=status;
}

// ---- ours ---------------------------------------------------------------------------------------------------
// Their stopDevice() for our transfers. The endpoints' memory is ours until the controller has halted.
static bool stopDevice() {
  netDown();
  if (sending.frames) { PongNet::add(PongNet::net.txErrors, sending.frames); sending = {}; }
  closeSession();
  if (transfers[3].owner != Idle) uncertainTx();
  configured = false;
  qscratch.w(kQsHsPhyCtrl, qscratch.r(kQsHsPhyCtrl) & ~kHsSession);
  qscratch.w(kQsSsPhyCtrl, qscratch.r(kQsSsPhyCtrl) & ~kSsSession);
  for (unsigned ep = 0; ep < kEndpoints; ++ep)
    if (transfers[ep].owner == Active)
      issue(ep, DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_PARAM(transfers[ep].resource) | (ep >= 2 ? DWC3_DEPCMD_FORCERM : 0));
  IOSleep(2);
  core.w(DWC3_DEVTEN, 0);
  core.w(DWC3_DALEPENA, 0);
  clearSuspend();
  writeDctl(0);
  if (!wait(DWC3_DSTS, DWC3_DSTS_DEVCTRLHLT, DWC3_DSTS_DEVCTRLHLT, 250)) {
    IOLog("Pong USB: DEVCTRLHLT timeout DCTL=%#x DSTS=%#x, resetting DCTL\n", core.r(DWC3_DCTL), core.r(DWC3_DSTS));
    writeDctl(DWC3_DCTL_CSFTRST);
    if (!wait(DWC3_DCTL, DWC3_DCTL_CSFTRST, 0, 250)) return false;
  }
  const unsigned rings = (core.r(DWC3_GHWPARAMS1) >> 15) & 63;
  if (!rings || rings > 32) return false;
  for (unsigned i = 0; i < rings; ++i) {
    core.w(DWC3_GEVNTSIZ(i), 1u << 31);
    if (const unsigned n = core.r(DWC3_GEVNTCOUNT(i)) & 0xffff) core.w(DWC3_GEVNTCOUNT(i), n);
  }
  return true;
}
// Device mode from the start, as takeover() begins it. The stream keeps the identity map, which covers our buffer too.
static bool deviceAgain() {
  for (auto &x : transfers) x = {Idle, 0, 0, 0};
  stage = Setup;
  action = None;
  eventOffset = packet = address = 0;
  configured = disabling = setupPending = statusReady = false;
  bzero(const_cast<uint8_t *>(dmaVirt), kDmaBytes);
  dmaClean(0, kDmaBytes);
  writeDctl(DWC3_DCTL_CSFTRST);
  if (!wait(DWC3_DCTL, DWC3_DCTL_CSFTRST, 0, 250)) return fail("device soft reset timeout");
  IOSleep(50);
  return setEvents() && startDevice();
}
static __attribute__((noinline)) bool mapMemory() { return prepareHostDma(); } // its table of ranges takes 4 KiB of the stack
static bool installIdentity() {
  // The same question as install() asks, before it writes anything: only our own slot and bank will do.
  const auto plan = planUfsSmmu(0, identity.tables[0].physical, 4096, [](unsigned off) { return smmu.r(off); }, 78, 120);
  if (plan.error || !plan.reuse || plan.bank != smmuBank || plan.slot != smmuSlot || plan.pages != smmuPages) {
    IOLog("Pong USB host: SMMU slot %u bank %u, ours are %u and %u: %s\n", plan.slot, plan.bank, smmuSlot, smmuBank,
          plan.error ? plan.error : "refused");
    return false;
  }
  __atomic_store_n(&usbBankMoving, 1u, __ATOMIC_SEQ_CST);
  IOSleep(20); // an audit of the touch driver that has not seen the flag is over by then
  const bool done = identity.install(smmu);
  const unsigned bank = smmuBank, cb = (smmuPages + bank) * 4096;
  if (!done) { // our bypass again, if the change had begun at all
    if (smmu.r(cb)) smmu.w(cb, 0);
    if (smmu.r(0x1000 + 4 * bank) != 0x10000) smmu.w(0x1000 + 4 * bank, 0x10000);
  }
  usbBank = {smmu.r(0x1000 + 4 * bank), smmu.r(cb)};
  __atomic_store_n(&usbBankMoving, 0u, __ATOMIC_SEQ_CST);
  return done && identity.bank == bank && identity.pages == smmuPages && identity.slot == smmuSlot;
}
static bool returnToDevice(HostStatus &status) {
  if (DWC3_GCTL_PRTCAP(core.r(DWC3_GCTL)) == DWC3_GCTL_PRTCAP_HOST) {
    sampleHost(status);
    if (!stopHost()) return false;
  } else if (!pong_usb_host_stop()) return false;
  return DWC3_GCTL_PRTCAP(core.r(DWC3_GCTL)) == DWC3_GCTL_PRTCAP_DEVICE || setCoreRole(DWC3_GCTL_PRTCAP_DEVICE);
}

static bool hostArmed;
static void armHost() {
  hostArmed = pong_usb_host_armed();
  if (!hostArmed) return;
  unsigned trace = 0;
  PE_parse_boot_argn("pong_usb_host_trace", &trace, sizeof trace);
  hostEventTraceEnabled = trace == 1;
  if (!pong_usb_ucsi_start()) { hostArmed = false; IOLog("Pong USB: UCSI transport unavailable\n"); }
}
// One round of the role logic. True while the port is not a device: the caller leaves the device side alone.
static bool hostRole(uint64_t now) {
  constexpr unsigned kSettleMs = 120, kEmptyMs = 30000, kRetryMs = 1000;
  static bool hosting, attempted, waiting, returning, used;
  static const char *last = "none";
  static HostStatus state;
  static uint64_t stableSince, nextSample, nextReturn, hostSince;
  static unsigned asked;
  static PongUsbPowerStatus stablePower;
  if (!hostArmed) return false;
  pong_usb_ucsi_set_host_attached(!hosting && !returning && configured);
  PongUsbPowerStatus power;
  const PongUsbRole role = pong_usb_ucsi_poll(now, &power);
  unsigned change = 0;
  const bool wanted = pong_usb_host_wanted(&change);
  if (role != PongUsbRole::Host || change != asked) {
    asked = change;
    attempted = waiting = false;
    stableSince = 0;
  }
  if (role == PongUsbRole::Host &&
      (!stableSince || stablePower.source != power.source || stablePower.operatingMode != power.operatingMode)) {
    stableSince = now;
    stablePower = power;
  }
  auto report = [&](const char *what) {
    if (what) last = what;
    pong_usb_host_report(unsigned(role), power.source, power.operatingMode, hosting, last, state.ports[0], state.ports[1],
                         state.smmuFault, state.irqCount);
  };
  auto leave = [&](const char *why) {
    IOLog("Pong USB host: back to device mode: %s\n", why);
    report(why);
    hosting = false;
    returning = true;
    nextReturn = 0;
  };
  if (hosting) {
    if (now >= nextSample) {
      sampleHost(state);
      pong_usb_host_poll_diagnostics();
      if (state.smmuFault & kSmmuFsrFault) leave("SMMU fault");
      nextSample = now + ((state.ports[0] & 3u) == 3u ? 5 : 50);
      if ((state.ports[0] | state.ports[1] | state.ports[2] | state.ports[3]) & 1u) used = true;
    }
    if (hosting) {
      if (role != PongUsbRole::Host) leave("nothing on the connector, or a computer");
      else if (!wanted) leave("switched off or time is up");
      else if (!used && now - hostSince >= kEmptyMs) leave("no device for 30 seconds");
    }
    if (hosting) { report(nullptr); return true; }
  }
  if (returning) {
    if (now < nextReturn) return true;
    if (!returnToDevice(state)) {
      IOLog("Pong USB host: leave host failed GCTL=%#x DSTS=%#x\n", core.r(DWC3_GCTL), core.r(DWC3_DSTS));
      nextReturn = now + kRetryMs;
      return true;
    }
    returning = false;
    if (!deviceAgain()) IOLog("Pong USB: restart device after host failed\n");
    report(nullptr);
    return false;
  }
  if (role != PongUsbRole::Host || !wanted || attempted || resetAt || now - stableSince < kSettleMs) { report(nullptr); return false; }
  if (!pong_usb_host_root_awake()) {
    if (!waiting) IOLog("Pong USB host: waiting for the root power domain to reach On\n");
    waiting = true;
    report("waiting for the root power domain");
    return false;
  }
  attempted = true;
  const char *error = nullptr;
  if (!identity.installed && !identity.count && !mapMemory()) error = "memory ranges for the DMA map";
  else if (!hostPhyPowered()) error = "PHY clocks or repeater";
  if (error) {
    IOLog("Pong USB host: %s, device mode goes on\n", error);
    report(error);
    return false;
  }
  if (!stopDevice()) error = "device did not halt";
  else if (!identity.installed && !installIdentity()) error = "SID 0 identity map";
  else if (!reinitializeHostPhy()) error = "eUSB2 PHY";
  else if (!resetRepeaterForRoleChange()) error = "repeater";
  else if (!setCoreRole(DWC3_GCTL_PRTCAP_HOST)) error = "DWC3 host role did not latch";
  if (!error) {
    IOLog("Pong USB host: DWC3 host role latched GCTL=%#x USB2PHY=%#x, UCSI VBUS=%s mode=%u\n",
          core.r(DWC3_GCTL), core.r(DWC3_GUSB2PHYCFG(0)), power.source ? "source" : "sink", power.operatingMode);
    const unsigned cap = core.r(0) & 0xff;
    if (cap >= 0x20 && !(cap & 3)) (void)wait(cap + 4, 1u << 11, 0, 1000);
    state = {};
    if (!pong_usb_host_start(power.source)) error = "AppleUSBXHCI did not start";
  }
  if (error) { leave(error); return true; }
  hosting = true;
  used = false;
  nextSample = 0;
  hostSince = nowMs();
  report("host");
  return true;
}
