/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pong / SM8475 QCA6490 PCIe0 cold start. Board facts come from live DT.
 * Linux ath11k owns MHI/QMI/radio state. Optional failure leaves boot running;
 * endpoint DMA storage and translation tables stay retained until reset. */
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMapper.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include <libkern/c++/OSMetaClass.h>
#include <sys/random.h>
#include <vm/memory_types.h>
#include "nw_abi.h"
#include <sys/errno.h>
#include "PongWifiInputs.h"
extern "C" {
void bt_ring(void);
boolean_t pmap_valid_page(ppnum_t);
void pmap_set_cache_attributes(ppnum_t,unsigned int);
unsigned int pmap_cache_attributes(ppnum_t);
kern_return_t clear_wait(thread_t, wait_result_t);
int armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
int nw_wifi_firmware_error(void);
unsigned pong_touch_state(void);
unsigned pong_gpu_state(void);
bool pong_touch_input_ready(void);
bool pong_adsp_auto_settled(void);
bool pong_usb_active(void);
int get_system_inshutdown(void);
int pong_touch_ld32(uintptr_t,uint32_t *);
int pong_touch_ld64(uintptr_t,uint64_t *);
int pong_touch_st32(uintptr_t,uint32_t);
int pong_touch_st64(uintptr_t,uint64_t);
extern const uint8_t pong_wifi_firmware[], pong_wifi_firmware_end[];
}
namespace {
unsigned phase,stopRequested,rescan;
// Dispatcher only. Leave detailed diagnostics available for manual starts
// and explicit stats requests. Automatic startup logs one line per phase.
bool quietBoot;
void traceState(unsigned value) {
 if(quietBoot)IOLog("PongWifi: state=%u\n",value);
}
void state(unsigned value) {
 __atomic_store_n(&phase,value,__ATOMIC_RELEASE);
 bt_ring(); // the Bluetooth thread stops with Wi-Fi
 traceState(value);
}
bool desktopReady(){return pong_gpu_state()==5&&pong_touch_state()==208;}
enum class AutoGate { Desktop, Adsp, OptIn };
AutoGate autoGate(){
 if(!desktopReady()||!pong_touch_input_ready())return AutoGate::Desktop;
 return pong_adsp_auto_settled()?AutoGate::OptIn:AutoGate::Adsp;
}
bool cancel(){return __atomic_load_n(&stopRequested,__ATOMIC_ACQUIRE)||get_system_inshutdown();}
constexpr uint64_t Iova=0xa0000000;
constexpr unsigned MsiAddressLo=0x820, MsiAddressHi=0x824, MsiEnable=0x828, MsiMask=0x82c, MsiStatus=0x830;
constexpr unsigned PcieGlobalIntid=32+140, ParfMsi0=1u<<23;
constexpr size_t ArenaBytes=64*1024*1024, TableBytes=144*1024;
struct Window {
 IOMemoryMap *map=nullptr; volatile uint8_t *v=nullptr; size_t n=0;
 bool open(uint64_t pa,size_t bytes) {
  if(v)return true; // a restart, Restart.h: every window keeps its place
  auto m=IODeviceMemory::withRange(pa,bytes); if(!m)return false;
  map=m->map(kIOMapAnywhere|kIOMapInhibitCache);m->release();
  n=bytes;v=map?reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress()):nullptr;return v;
 }
 uint32_t r(size_t o) const {uint32_t x=*reinterpret_cast<volatile uint32_t *>(v+o);__asm__ volatile("dmb oshld":::"memory");return x;}
 void w(size_t o,uint32_t x) { *reinterpret_cast<volatile uint32_t *>(v+o)=x;__asm__ volatile("dsb oshst":::"memory");}
};
Window gcc,tlmm,parf,phy,dbi,atu,cfg,bar,smmu,db;

