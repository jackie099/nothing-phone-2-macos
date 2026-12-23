// SPDX-License-Identifier: BSD-2-Clause-Patent
// sm8450.dtsi: MSI0 is SPI141, while global (PARF) is SPI140.
// WCN6855 hw2.1 MHI 0-2, CE 3-12, WAKE 13, DP 14-31.
extern "C" int armcpu_spi_mask(uint32_t,bool);
constexpr unsigned MsiIntid=32+141;
constexpr uint32_t Target=Iova+0x40, Sentinel=0xfedcba98;
struct Line {
 unsigned id, hits, bits, empty;
 bool attached;
};
Line direct{MsiIntid,0,0,0,false},global{PcieGlobalIntid,0,0,0,false};
unsigned pendingVectors, pollBits, pollCount, parfSeen;
volatile uint32_t *landing;
uint64_t nextCheck,irqAt,hotUntil;
unsigned dispatches,late,peakUs;
unsigned counter(const unsigned *p);
#include "Idle.h"
Idle naps;
unsigned idleAllowed,idleAgain;
namespace Air {extern bool background;}
extern "C" unsigned nw_wifi_waiting(void),nw_wifi_next_due(unsigned);
unsigned oldRhythm(){return now()<hotUntil?2:10;}
bool idling(){return counter(&phase)==15&&!initDeadline&&!Air::background;}
// Between two looks at everything: all rings, whatever their interrupts say, and the bridge's own status.
unsigned insuranceMs(){
 if(initDeadline)return 1;
 if(counter(&phase)!=15)return 50;
 // While it sleeps, Idle::rest() asks for these looks itself, once it has seen that no ring holds anything unannounced.
 return idling()&&naps.trusted(now())?3*unsigned(Idle::Rest):oldRhythm();
}
// The end of a round on a live link: how long to sleep. 0 is once more.
unsigned idleMs(){
 if(!idling()){naps.leave();return insuranceMs();}
 if(__atomic_exchange_n(&idleAgain,0u,__ATOMIC_ACQ_REL))naps.again();
 return naps.rest(now(),counter(&naps.allowed)?nw_wifi_waiting():0,oldRhythm(),nw_wifi_next_due(Idle::Rest));
}
unsigned counter(const unsigned *p){return __atomic_load_n(p,__ATOMIC_RELAXED);}
void capture(Line *line) {
 unsigned flags=parf.r(0x224)&ParfMsi0;
 unsigned bits=dbi.r(MsiStatus);
 if(bits){
  dbi.w(MsiStatus,bits);
  if(line){
   uint64_t zero=0;
   __atomic_compare_exchange_n(&irqAt,&zero,mach_absolute_time(),false,__ATOMIC_RELEASE,__ATOMIC_RELAXED);
  }
  __atomic_fetch_or(&pendingVectors,bits,__ATOMIC_RELEASE);
  if(line){
   __atomic_fetch_add(&msiArrivals,1u,__ATOMIC_RELAXED);
   __atomic_fetch_or(&line->bits,bits,__ATOMIC_RELAXED);
  }else {pollBits|=bits;pollCount++;}
 }
 if(flags){
  __atomic_fetch_add(&parfSeen,1u,__ATOMIC_RELAXED);
  parf.w(0x228,flags);
 }
 if(line){
  __atomic_fetch_add(&line->hits,1u,__ATOMIC_RELAXED);
  if(bits)line->empty=0;
  else if(++line->empty==64)armcpu_spi_mask(line->id,true);
  if(bits)signalWorker();
 }
}
void irq(void *context){capture(static_cast<Line *>(context));}
void registerLine(Line &line) {
 if(line.attached){line.empty=0;armcpu_spi_mask(line.id,false);return;}
 uint32_t ctl=0;uint64_t affinity=0;
 int r=armcpu_spi_attach(line.id,false,irq,&line,&ctl,&affinity);
 line.attached=!r;
 if(!quietBoot)IOLog("PongWifi: SPI%u attach=%x ctl=%x route=%llx\n",line.id-32,r,ctl,affinity);
}
bool armMsi(){
 dbi.w(MsiEnable,0);dbi.w(MsiMask,~0u);dbi.w(MsiStatus,~0u);
 parf.w(0x22c,0);parf.w(0x228,ParfMsi0);
 dbi.w(MsiAddressLo,Target);dbi.w(MsiAddressHi,0);
 // Both DBI and endpoint see the same PCI bus address, before S1.
 // A write escaping DBI still targets only the dedicated, wired page.
 auto pt=static_cast<uint64_t *>(tables->getBytesNoCopy());
 if(pt[1024]!=entry(1024)||dbi.r(MsiAddressLo)!=Target||dbi.r(MsiAddressHi))
  return fail("MSI target readback");
 landing=static_cast<volatile uint32_t *>(msiPage->getBytesNoCopy())+16;
 *landing=Sentinel;clean(msiPage->getBytesNoCopy(),CpuPage);
 registerLine(direct);registerLine(global);
 dbi.w(MsiMask,0);dbi.w(MsiEnable,~0u);
 if(global.attached)parf.w(0x22c,ParfMsi0);
 if(dbi.r(MsiMask)||dbi.r(MsiEnable)!=~0u)return fail("MSI mask readback");
 if(!quietBoot)IOLog("PongWifi: DBI MSI target=%x PARF=%x poll fallback enabled\n",Target,parf.r(0x22c));
 return true;
}
void disarmMsi(){
 dbi.w(MsiMask,~0u);dbi.w(MsiEnable,0);parf.w(0x22c,0);parf.w(0x228,ParfMsi0);
 if(direct.attached)armcpu_spi_mask(direct.id,true);
 if(global.attached)armcpu_spi_mask(global.id,true);
}
void reportMsi(){
 if(!landing)return;
 clean(msiPage->getBytesNoCopy(),CpuPage);
 unsigned ctl=cfg.r(msiCap)>>16,offset=(ctl&0x80)?12:8;
 IOLog("PongWifi: EP MSI ctl=%x addr=%x:%x data=%x mask=%x sinkChanged=%u\n",
  ctl,offset==12?cfg.r(msiCap+8):0,cfg.r(msiCap+4),cfg.r(msiCap+offset)&65535,
  (ctl&0x100)?cfg.r(msiCap+offset+4):0,unsigned(*landing!=Sentinel));
 IOLog("PongWifi: SPI141=%u bits=%08x SPI140=%u bits=%08x PARF=%u poll=%u bits=%08x\n",
  counter(&direct.hits),counter(&direct.bits),counter(&global.hits),counter(&global.bits),
  counter(&parfSeen),pollCount,pollBits);
}
