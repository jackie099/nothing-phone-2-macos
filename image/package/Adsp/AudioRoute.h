// SPDX-License-Identifier: BSD-2-Clause-Patent
// Same 36-bit S1 regime as Touch/GpiMemory.h. 4K walker, 16K XNU.
constexpr unsigned CpuPage=16384, Leaf=4096, Sid=0x1801;
constexpr unsigned Groups=113, Fault=0x20000, FsrMask=0xc00001fe;
constexpr unsigned smr(unsigned i){return 0x800+4*i;}
constexpr unsigned s2cr(unsigned i){return 0xc00+4*i;}
constexpr unsigned cbar(unsigned i){return 0x1000+4*i;}
constexpr unsigned attr(unsigned i){return 0x1800+4*i;}
constexpr unsigned context(unsigned i){return (128+i)*4096;}
unsigned slot,bank;
bool liveRoute,parked;
bool allowed(unsigned o,bool writing) {
 if((o&3)||o>=smmu.n)return false;
 if(!writing&&(o==0||o==0x20||o==0x24||o==0x28||o==0x48||
   (o>=smr(0)&&o<smr(Groups))||(o>=s2cr(0)&&o<s2cr(Groups))))return true;
 if(!slot||slot>=110||bank<8||bank>=72)return false;
 return o==smr(slot)||o==s2cr(slot)||o==cbar(bank)||o==attr(bank)||o/4096==128+bank;
}
bool get(unsigned off,unsigned &v) {
 if(!allowed(off,false)||pong_touch_ld32(uintptr_t(smmu.v)+off,&v)){
  IOLog("pong-audio: SMMU read denied +%x\n",off);return false;}
 return true;
}
bool expect(unsigned off,unsigned want,unsigned mask=~0u) {
 unsigned v;
 if(!get(off,v))return false;
 if((v&mask)==want)return true;
 IOLog("pong-audio: SMMU +%x want=%x got=%x mask=%x\n",off,want,v,mask);return false;
}
bool put(unsigned o,unsigned v) {
 return allowed(o,true)&&!pong_touch_st32(uintptr_t(smmu.v)+o,v);
}
bool wide(unsigned reg,uint64_t v,bool store) {
 unsigned off=context(bank)+reg;
 uint64_t r;
 return (reg==0x20||reg==0x28)&&allowed(off,true)&&
  (!store||!pong_touch_st64(uintptr_t(smmu.v)+off,v))&&
  !pong_touch_ld64(uintptr_t(smmu.v)+off,&r)&&r==v;
}
bool anchors() {
 return desktopReady()&&expect(0x20,0x4c017e71)&&expect(0x24,0x6000004b)&&expect(0x28,0x5111)&&
   expect(0,0x200406,~0xf0000u)&&expect(0x48,0)&&
   expect(smr(0),0x80000000)&&expect(s2cr(0),73)&&expect(smr(112),0x800000e0)&&expect(s2cr(112),74)&&
   expect(smr(111),0x800005b6)&&expect(s2cr(111),6)&&expect(smr(110),0x800005a3)&&expect(s2cr(110),7);
}
bool survey(bool discover,bool routed=false) {
 if(!anchors())return false;
 bool used[72]={};
 if(discover)slot=bank=0;
 for(unsigned i=109;i;i--){
  unsigned m,r;
  if(!get(smr(i),m)||m==~0u)return false;
  if(!discover&&slot==i) {
   if(m!=(routed?(0x80000000|Sid):0)||!expect(s2cr(i),routed?bank:Fault))return false;
  } else if(m>>31) {
   if(!((m^Sid)&65535&~(m>>16&32767)))return fail("overlapping audio SID");
   if(!get(s2cr(i),r)||(r&0x30000)==0x30000)return false;
   if(!(r&0x30000)&&(r&255)<72)used[r&255]=true;
  } else if(discover&&!slot&&!m&&get(s2cr(i),r)&&r==Fault)slot=i;
 }
 if(!slot)return fail("no FAULT slot");
 if(!discover)return !used[bank];
 for(bank=8;bank<72;bank++){
  unsigned a,b,s,f;
  if(used[bank]||!get(cbar(bank),a)||a||!get(attr(bank),b)||b||
    !get(context(bank),s)||(s&0x61)||!get(context(bank)+0x58,f)||(f&FsrMask))continue;
  cbOffset=context(bank);
  IOLog("pong-audio: S1 plan SID=1801 slot=%u CB%u\n",slot,bank);return true;
 }
 return fail("no empty S1 bank");
}
constexpr uint64_t Tag=uint64_t(Sid)<<48;
bool image(bool enabled) {
 unsigned cb=context(bank);
 return expect(cbar(bank),0x1f300)&&expect(attr(bank),1)&&expect(cb+0x10,0x38011,~0x60u)&&
  expect(cb+0x30,0x809c351c)&&wide(0x20,tablePa|Tag,false)&&wide(0x28,Tag,false)&&
  expect(cb+0x38,0xff44)&&expect(cb+0x3c,0)&&expect(cb+0x58,0,FsrMask)&&
  expect(cb,enabled?0x21:0,enabled?~0x1006u:~0u);
}
bool syncAsid() {
 if(!put(cbOffset+0x610,Sid)||!put(cbOffset+0x7f0,~0u))return false;
 for(unsigned i=0;i<4000;i++) {
  unsigned v;
  if(!get(cbOffset+0x7f4,v)||v>1)return false;
  if(!v){__asm__ volatile("dsb sy":::"memory");return true;}
  IODelay(5);
 }
 return false;
}
bool install() {
 unsigned cb=context(bank);
 // Only reuse our own disabled, unreferenced bank, under the route lease.
 // A new owner of either the SMR or the bank fails this check before writes.
 if(!survey(false)||!expect(cbar(bank),parked?0x1f300:0)||!expect(attr(bank),parked?1:0)||
    !expect(cb,0,parked?~0u:0x61u)||!expect(cb+0x58,0,FsrMask))return false;
 if(parked && (!wide(0x20,0,false)||!wide(0x28,0,false)||!expect(cb+0x10,0x38011,~0x60u)||
    !expect(cb+0x30,0x809c351c)||!expect(cb+0x38,0xff44)||!expect(cb+0x3c,0)))return false;
 if(!put(cb,0)||!expect(cb,0)||(!parked&&(!put(attr(bank),1)||!put(cbar(bank),0x1f300)))||
    !put(cb+0x10,0x38011)||!put(cb+0x30,0x809c351c)||!wide(0x20,tablePa|Tag,true)||
    !wide(0x28,Tag,true)||!put(cb+0x38,0xff44)||!put(cb+0x3c,0)||
    !image(false)||!syncAsid()||!image(false)||!survey(false)||!put(cb,0x1027)||!image(true))return false;
 if(!survey(false)||!put(s2cr(slot),bank)||!expect(s2cr(slot),bank)||!expect(smr(slot),0)||
    !anchors()||!put(smr(slot),0x80000000|Sid))return false;
 parked=false;liveRoute=true;
 return survey(false,true)&&image(true);
}
bool withdraw() {
 if(!liveRoute)return true;
 if(!survey(false,true)||!put(smr(slot),0)||!expect(smr(slot),0)||!expect(s2cr(slot),bank)||
    !put(s2cr(slot),Fault)||!survey(false)||!put(cbOffset,0)||!expect(cbOffset,0)||!syncAsid())return false;
 // Same final writes as the successful one-shot. Leave CBAR/CBA2R alone.
 if(!wide(0x20,0,true)||!wide(0x28,0,true))return false;
 liveRoute=false;parked=true;
 return true;
}
