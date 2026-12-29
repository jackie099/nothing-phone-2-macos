/* SPDX-License-Identifier: GPL-2.0-only
 * Pong eUSB2 board sequence adapted from NothingOSS SM8475
 * drivers/usb/phy/phy-msm-snps-eusb2.c and repeater-i2c-eusb2.c.
 * Copyright (c) 2021-2022, Qualcomm Innovation Center, Inc.
 * Rail names, QUP5, NXP parameters and addresses are Pong REC DT values.
 *
 * Chengdong-Yu/UniXNU-pong 2e2665f drivers/PongUsb/PongUsbPhy.h, included by PongHostRole.h inside namespace PongUsb. Only used while the
 * port is switched to host and back. What is different from there, and why:
 *  - No rail and XO votes. The firmware's keep running for our device mode, and the PHY shares L5B and L10C with the root's UFS.
 *  - The power domain and the clocks are checked, never switched on: our device mode has not started without them.
 *  - Shared registers (the QUP votes, the two pads) are only written when they differ. Only the page with the two pads is mapped,
 *    because GPIO 28-31 belong to TrustZone and reading them resets the phone.
 *  - Mapped with the pages and the SPMI functions that PongUsb.cpp has already.
 * QUP5 is shared with the lights on the back: whoever uses it holds pong_qup5_lock (Lights/PongLights.c) and sets the engine up anew.
 */
