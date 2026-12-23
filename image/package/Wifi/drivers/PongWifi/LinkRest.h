// SPDX-License-Identifier: BSD-2-Clause-Patent
// The PCIe link between phone and radio rests while nothing is said (ASPM L1 and its substates), as Linux and the stock system let it.
// Included by PongWifiPlatform.cpp. Both ends offer all of it; nothing is switched on that one of them does not name in its capabilities.
// Values: L1.2 only for pauses above 153.6 us (stock device tree: qcom,l1-2-th-value 150, scale 2 = 1024 ns), time to power on 10 us
// (both ends' reset value 0x28), common mode restore time from the capabilities. No L0s (stock: qcom,no-l0s-supported).
bool linkRests;
unsigned standardCap(const Window &w,unsigned id){
 unsigned at=w.r(0x34)&0xfc;
 for(unsigned n=0;at>=0x40&&n<48;n++){const unsigned v=w.r(at);if((v&255)==id)return at;at=v>>8&0xfc;}
 return 0;
}
unsigned extendedCap(const Window &w,unsigned id){
 unsigned at=0x100;
 for(unsigned n=0;at>=0x100&&at<0x1000&&n<48;n++){const unsigned v=w.r(at);if((v&0xffff)==id)return at;at=v>>20&0xffc;}
 return 0;
}
// True: as asked. False: one end has no such capability, and nothing was changed.
bool linkRest(bool on){
 const unsigned r=standardCap(dbi,0x10),e=standardCap(cfg,0x10),rs=extendedCap(dbi,0x1e),es=extendedCap(cfg,0x1e);
 if(!r||!e||!rs||!es||!(dbi.r(r+0xc)>>11&1)||!(cfg.r(e+0xc)>>11&1))return false;
 const auto change=[](Window &w,unsigned at,unsigned clear,unsigned set){w.w(at,(w.r(at)&~clear)|set);};
 // L1 itself: the phone's end first when it begins, the radio's end first when it stops
 if(!on){
  change(cfg,e+0x10,3,0);change(dbi,r+0x10,3,0);
  change(cfg,es+8,15,0);change(dbi,rs+8,15,0);
 }else{
  const unsigned ours=dbi.r(rs+4),its=cfg.r(es+4),both=ours&its&15;
  const unsigned restore=((ours>>8&255)>(its>>8&255)?ours:its)&0xff00,threshold=2u<<29|150u<<16;
  change(cfg,es+12,0xfb,0x28);change(dbi,rs+12,0xfb,0x28);
  change(dbi,rs+8,0xe3ffff00u,threshold|restore);change(cfg,es+8,0xe3ff0000u,threshold);
  change(dbi,r+0x28,0,1u<<10);change(cfg,e+0x28,0,1u<<10); // latency messages
  change(dbi,rs+8,0,both);change(cfg,es+8,0,both);
  change(dbi,r+0x10,3,2);change(cfg,e+0x10,3,2);
 }
 linkRests=on;
 return true;
}
// Two bits each: how often of `looks` the port's state machine was awake (L0) or in L1. Reads the phone's end only.
unsigned linkAwake,linkAsleep;
void linkLook(){
 if(!linkRests)return;
 const unsigned s=dbi.r(0x728)&63;
 __atomic_fetch_add(s==0x14?&linkAsleep:&linkAwake,1u,__ATOMIC_RELAXED);
}