IOBufferMemoryDescriptor *arena,*tables,*msiPage;
uint8_t *arenaVa; uint64_t tablePa,msiPa; uint64_t cbOffset;
unsigned pcieCap,msiCap; volatile uint32_t wake; bool dmaOwned,hostMmioReady;
uint64_t initDeadline;
uint64_t now() {uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000000;}
void log(int level,const char *s) {if(level<(quietBoot?5:7))IOLog("PongWifi[%d]: %s\n",level,s);}
bool fail(const char *s) {IOLog("PongWifi: failed %s\n",s);return false;}
void clean(void *p,size_t n) {uintptr_t a=reinterpret_cast<uintptr_t>(p)&~uintptr_t(63),e=reinterpret_cast<uintptr_t>(p)+n;for(;a<e;a+=64)__asm__ volatile("dc civac,%0"::"r"(a):"memory");__asm__ volatile("dsb sy":::"memory");}
bool wait(Window &w,size_t o,uint32_t mask,uint32_t value,unsigned ms) {uint64_t end=now()+ms;do {if((w.r(o)&mask)==value)return true;IOSleep(1);}while(now()<end);return false;}
void pin(unsigned p,uint32_t conf,int val) {
 if(p!=80&&p!=82&&p!=94&&p!=95&&p!=96&&p!=204)return;
 const unsigned reg=0x1000*(p-80),old=tlmm.r(reg);
 // Nothing's msm_pinmux_set_mux claims EGPIO-capable pins with bit12.
 // GPIO204 (QCA6490 XO latch) reports PRESENT bit11. Without claiming
 // APPS ownership, OE/output writes do not drive the LPASS/SSC-owned pad.
 conf=(old&~0x3ffu)|(conf&0x3ffu);
 if(old&(1u<<11))conf|=1u<<12;
 if(val>=0)tlmm.w(reg+4,val?2:0);
 tlmm.w(reg,conf);
 if(val>=0)tlmm.w(reg+4,val?2:0);
}
void enableWlan() {
 // Nothing CNSS2 QCA6490 PMU latch, also used for a retained-clock retry.
 if(!(tlmm.r((81-80)*0x1000+4)&1))IOSleep(100);
 pin(204,(tlmm.r((204-80)*0x1000)&~0x3cu)|(1u<<9),1);IODelay(200);
 pin(80,3u|7u<<6|1u<<9,1);IODelay(1000);
 IOSleep(3);pin(204,(tlmm.r((204-80)*0x1000)&~0x3cu)|(1u<<9),0);IOSleep(60);if(!quietBoot)IOLog("PongWifi: WLAN_EN=1 XO=0 SW_CTRL=%u\n",tlmm.r((82-80)*4096+4)&1);
}
void reset(uint32_t off) {gcc.w(off,gcc.r(off)|1);IODelay(1000);gcc.w(off,gcc.r(off)&~1u);IODelay(1000);}
#include "Power.h"
extern bool linkRests;
bool coldLink() {
 linkRests=false; // both ends come out of reset without it
 if(!gcc.open(0x100000,0xa0000)||!tlmm.open(0xf150000,0x80000))return false;
 // REC leaves PCIe0 suspended. Only GCC/TLMM are accessible at this point:
 // even an LTSSM read from PARF can cause a NoC fault while GDSC/AHB is off.
 // pci-msm asserts endpoint reset first and accesses PARF only after its
 // regulator/clock/reset sequence has completed.
 log(6,"PCIe0 cold start; power and bus clocks precede host MMIO");
 pin(94,1u|1u<<9,0);pin(95,3u|1u<<2,-1);pin(96,3u,-1);
 pin(82,1,-1);pin(80,1u|1u<<9,0);IOSleep(150);
 if(cancel()||!supplies()||cancel())return false;
 // Sheng waits after the regulator transaction before releasing WLAN_EN.
 // The response completes the RPMh request, not the board's rail settling.
 IOSleep(20);
 // QCA6490 CNSS2: assert XO_CLK before WLAN_EN and keep the latch
 // asserted 2..5ms afterwards. GPIO204 is from this phone's DT.
 enableWlan();
 // A temporary boot can inherit the previous OS's suspended PIPE mux and
 // vote. Park on the real TCXO parent with the branch disabled before
 // resetting the core. Do not clock an uninitialized PHY from its output.
 gcc.w(0x62008,gcc.r(0x62008)&~(1u<<4));
 gcc.w(0x7b060,(gcc.r(0x7b060)&~3u)|2u);
 // This votable GDSC also has a separate APSS collapse vote. It is at
 // 0x162128 bit0 in Pong's live DT, not Sheng's 0x152020 register.
 gcc.w(kPongPcieCollapseVote,gcc.r(kPongPcieCollapseVote)&~kPongPcieCollapseMask);
 // SM8475 has a single PCIe0 GDSC at 7b004, no SM8550 PHY GDSC.
 gcc.w(0x7b004,gcc.r(0x7b004)&~1u);
 if(!wait(gcc,0x7b004,1u<<31,1u<<31,100))return fail("PCIe0 GDSC off");
 // Follow the complete Sheng QMP clock sequence: keep PIPE on TCXO during
 // reset/table setup, then select the PHY output before PCS reset release.
 // Mixing an early external parent with a stopped PIPE loses that clock
 // throughout core/PHY reset and the PCS/PIPE hand-off.
 gcc.w(0x7b068,1);gcc.w(0x7b064,gcc.r(0x7b064)|1);
 // pci-msm indexes max-clock-frequency-hz after TWO pipe-clock slots:
 // refgen is index 11, 100 MHz, during initial training. qcom,bw-scale
 // selects 19.2 MHz only after a real Gen1/Gen2 link is negotiated.
 // Retain the native initial clock and advertised speed from core reset.
 gcc.w(0x62018,gcc.r(0x62018)|1u); // GPLL0_OUT_MAIN, 600 MHz
 if(!wait(gcc,0,1u<<31,1u<<31,100))return fail("PCIe refgen GPLL0 did not lock");
 gcc.w(0x7b04c,(1u<<8)|11u);gcc.w(0x7b048,gcc.r(0x7b048)|1);
 if(!wait(gcc,0x7b064,1,0,20)||!wait(gcc,0x7b048,1,0,20))return fail("PCIe clock source update timeout");
 gcc.w(0x62008,gcc.r(0x62008)|0x3f); // PIPE is running from TCXO here.
 // Pong's clock-names lists BOTH aggregate NoC branches (IDs 8 and 9),
 // plus DDRSS SF TBU and PHY rate-change. gcc-waipio.c maps aggregate1
 // to vote bit11, not Sheng's SM8550 cnoc clock. Do not omit this path.
 gcc.w(0x62000,gcc.r(0x62000)|(1u<<11)|(1u<<12)|(1u<<19)|(1u<<22));
 gcc.w(0x9c004,gcc.r(0x9c004)|1);
 const unsigned branches[]={0x7b01cu,0x7b020u,0x7b028u,0x7b030u,0x7b034u};
 for(unsigned o:branches)if(!wait(gcc,o,1u<<31,0,100))return fail("PCIe clock remains halted");
 reset(0x7b000);
 // Pong DT names these core_reset and phy_reset. There is no
 // pcie_0_phy_pipe_reset entry: PHY_BCR resets the programmed PCS/SERDES.
 // Complete both resets before loading the vendor PHY sequence.
 reset(0x7c01c);
 if(!parf.open(0x1c00000,0x3000))return false;
 hostMmioReady=true;
 parf.w(0x1b0,parf.r(0x1b0)&~(1u<<8));
 if(!dbi.open(0x60000000,0x1000)||!phy.open(0x1c06000,0x2000)||!atu.open(0x60001000,0x1000))return false;
 // QMP PCS v5: assert SW_RESET, stop SERDES/PCS, then remove the analogue
 // power vote while PIPE uses TCXO and the EP is in reset.
 // The live DT table later powers up at 0x240, releases SW_RESET at 0x200,
 // and starts at 0x244. Give those writes real low-to-high transitions.
 phy.w(0x200,1);phy.w(0x244,0);phy.w(kPongPciePhyPowerDown,0);IODelay(1000);
 // PARF PHY_TEST_PWR_DOWN is bit0. The vendor's SW_PWRDN/REFCLK_DRV_DSBL
 // bits belong to PCS power-down at +0x240, not this PARF register.
 const unsigned inheritedPhyCtrl=parf.r(0x40);
 parf.w(0x1000,4);parf.w(0x40,inheritedPhyCtrl&~1u);parf.w(0x350,0);parf.w(0x358,0x04000000);
 if(!quietBoot)IOLog("PongWifi: cold REFCLK PHY_CTRL=%x->%x mux=%x CLKREF=%x\n",inheritedPhyCtrl,parf.r(0x40),gcc.r(0x7b060),gcc.r(0x9c004));
 parf.w(0,0x365e);parf.w(0x174,parf.r(0x174)|(1u<<4));
 // Nothing pci-msm's active path and Sheng leave CLKREQ under the real
 // pin/controller, clearing a suspend override. A forced CLKREQ input is
 // not a replacement for ref_clk_src / CLKREF_EN votes. Match the native
 // PARF PM setup before PHY startup; endpoint ASPM remains disabled below.
 parf.w(0x2b0,0);parf.w(0x20,parf.r(0x20)&~(1u<<5));
 parf.w(0x1a8,parf.r(0x1a8)|(1u<<31));
 // Entire vendor PHY table from Pong DT, including power/reset/start entries.
 for(const auto &e:kPongWifiPhy){
  if(e.off==0x200&&!(e.value&1))gcc.w(0x7b060,gcc.r(0x7b060)&~3u);
  phy.w(e.off,e.value);if(e.delay)IODelay(e.delay);
 }
 IODelay(1000);
 // The vendor pipe-clock helper only pulses resets with a matching
 // pipe_reset DT name. Pong supplies none, so retain its freshly loaded
 // SERDES/PCS sequence and the running external PIPE.
 if(!wait(phy,kPongPciePhyStatus,kPongPciePhyStatusMask,0,200))return fail("Pong PCIe PHY not ready");
 // Dedicated PCIe0 SID table: BDF 100 maps to SID1c01, root SID1c00.
 for(unsigned i=0;i<256;i++)parf.w(0x2000+4*i,0);
 const unsigned bdfBytes[]={1u,0u};unsigned crc=0;for(unsigned byte:bdfBytes){crc^=byte;for(unsigned bit=0;bit<8;bit++)crc=(crc&0x80)?((crc<<1)^7)&255:(crc<<1)&255;}
 parf.w(0x2000+crc*4,0x01000100);parf.w(0x2c00,parf.r(0x2c00)&~1u);
 // SM8475's DesignWare core is reset above. Firmware's lane/clock setup
 // cannot be inherited after that reset: restore the actual x1 root port.
 dbi.w(0x8bc,dbi.r(0x8bc)|1); // DBI RO write enable, per pci-msm
 // DesignWare PORT_LINK_CONTROL: lane count alone does not enable the
 // data-link layer after a cold reset. FAST_LINK bypasses normal training.
 dbi.w(0x710,(dbi.r(0x710)&~((0x3fu<<16)|(1u<<7)))|(1u<<16)|(1u<<5));
 dbi.w(0x80c,(dbi.r(0x80c)&~0x1f00u)|0x100);
 dbi.w(0xb40,kPongPcieAuxMhz); // qcom,aux-clk-freq, not an OS timebase
 const unsigned maxSpeed=dbi.r(0x7c)&15;
 for(unsigned speed=3;speed<=maxSpeed && speed<=4;speed++) {
  dbi.w(0x890,(dbi.r(0x890)&~((3u<<24)|1u))|((speed-3)<<24));
  dbi.w(0x8a8,dbi.r(0x8a8)&~0x00ffff00u); // vendor default eq-pset vector=0
  dbi.w(0x8ac,dbi.r(0x8ac)&~31u);
 }
 if(maxSpeed>=3)dbi.w(0x154,0x55555555); // pci-msm default core preset
 if(maxSpeed>=4)dbi.w(0x178,0x55555555);
 dbi.w(0x8bc,dbi.r(0x8bc)&~1u);
 // pci-msm applies these before releasing PERST even for the x1 port.
 parf.w(0x2c4,parf.r(0x2c4)|(1u<<8));
 dbi.w(0x714,dbi.r(0x714)|(1u<<5));
 dbi.w(0x78,(dbi.r(0x78)&~0x7000u)|0x2000); // 512-byte MRRS
 dbi.w(0x80,dbi.r(0x80)&~0x13u); // no ASPM or inherited Link Disable
 dbi.w(0x18,0x10100);*reinterpret_cast<volatile uint16_t *>(dbi.v+4)=6;
 // The actual Pong REC pci-msm/CNSS log requests Gen2 and negotiates x1.
 // Keep the hardware maximum capability intact, but use that board target.
 dbi.w(0xa0,(dbi.r(0xa0)&~15u)|kPongPcieTargetSpeed);
 // Qualcomm ELBI XMLH_LINK_UP plus PCIe capability DLL active is the
 // vendor link criterion. PORT_DEBUG1 bit4 alone is not DLL readiness.
 bool linked=false;uint64_t states=0;
 for(unsigned attempt=0;attempt<2&&!linked;attempt++) {
  if(attempt) {
   // DetectQuiet/Active with no receiver needs a fresh PHY power/reset
   // transition as well as an endpoint reset. Replay Pong's pci-msm path:
   // stop PIPE, reset the PHY, load its complete DT table from the external
   // source, then enable PIPE. No BAR/DMA has been exposed at this point.
   parf.w(0x1b0,parf.r(0x1b0)&~(1u<<8));pin(94,1u|1u<<9,0);
   pin(80,1u|1u<<9,0);IOSleep(150);
   gcc.w(0x7b060,(gcc.r(0x7b060)&~3u)|2u);
   gcc.w(0x62008,gcc.r(0x62008)&~(1u<<4));
   reset(0x7c01c);
   phy.w(0x200,1);phy.w(0x244,0);phy.w(kPongPciePhyPowerDown,0);IODelay(1000);
   gcc.w(0x7b060,gcc.r(0x7b060)&~3u);
   for(const auto &e:kPongWifiPhy){phy.w(e.off,e.value);if(e.delay)IODelay(e.delay);}
   IODelay(1000);gcc.w(0x62008,gcc.r(0x62008)|(1u<<4));
   if(!wait(phy,kPongPciePhyStatus,kPongPciePhyStatusMask,0,200))
    return fail("PCIe native PHY restart not ready");
   enableWlan();
   if(!quietBoot)IOLog("PongWifi: retry uses Pong pci-msm full PHY reset/table/PIPE sequence\n");
  }
  IOSleep(kPongPcieEpLatencyMs);
  // PCIe CEM requires at least 100ms stable power/refclk before PERST#.
  IOSleep(100);pin(94,1u|1u<<9,1);IODelay(kPongPciePerstDelayUs);
  parf.w(0x1b0,parf.r(0x1b0)|(1u<<8));
  if(!(parf.r(0x1b0)&(1u<<8)))return fail("PCIe0 LTSSM enable not retained");
  uint64_t linkEnd=now()+1000;
  do {unsigned elbi=dbi.r(0xf28),link=dbi.r(0x80);states|=1ull<<((elbi>>12)&63);
   if((elbi&0x400)&&(link&(1u<<29))){linked=true;break;}IOSleep(2);
  }while(now()<linkEnd);
  if(!linked&&!quietBoot)IOLog("PongWifi: training attempt=%u target=Gen%u states=%llx LTSSM_CTRL=%x CLKREQ=%x/%x WAKE=%x\n",attempt+1,kPongPcieTargetSpeed,states,parf.r(0x1b0),tlmm.r((95-80)*0x1000),tlmm.r((95-80)*0x1000+4),tlmm.r((96-80)*0x1000+4));
 }
 if(cancel())return false;
 if(!linked){IOLog("PongWifi: PCIe0 ELBI=%x link=%x PHY=%x LTSSM=%x/%x clock=%x/%x collapse=%x GPIO80=%x/%x PERST=%x/%x XO=%x/%x mux=%x\n",dbi.r(0xf28),dbi.r(0x80),phy.r(0x214),dbi.r(0x728),dbi.r(0x72c),gcc.r(0x7b03c),gcc.r(0x7b044),gcc.r(kPongPcieCollapseVote),tlmm.r((80-80)*0x1000),tlmm.r((80-80)*0x1000+4),tlmm.r((94-80)*0x1000),tlmm.r((94-80)*0x1000+4),tlmm.r((204-80)*0x1000),tlmm.r((204-80)*0x1000+4),gcc.r(0x7b060));pin(94,1u|1u<<9,0);return fail("PCIe0 link training timeout");}
 // Match msm_pcie_scale_link_bandwidth after the native DLL-up check.
 const unsigned negotiated=(dbi.r(0x80)>>16)&15u;
 if(negotiated==1 || negotiated==2) {
  gcc.w(0x7b04c,1);gcc.w(0x7b048,gcc.r(0x7b048)|1);
  if(!wait(gcc,0x7b048,1,0,20))return fail("PCIe negotiated refgen update timeout");
 }
 // Type-1 memory aperture, as in Sheng's endpoint setup, using Pong's
 // actual 0x60200000..0x63ffffff range rather than Sheng's 0x60300000.
 dbi.w(0x20,0x63f06020);
 // DesignWare unrolled outbound region0 CFG0 to endpoint BDF01:00.0.
 atu.w(0,4);atu.w(8,0x60100000);atu.w(12,0);atu.w(16,0x60100fff);atu.w(20,0x01000000);atu.w(24,0);atu.w(4,0x80000000);
 if(!wait(atu,4,0x80000000,0x80000000,20)||!cfg.open(0x60100000,0x1000))return false;
 if(cfg.r(0)!=0x110317cb||cfg.r(0x2c)!=0x010817cb)return fail("QCA6490 endpoint identity mismatch");
 // Disable bus mastering while host isolation and interrupts are established.
 *reinterpret_cast<volatile uint16_t *>(cfg.v+4)=2;
 cfg.w(0x10,0x60200004);cfg.w(0x14,0);
 // Memory outbound region1: full real 60200000..63ffffff host aperture.
 constexpr unsigned b=0x200;
 atu.w(b,0);atu.w(b+8,0x60200000);atu.w(b+12,0);atu.w(b+16,0x63ffffff);atu.w(b+20,0x60200000);atu.w(b+24,0);atu.w(b+4,0x80000000);
 if(!wait(atu,b+4,0x80000000,0x80000000,20))return false;
 uint64_t seen=0;unsigned cap=cfg.r(0x34)&255;
 for(unsigned n=0;cap&&n<48;n++){if(cap<0x40||cap>0xfc||(cap&3)||(seen&(1ull<<(cap/4))))return fail("PCI capability list invalid");seen|=1ull<<(cap/4);unsigned v=cfg.r(cap);if((v&255)==0x10)pcieCap=cap;if((v&255)==5)msiCap=cap;cap=(v>>8)&255;}
 if(cap||!pcieCap||!msiCap||!bar.open(0x60200000,0x200000))return false;
 log(6,"17cb:1103 sub 17cb:0108 PCIe0 link and BAR established, bus master held off");return true;
}
#include "Route.h"
IOBufferMemoryDescriptor *buffer(size_t n,uint64_t *pa,bool uncached=false) {
 auto d=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|IOOptionBits(uncached?kIOMapWriteCombineCache:0),n,CpuPage);
 if(!d)return nullptr;IOByteCount span=0;*pa=d->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
 if(!*pa||(*pa&(CpuPage-1))||span<n||*pa+n>(1ull<<36)){d->release();return nullptr;}
 bzero(d->getBytesNoCopy(),n);return d;
}
bool allocateArena() {
 // QCA6490 needs contiguous DMA addresses, not adjacent physical RAM.
 // Keep descriptor options separate from mapping options: in Darwin24
 // kIOMemoryMapperNone (0x800) overlaps kIOMapCacheMask (0xf00). Passing
 // both MapperNone and WC (0x400) asks the buffer mapping for invalid mode
 // 12. This board has no global IOMapper; isolation() confirms that before
 // allocating. Physical segment queries still explicitly bypass mappers.
 // ARM64 IOKit's pageable-map allocator rejects objects above 96MiB.
 // Use a 64MiB VM-backed arena under that per-object limit and wire it
 // explicitly. Allocation failure still stops DMA; every returned Linux
 // allocation is range checked. Apply WC only to the owned wired pages.
 arena=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
  IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPageable),ArenaBytes,CpuPage);
 if(!arena)return fail("WiFi wired DMA arena allocation failed");
 if(arena->prepare()!=kIOReturnSuccess){arena->release();arena=nullptr;return fail("WiFi DMA arena wiring failed");}
 arenaVa=static_cast<uint8_t *>(arena->getBytesNoCopy());
 if(!arenaVa||(reinterpret_cast<uintptr_t>(arenaVa)&(CpuPage-1))||arena->getLength()!=ArenaBytes)return fail("WiFi DMA arena mapping invalid");
 bzero(arenaVa,ArenaBytes);return true;
}
#include "Arena.h"
struct Block {uint32_t at,bytes;bool used;};Block blocks[16384];unsigned blockCount;
void *dmaAlloc(size_t n,uint64_t *bus) {
 if(!bus||!n||n>ArenaBytes)return nullptr;n=(n+63)&~size_t(63);if(n>=4096)n=(n+4095)&~size_t(4095);
 uint32_t align=64;if(n>=4096){align=4096;while(align<n)align<<=1;}
 for(unsigned i=0;i<blockCount;i++){auto b=blocks[i];if(b.used)continue;uint64_t addr=DmaBase+b.at;uint32_t pad=uint32_t((-addr)&(align-1));if(n>b.bytes||pad>b.bytes-n)continue;
  unsigned extra=(pad?1:0)+(b.bytes>pad+n?1:0);if(blockCount+extra>16384)return nullptr;
  memmove(blocks+i+extra,blocks+i,(blockCount-i)*sizeof(Block));blockCount+=extra;unsigned at=i;
  if(pad)blocks[at++]={b.at,pad,false};blocks[at]={b.at+pad,uint32_t(n),true};if(b.bytes>pad+n)blocks[at+1]={uint32_t(b.at+pad+n),uint32_t(b.bytes-pad-n),false};
  *bus=DmaBase+b.at+pad;void *p=arenaVa+b.at+pad;bzero(p,n);return p;
 }return nullptr;
}
void dmaFree(size_t,void *p,uint64_t) {uintptr_t off=reinterpret_cast<uintptr_t>(p)-reinterpret_cast<uintptr_t>(arenaVa);for(unsigned i=0;i<blockCount;i++)if(blocks[i].at==off&&blocks[i].used){blocks[i].used=false;if(i+1<blockCount&&!blocks[i+1].used){blocks[i].bytes+=blocks[i+1].bytes;memmove(blocks+i+1,blocks+i+2,(blockCount-i-2)*sizeof(Block));--blockCount;}if(i&&!blocks[i-1].used){blocks[i-1].bytes+=blocks[i].bytes;memmove(blocks+i,blocks+i+1,(blockCount-i-1)*sizeof(Block));--blockCount;}return;}}
uint64_t dmaMap(void *p,size_t n,int) {uintptr_t off=reinterpret_cast<uintptr_t>(p)-reinterpret_cast<uintptr_t>(arenaVa);return off<ArenaBytes&&n<=ArenaBytes-off?DmaBase+off:0;}
void dmaSync(uint64_t bus,size_t n,int) {if(bus<DmaBase||bus-(DmaBase)>=ArenaBytes||n>ArenaBytes-(bus-(DmaBase)))return;__asm__ volatile("dsb sy":::"memory");}