struct Qup5Owner {
 bool locked;
 Qup5Owner():locked(pong_qup5_lock()){}
 ~Qup5Owner(){if(locked)pong_qup5_unlock();}
};
static Map usbPins;
static Map &usbRepeaterBus=qup;
static GeniI2c repeater;
static bool boardRepeaterReady;
static constexpr unsigned UsbPowerDomain = 0x49004;
static constexpr unsigned Usb2PhyReset = 0x22000;
static constexpr unsigned UsbClocks[] = {0x49018,0x49020,0x49024,0x49084,0x49088,0x9c00c};
static uint64_t phyNow() {
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000000;
}
static bool phyFail(const char *reason) {IOLog("PongUSB: board PHY unavailable: %s\n",reason);return false;}
static bool phyWait(Map &m,unsigned off,uint32_t mask,uint32_t value,unsigned ms) {
 const uint64_t end=phyNow()+ms;
 do{if((m.r(off)&mask)==value)return true;IOSleep(1);}while(phyNow()<end);return false;
}
static bool phyMask(unsigned off,uint32_t mask,uint32_t value) {
 off+=0x3000; // hsphy@88e3000 in the 16 KiB page at 88e0000
 phy.w(off,(phy.r(off)&~mask)|(value&mask));return (phy.r(off)&mask)==(value&mask);
}
static bool repeaterTransfer(bool read,uint8_t reg,uint8_t value=0,uint8_t *out=nullptr) {
 if(read?geni_i2c_start_read(&repeater,reg):geni_i2c_start_write(&repeater,reg,value))return false;
 for(unsigned phase=0;phase<3;phase++) {
  const uint64_t end=phyNow()+20;
  do{int result=geni_i2c_poll(&repeater);
   if(result==GeniDone){if(out)*out=repeater.data;return true;}
   if(result==GeniFailed)return false;IODelay(20);
  }while(phyNow()<end);
  if(geni_i2c_timeout(&repeater)!=GeniPending)break;
 }
 return false;
}
static bool programRepeaterTuning() {
 const uint8_t params[][2]={{6,0x40},{7,0x22},{8,0x64}};
 for(const auto &param:params) {
  uint8_t got=0;
  if(!repeaterTransfer(false,param[0],param[1])||!repeaterTransfer(true,param[0],0,&got)||got!=param[1])
   return false;
 }
 return true;
}
static bool programEusb2Phy() {
 if((gcc.r(Usb2PhyReset)&1u)||(gcc.r(0x7a000)&1u))return phyFail("eUSB2/AHB reset still asserted");
 if(!phy.open(0x88e0000,0x4000))return phyFail("eUSB2 mapping");
 const unsigned program[][3]={
  {0x94,2,2},{0x50,2,2},{0x54,9,9},{0x130,4,4},{0x98,0x40,0},{0xb8,1,1},
  {0x54,0x70,0},{0x5c,0xff,0x90},{0x60,0xf,1},{0x60,0xf0,0},
  {0x58,0xfe,2},{0x68,0xfc,0x20},{0x68,3,1},{0x6c,0x1f,0x10},
  {0x70,7,0},{0x6c,0xc0,0x40},{0x64,0x10,0x10},{0x64,0xc,0xc},
  {0x7c,0x07,0x00},{0x7c,0x60,0x40},{0x7c,0x18,0x08},{0x78,0x38,0x18},{0x78,0xc0,0x00},
  {0x3c,1,1},{0x54,2,2},{0x54,4,0},{0x50,2,0},{0x64,8,0}
 };
 for(const auto &write:program)if(!phyMask(write[0],write[1],write[2]))return phyFail("eUSB2 program did not latch");
 IOSleep(2);
 return true;
}
static bool prepareRepeaterBusLocked() {
 // QUP0 SE5 is shared on Pong. Reuse its I2C microcode and leave all other
 // engines/pins alone: the Type-C switch is another device on this bus.
 constexpr unsigned qupVotes=(1u<<6)|(1u<<7)|(1u<<15);
 if((gcc.r(0x62008)&qupVotes)!=qupVotes)gcc.w(0x62008,gcc.r(0x62008)|qupVotes);
 const unsigned qupClocks[]={0x27004u,0x27008u,0x27610u};
 for(unsigned off:qupClocks) {
  // BRANCH_HALT_VOTED: HWCG may keep CLK_OFF set while idle. The branch
  // opens on a bus request, as on the working Pong amp QUP owner. Requiring
  // CLK_OFF=0 rejects a valid 0x80000002 AHB clock (seen in REC).
  bool available=false;
  const uint64_t end=phyNow()+100;
  do{unsigned value=gcc.r(off);if(!(value&(1u<<31))||(value&2u)){available=true;break;}IOSleep(1);}while(phyNow()<end);
  if(!available){IOLog("PongUSB: QUP clock off=%x value=%x vote=%x\n",off,gcc.r(off),gcc.r(0x62008));return phyFail("repeater QUP clock did not run");}
 }
 if((gcc.r(0x62008)&qupVotes)!=qupVotes)return phyFail("QUP5 vote did not latch");
 if(!usbRepeaterBus.open(0x994000,0x4000))return phyFail("QUP5 mapping");
 // Never steal a firmware transaction or replace the I2C microcode; one that is just ending may end.
 if(!phyWait(usbRepeaterBus,0x40,3u,0u,20))return phyFail("QUP5 transaction still active");
 if(((usbRepeaterBus.r(GENI_FW_REVISION)>>8)&255)!=GENI_PROTO_I2C)return phyFail("QUP5 is not running the I2C firmware");
 // Pong DT/cape pinctrl: QUP5 on GPIO206/207, function1, pull-up/2mA.
 // The USB firmware stop can restore those pads to GPIO; retain all other
 // pins on this shared wrapper and claim EGPIO only when advertised.
 constexpr unsigned pinPage=204; // the 16 KiB page with GPIO 204 to 207
 if(!usbPins.open(0xf100000+pinPage*0x1000,0x4000))return phyFail("QUP5 pin mapping");
 const unsigned pins[]={206,207};
 for(unsigned pin:pins) {
  unsigned off=(pin-pinPage)*0x1000,old=usbPins.r(off),cfg=(old&~0x3ffu)|3u|(1u<<2);
  if(old&(1u<<11))cfg|=1u<<12;
  if(old!=cfg)usbPins.w(off,cfg);
  if((usbPins.r(off)&0x3ffu)!=(cfg&0x3ffu))return phyFail("QUP5 pad did not latch");
 }
 // Match the real DFS table's XO/19.2MHz level, never guess a perf index.
 unsigned level=0xff;
 for(unsigned i=0;i<8;i++){unsigned cfg=gcc.r(0x27618+0x1c+4*i);if(((cfg>>8)&7)==0&&((cfg>>12)&3)==0&&(cfg&31)<=1){level=i;break;}}
 if(level==0xff)return phyFail("QUP5 has no 19.2MHz DFS level");
 usbRepeaterBus.w(0x28,usbRepeaterBus.r(0x28)|0x7f);usbRepeaterBus.w(0xe30,usbRepeaterBus.r(0xe30)|15);
 usbRepeaterBus.w(0x24,0x7f);usbRepeaterBus.w(0x20,1);usbRepeaterBus.w(0xe18,0);
 usbRepeaterBus.w(0x7c,level);usbRepeaterBus.w(GENI_CLK_CFG,0x21);
 usbRepeaterBus.w(GENI_SCL_COUNTERS,(5u<<20)|(11u<<10)|22);
 GeniIo io={[](void *,uint32_t o){return usbRepeaterBus.r(o);},
            [](void *,uint32_t o,uint32_t v){usbRepeaterBus.w(o,v);},nullptr};
 unsigned configuration=0;
 if(geni_i2c_prepare(&repeater,&io,0x4f,&configuration)) {
  IOLog("PongUSB: QUP5 inherited protocol/timing=%x\n",configuration);return phyFail("repeater I2C firmware/timing unavailable");
 }
 return true;
}
static bool prepareRepeaterLocked() {
 if(!prepareRepeaterBusLocked())return false;
 // An actual NXP response proves its inherited PM8350c GPIO7 reset has
 // released. Do not use guessed SPMI writes to force somebody else's GPIO.
 uint8_t revision=0,id[3]={};
 if(!repeaterTransfer(true,0x13,0,&revision)||!repeaterTransfer(true,0x14,0,&id[0])||
    !repeaterTransfer(true,0x15,0,&id[1])||!repeaterTransfer(true,0x16,0,&id[2])||
    ((!id[0]&&!id[1]&&!id[2])||(id[0]==255&&id[1]==255&&id[2]==255)))
  return phyFail("NXP repeater not responding; reset remains unowned");
 if(!programRepeaterTuning())return phyFail("NXP DT parameter rejected");
 boardRepeaterReady=true;
 IOLog("PongUSB: NXP repeater ready revision=%x id=%x:%x:%x\n",revision,id[0],id[1],id[2]);
 return true;
}

