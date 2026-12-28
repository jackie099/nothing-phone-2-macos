// The display's own route check (PongDpuPlan.h) with the sensor DSP's stream group added in every slot and bank it may pick.
#include <cstdio>
#include <cstdint>
#include <cstddef>
#include "PongDpuPlan.h"
using namespace PongDpu;
int main(){unsigned n=0,bad=0;
 for(unsigned slot=4;slot<110;slot++)for(unsigned bank=8;bank<72;bank++){
  Route r{};bool ok=r.add(0,0x80000000,73)&&r.add(3,0x80000000|Mask<<16|Sid,3)&&r.add(110,0x800005a3,7)&&r.add(111,0x800005b6,6)&&r.add(112,0x800000e0,74);
  ok=ok&&r.add(slot,0x80000541,bank)&&r.ok()&&r.group==3&&r.bank==3;n++;bad+=!ok;}
 printf("%u placements, %u refused by the display\n",n,bad);return bad!=0;}