size_t heapBytes;
void *alloc(size_t n) {if(n>SIZE_MAX-16)return nullptr;auto p=static_cast<uint8_t *>(IOMallocData(n+16));if(!p)return nullptr;*reinterpret_cast<size_t *>(p)=n+16;heapBytes+=n+16;return p+16;}
void freeHeap(void *p) {if(p){auto b=static_cast<uint8_t *>(p)-16;const size_t n=*reinterpret_cast<size_t *>(b);heapBytes-=n;IOFreeData(b,n);}}
[[noreturn]] void finish(bool failed);
void halt(){finish(true);}
void poll() {
 if(cancel())finish(false);
 if(nw_wifi_firmware_error()){log(3,"firmware failed");halt();}
 if(initDeadline&&now()>initDeadline){log(3,"firmware/scan deadline");halt();}
 if(dmaOwned){
  unsigned fs;
  if(!get(cbOffset+0x58,fs))halt();
  if(fs&FsrMask){
   unsigned hi=0,lo=0,syn=0;
   get(cbOffset+0x64,hi);get(cbOffset+0x60,lo);get(cbOffset+0x68,syn);
   IOLog("PongWifi: S1 fault=%x FAR=%x%08x FSYNR0=%x\n",fs,hi,lo,syn);
   halt();
  }
 }
}
void sleep(unsigned ms) {while(ms){poll();unsigned part=ms>100?100:ms;IOSleep(part);ms-=part;}poll();}
int fwGet(const char *path,const uint8_t **data,size_t *size) {
 const char *name=path;for(const char *p=path;*p;p++)if(*p=='/')name=p+1;
 const size_t total=size_t(pong_wifi_firmware_end-pong_wifi_firmware);unsigned count=0;if(total<8||memcmp(pong_wifi_firmware,"PWF2",4))return -1;memcpy(&count,pong_wifi_firmware+4,4);
 if(count>(total-8)/40)return -1;
 for(unsigned i=0;i<count;i++){const uint8_t *e=pong_wifi_firmware+8+i*40;if(strnlen(reinterpret_cast<const char *>(e),32)>=32||strcmp(reinterpret_cast<const char *>(e),name))continue;unsigned off,len;memcpy(&off,e+32,4);memcpy(&len,e+36,4);if(off>total||len>total-off)return -1;*data=pong_wifi_firmware+off;*size=len;if(!quietBoot)IOLog("PongWifi: firmware %s bytes=%u\n",name,len);return 0;}return -1;
}
int cfgRead(int o,int n,uint32_t *v) {unsigned off=unsigned(o);if(off&0x80000000)off=(off&0x7fffffff)+pcieCap;if(!v||(n!=1&&n!=2&&n!=4)||off>4096-unsigned(n)||(off&(unsigned(n)-1)))return -1;*v=n==1?cfg.v[off]:n==2?*reinterpret_cast<volatile uint16_t *>(cfg.v+off):cfg.r(off);return 0;}
int cfgWrite(int o,int n,uint32_t v) {unsigned off=unsigned(o);if(off&0x80000000)off=(off&0x7fffffff)+pcieCap;if((n!=1&&n!=2&&n!=4)||off>4096-unsigned(n)||(off&(unsigned(n)-1)))return -1;if(off<0x40&&!(off==4&&n==2&&dmaOwned&&(v&~7u)==0))return -1;if(n==1)cfg.v[off]=uint8_t(v);else if(n==2)*reinterpret_cast<volatile uint16_t *>(cfg.v+off)=uint16_t(v);else cfg.w(off,v);__asm__ volatile("dsb sy":::"memory");return 0;}
int msiTarget(uint32_t *lo,uint32_t *hi,uint32_t *data) {if(!dmaOwned)return -1;*lo=uint32_t(Iova+0x40);*hi=0;*data=0;return 0;}
void *mapPhys(uint64_t pa,size_t n) {if(pa>=0x60200000&&pa<0x60400000&&n<=0x60400000-pa)return const_cast<uint8_t *>(bar.v)+pa-0x60200000;return nullptr;}
volatile uint32_t msiArrivals;
void signalWorker() {if(!__atomic_exchange_n(&wake,1u,__ATOMIC_ACQ_REL))thread_wakeup(reinterpret_cast<event_t>(const_cast<uint32_t *>(&wake)));}
void waitWorker(unsigned ms) {
 // UniXNU's MSI/TX wait: arm before rechecking, so an event in the gap
 // cannot be lost. Leave events arriving after thread_block for the next
 // iteration instead of unconditionally clearing them on return.
 if(__atomic_exchange_n(&wake,0u,__ATOMIC_ACQ_REL))return;
 assert_wait_timeout(reinterpret_cast<event_t>(const_cast<uint32_t *>(&wake)),THREAD_UNINT,ms,kMillisecondScale);
 if(__atomic_exchange_n(&wake,0u,__ATOMIC_ACQ_REL)){
  clear_wait(current_thread(),THREAD_AWAKENED);return;
 }
 thread_block(THREAD_CONTINUE_NULL);
}
#include "Msi.h"
#include "LinkRest.h"
#include "Worker.h"
extern "C" unsigned PongWifiVectors(void){
 uint64_t start=__atomic_exchange_n(&irqAt,0ull,__ATOMIC_ACQ_REL);
 if(start){
  uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-start,&ns);
  unsigned us=unsigned(ns/1000);++dispatches;
  if(us>peakUs)peakUs=us;
  if(us>=2000)++late;
 }
 const unsigned bits=__atomic_exchange_n(&pendingVectors,0u,__ATOMIC_ACQ_REL);
 naps.vectors(bits);
 uint64_t t=now();
 if(t<nextCheck)return bits;
 // What the bridge holds and no interrupt has told does not count as told.
 capture(nullptr);nextCheck=t+insuranceMs();
 return bits|__atomic_exchange_n(&pendingVectors,0u,__ATOMIC_ACQ_REL);
}
extern "C" void pong_wifi_kick(void){signalWorker();}
extern "C" unsigned PongWifiPollMs(void){return naps.fullLook()?0:insuranceMs();}
extern "C" int pong_wifi_irq_allow(int value){
 if(value<0)return int(counter(&naps.allowed));
 naps.allow(value!=0);
 if(value)__atomic_store_n(&idleAgain,1u,__ATOMIC_RELEASE);
 signalWorker();
 return 0;
}
extern "C" void pong_wifi_irq_text(char *text,unsigned size){
 const Idle &i=naps;
 snprintf(text,size,"allowed=%u %s rests=%u polls=%u early=%u came=%u lost=%u lostVectors=%x late=%u ignored=%x MSI=%u "
  "vector/both/sweep/none rx=%u/%u/%u/%u tx=%u/%u/%u/%u",i.allowed,counter(&phase)!=15?"off":i.trusted(now())?"sleeps":"polls",
  i.rests,i.polls,i.early,i.came,i.lost,i.lostBits,i.late,i.ignored,__atomic_load_n(&msiArrivals,__ATOMIC_RELAXED),
  nw_wifi_rx_path[0],nw_wifi_rx_path[1],nw_wifi_rx_path[2],nw_wifi_rx_path[3],
  nw_wifi_tx_path[0],nw_wifi_tx_path[1],nw_wifi_tx_path[2],nw_wifi_tx_path[3]);
}

#include "BtWorker.h"