static bool readRepeaterStatusLocked(uint8_t &deviceStatus,uint8_t &linkStatus)
{
 return prepareRepeaterBusLocked() && repeaterTransfer(true,0x0f,0,&deviceStatus) &&
        repeaterTransfer(true,0x10,0,&linkStatus);
}

static bool pulseRepeaterReset(bool &releasedHigh)
{
 releasedHigh=false;
 constexpr unsigned ResetPpid=0x28e, Type=0x04, Subtype=0x05, Mode=0x40, Output=0x44, Enable=0x46;
 static PongSpmi::Window config, observer, channel, arbiter;
 static int apid=-1;
 unsigned owner=8;
 if(apid<0 && (!PongSpmi::lookup(arbiter,config,ResetPpid,apid,owner) || owner)) {apid=-1;return false;}
 if(!observer.open(PongSpmi::kObsrvr+0x20*unsigned(apid)) || !channel.open(PongSpmi::kChnls+0x1000*unsigned(apid)))return false;
 auto read=[&](unsigned reg,uint8_t &value) {return PongSpmi::read(observer,reg,value);};
 uint8_t type=0,subtype=0,mode=0,output=0,enable=0;
 if(!read(Type,type) || !read(Subtype,subtype) || !read(Mode,mode) ||
    !read(Output,output) || !read(Enable,enable))return false;
 if(type!=0x10 || subtype<0x10 || subtype>0x15 || (mode&3)==0 ||
    (mode&3)==3 || !(enable&0x80)) {
  IOLog("Pong USB host: PM8350C GPIO7 reset not inherited type=%#x:%#x mode=%#x out=%#x en=%#x\n",
        type,subtype,mode,output,enable);
  return false;
 }
 auto write=[&](uint8_t value,uint32_t &status,uint8_t &actual) {
  actual=0xff;
  channel.w(0x10,value);
  channel.w(0,Output<<4);
  for(unsigned tries=0;tries<20 && (status=PongSpmi::done(channel))==0x80000000u;tries++); // 20 ms in all
  return !status && read(Output,actual) && actual==value;
 };
 // Try more than once: the repeater must never be left held in reset, by us or by an attempt before.
 auto release=[&](uint8_t value,uint32_t &status,uint8_t &actual) {
  for(unsigned attempt=0;attempt<3;++attempt) {
   if(attempt)IOSleep(5);
   if(write(value,status,actual))return true;
  }
  return false;
 };
 const uint8_t softwareHigh=(output&~0x8fu)|0x80u;
 uint32_t assertStatus=0,releaseStatus=0;
 uint8_t assertValue=0xff,releaseValue=0xff;
 if(output!=softwareHigh && !release(softwareHigh,releaseStatus,releaseValue))return false;
 const bool asserted=write(softwareHigh&~0x80u,assertStatus,assertValue);
 IOSleep(2);
 releasedHigh=release(softwareHigh,releaseStatus,releaseValue);
 IOSleep(15);
 IOLog("Pong USB host: PM8350C GPIO7 reset original=%#x assert=%d(%x,%#x) release=%d(%x,%#x)\n",
       output,asserted,assertStatus,assertValue,releasedHigh,releaseStatus,releaseValue);
 return asserted && releasedHigh;
}

