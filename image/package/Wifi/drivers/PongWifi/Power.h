// SPDX-License-Identifier: BSD-2-Clause-Patent
// DRV2 v2.7.0. Use only active slots and copy the transaction protocol
// from TouchPower.h. The GPU and touch workers have finished voting.
Window rsc;
constexpr unsigned irqReg=0xd00;
bool idle(unsigned slot) {
 unsigned t=irqReg+slot*0x2a0;
 return rsc.r(t+0x18)==1 && !rsc.r(t+0x14) && !rsc.r(t+0x1c) && !(rsc.r(irqReg+4)&(1u<<slot));
}
extern "C" bool pong_adsp_take_tcs(void);
extern "C" void pong_adsp_drop_tcs(void);
struct AdspWifiLease {
    bool held=pong_adsp_take_tcs();
    ~AdspWifiLease() {if (held) pong_adsp_drop_tcs();}
};
bool tx(unsigned addr,unsigned data,unsigned *response=nullptr) {
 AdspWifiLease lease;
 if(!lease.held)return fail("DRV2 transaction timeout");
 if(cancel()||!desktopReady())return fail("vote cancelled or desktop ownership changed");
 unsigned slot=3;
 for(unsigned i=0;i<3;i++) {
  if(!rsc.r(irqReg+i*0x2a0+0x18)||(rsc.r(irqReg+i*0x2a0+0x14)&(1u<<24)))return fail("DRV2 peer busy");
  if(idle(i))slot=i;
 }
 if(slot==3)return fail("DRV2 no free active TCS");
 unsigned base=irqReg+slot*0x2a0,bit=1u<<slot;
 unsigned irq=rsc.r(irqReg),mask=rsc.r(base+0x10),cmd[3];
 for(unsigned i=0;i<3;i++)cmd[i]=rsc.r(base+0x30+4*i);
 if(irq==~0u||mask==~0u||!idle(slot)||!desktopReady())return false;
 auto set=[](unsigned off,unsigned v) {
  rsc.w(off,v);
  for(unsigned k=0;k<50;k++){if(rsc.r(off)==v)return true;IODelay(2);}
  IOLog("PongWifi: DRV2 mismatch +%x want=%x\n",off,v);return false;
 };
 const unsigned op=response?0x108:0x10108;
 bool staged=set(irqReg,irq&~bit)&&set(base+0x30,op)&&set(base+0x34,addr)&&
   (response||set(base+0x38,data))&&idle(slot)&&rsc.r(base+0x30)==op&&
   rsc.r(base+0x34)==addr&&(response||rsc.r(base+0x38)==data)&&set(base+0x10,1)&&
   set(base+0x1c,1)&&!(rsc.r(irqReg+4)&bit)&&set(base+0x14,1u<<16);
 if(staged) {
  bool progress=(rsc.r(base+0x3c)&0x10100)!=0x10100,done=false;
  rsc.w(base+0x14,(1u<<16)|(1u<<24));
  for(unsigned i=0;i<10000;i++) {
   unsigned busy=rsc.r(base+0x18),status=rsc.r(base+0x3c);
   if(busy==~0u||status==~0u)break;
   if(!busy||(status&0x10100)!=0x10100)progress=true;
   else if(progress||(rsc.r(irqReg+4)&bit)){done=true;break;}
   IODelay(10);
  }
  if(!done||rsc.r(base+0x1c)!=1||rsc.r(base+0x34)!=addr||
     (rsc.r(base+0x14)&~(1u<<24))!=(1u<<16)) {
   IOLog("PongWifi: DRV2 TCS%u uncertain addr=%x, retained\n",slot,addr);return false;
  }
  if(response)*response=rsc.r(base+0x40);
  if(!set(base+0x14,1u<<16))return false;
 }
 if(!rsc.r(base+0x18)||(rsc.r(base+0x14)&~(1u<<16))||!set(base+0x14,0)||!set(base+0x1c,0))return false;
 if(staged)rsc.w(irqReg+8,bit);
 if(!idle(slot))return false;
 for(unsigned i=0;i<3;i++)if(!set(base+0x30+4*i,cmd[i]))return false;
 return set(base+0x10,mask)&&(rsc.r(irqReg)&~bit)==(irq&~bit)&&set(irqReg,irq)&&staged;
}
struct Resource {unsigned addr,aux,len;};
// Converter modes as the stock system leaves them (its PMIC registers, read under Android with the screen on and dark): these three choose
// between full and saving operation themselves (6), all other rails of the radio stay in full operation (7). Full operation of the
// three costs about 40 mW at rest.
unsigned railMode(const char *name){
 static const char *const own[]={"smpb10","smpb12","smpc1"};
 for(unsigned i=0;i<3;i++)if(!strncmp(name,own[i],8))return 6;
 return 7;
}
bool lookup(const char *key,unsigned type,Resource &res) {
 char name[8]={};
 if(strlcpy(name,key,sizeof name)>=sizeof name)return false;
 res={};
 for(unsigned h=8;h<136;h+=16){
  unsigned header=db.r(h),meta=db.r(h+4);
  if(!(header&65535))break;
  if((header&65535)!=type)continue;
  unsigned off=144+(header>>16),aux=144+(meta&65535),count=meta>>16;
  if((off&3)||!count||count>(db.n-off)/24)return false;
  for(unsigned i=0;i<count;i++,off+=24){
   unsigned id[]={db.r(off),db.r(off+4)};
   if(memcmp(id,name,8))continue;
   unsigned details=db.r(off+20);
   if(res.addr)return false;
   res={db.r(off+16),aux+(details>>16),details&65535};
   if((res.addr>>16)!=type || (res.addr&3) || res.aux+res.len>db.n)return false;
  }
 }
 return res.addr!=0;
}
bool supplies() {
 if((!db.v&&!db.open(0x80860000,0x20000))||(!rsc.v&&!rsc.open(0x17a20000,0x10000))||
    !db.r(0)||db.r(0)==~0u||db.r(4)!=0x0c0330db||rsc.r(0)!=0x20700||
    rsc.r(12)==~0u||((rsc.r(12)>>12)&63)<8||!(rsc.r(12)>>27))return fail("cmd-db/DRV2 identity");
 Resource rails[9],xo,sn;
 static_assert(sizeof(kPongWifiRails)/sizeof(*kPongWifiRails)==9);
 for(unsigned i=0;i<9;i++){
  auto &r=kPongWifiRails[i];
  if(!lookup(r.name,4,rails[i])||(rails[i].addr&15)||r.mv>r.maxMv)return fail("VRM identity");
  for(unsigned j=0;j<i;j++)if(rails[i].addr==rails[j].addr)return fail("VRM alias");
 }
 if(!lookup("xo.lvl",3,xo)||!lookup("SN7",5,sn)||sn.len<8||(sn.aux&3))return fail("XO/SN7 identity");
 unsigned unit=db.r(sn.aux),width=db.r(sn.aux+4)&65535;
 if(!unit||!width)return fail("SN7 geometry");
 for(unsigned i=0;i<9;i++) {
  auto &r=kPongWifiRails[i];unsigned a=rails[i].addr,mv=0,en=0;
  if(!tx(a,0,&mv)||mv==~0u||!tx(a+4,0,&en)||en==~0u)return fail("VRM read");
  mv&=8191;
  if(!quietBoot)IOLog("PongWifi: rail %s base=%x before=%u floor=%u mV enabled=%u\n",r.name,a,mv,r.mv,en&1);
  // Never energize a stale inherited setting. Preserve a higher live
  // consumer within the board range without voting its voltage ourselves.
  if(mv>r.maxMv)return fail("VRM above board ceiling");
  const bool inherited=(en&1)&&mv>r.mv;
  const unsigned target=inherited?mv:r.mv;
  if((!inherited&&!tx(a,r.mv))||!tx(a,0,&mv)||mv==~0u||(mv&8191)!=target)
   return fail("VRM setpoint before enable");
  if(!tx(a+8,railMode(r.name))||!tx(a+4,1))return fail("VRM vote");
  IOSleep(2);
  if(!tx(a,0,&mv)||!tx(a+4,0,&en)||mv==~0u||en==~0u||!(en&1)||(mv&8191)!=target)
   return fail("VRM enable/voltage readback");
 }
 // Keep the live GPU's ARC MX/CX floors. Vote only XO and PCIe SN7.
 uint64_t n=((2000000ull*width+15)/16*1000+unit-1)/unit;
 unsigned x=n>0x3fff?0x3fff:unsigned(n);
 if(!x||!tx(xo.addr,3)||!tx(sn.addr,0x60000000|(x<<14)|x))return fail("XO/SN7 vote");
 log(6,"DRV2 WLAN rails and PCIe clocks acknowledged");return true;
}