static bool waitRepeaterAutoLocked(unsigned timeoutMs)
{
 constexpr uint8_t LinkControl=0x02, Revision=0x13;
 const uint64_t deadline=phyNow()+timeoutMs;
 do {
  uint8_t revision=0,mode=0xff;
  if(phyWait(usbRepeaterBus,0x40,3u,0u,10) &&
     repeaterTransfer(true,Revision,0,&revision) && revision && revision!=0xff &&
     repeaterTransfer(true,LinkControl,0,&mode)) {
   if(mode) {
    (void)repeaterTransfer(false,LinkControl,0);
    IOSleep(2);
    mode=0xff;
    (void)repeaterTransfer(true,LinkControl,0,&mode);
   }
   if(!mode)return programRepeaterTuning() || phyFail("NXP tuning did not restore after reset");
  }
  IOSleep(5);
 }while(phyNow()<deadline);
 IOLog("Pong USB host: NXP wait timeout error=%u irq=%#x bus=%#x\n",
       repeater.error,repeater.error_status,usbRepeaterBus.r(0x40));
 return false;
}

static bool resetRepeaterForRoleChangeLocked()
{
 constexpr uint8_t ResetControl=0x01, LinkControl=0x02;
 if(!boardRepeaterReady)return phyFail("NXP role-change reset unavailable");
 if(!prepareRepeaterBusLocked())return false;
 // Fast path: a repeater that answers and is not stuck in the device role (1) keeps
 // its automatic dual role without a disruptive reset pulse.
 uint8_t device=0,link=0,revision=0,mode=0xff;
 if(repeaterTransfer(true,0x13,0,&revision) && revision && revision!=0xff &&
    repeaterTransfer(true,0x0f,0,&device) && repeaterTransfer(true,0x10,0,&link) &&
    repeaterTransfer(true,LinkControl,0,&mode)) {
  if((device&3u)!=1u && !mode)return programRepeaterTuning() || phyFail("NXP tuning failed");
  if(mode) {
   (void)repeaterTransfer(false,LinkControl,0);
   IOSleep(2);
  }
 }
 // The reset pin first; the chip's own reset over I2C only if that did not bring it back.
 bool releasedHigh=false;
 const bool pulsed=pulseRepeaterReset(releasedHigh);
 if((pulsed || releasedHigh) && prepareRepeaterBusLocked() && waitRepeaterAutoLocked(200))return true;
 if(prepareRepeaterBusLocked()) {
  const bool acknowledged=repeaterTransfer(false,ResetControl,1);
  IOLog("Pong USB host: NXP soft reset ack=%d GENI error=%u irq=%#x\n",
        acknowledged,repeater.error,acknowledged?0:repeater.error_status);
  IOSleep(10);
  if(prepareRepeaterBusLocked() && waitRepeaterAutoLocked(200))return true;
 }
 return phyFail("NXP did not return to automatic mode");
}

static bool resetRepeaterForRoleChange()
{
 Qup5Owner bus;
 return bus.locked && resetRepeaterForRoleChangeLocked();
}

static bool hostPhyPowered()
{
 Qup5Owner bus;
 if(!bus.locked || (!boardRepeaterReady && !prepareRepeaterLocked()))return false;
 if(!(gcc.r(UsbPowerDomain)&(1u<<31)))return phyFail("USB30 GDSC off at Host handoff");
 for(unsigned clock:UsbClocks) // the two AXI clocks may be off while idle, see votedOn()
  if(!votedOn(gcc.r(clock)) && !phyWait(gcc,clock,0x80000001u,1u,100))return phyFail("USB clock off at Host handoff");
 uint8_t deviceStatus=0,linkStatus=0;
 if(!readRepeaterStatusLocked(deviceStatus,linkStatus)) {
  IOLog("Pong USB host: NXP status read failed error=%u irq=%#x; attempting recovery\n",repeater.error,repeater.error_status);
  if(!resetRepeaterForRoleChangeLocked() || !readRepeaterStatusLocked(deviceStatus,linkStatus))return phyFail("NXP repeater status unavailable");
 }
 IOLog("Pong USB host: board power ready, NXP device=%#x link=%#x\n",deviceStatus,linkStatus);
 return true;
}

static bool reinitializeHostPhy()
{
 const uint32_t initial=gcc.r(Usb2PhyReset);
 if(initial&1u)return phyFail("eUSB2 reset already owned");
 gcc.w(Usb2PhyReset,initial|1u);
 IODelay(125);
 gcc.w(Usb2PhyReset,initial);
 return programEusb2Phy();
}
