// SPDX-License-Identifier: BSD-2-Clause-Patent
// Infrastructure control for 26C5035r. Wire constants, layouts and events
// adapted from UniXNU-sheng 358df514 package/WifiNet.cpp and WifiScan.h.
// Included inside the PongWifi dispatcher namespace. Callers hold only the
// snapshot lock. No Linux, firmware, KEV, VFS or DLIL operations under it.
#include "WifiScanResult.h"
#include "LinkNow.h"
#include "ScanWant.h"
#include "WifiScanChannels.h"
#include "WifiScanPolicy.h"
extern "C" {
void nw_wifi_country_get(char *);
int pong_air_event(unsigned,void *,unsigned);
#include "AirBoot.h"
extern unsigned pong_air_counts[7],pong_awdl;
int nw_wifi_connect_pmk(const uint8_t *,size_t,const uint8_t *,const uint8_t *);
int nw_wifi_connect_open(const uint8_t *,size_t,const uint8_t *);
int nw_wifi_sae(void);
unsigned nw_wifi_channels(uint16_t *,unsigned);
void nw_wifi_current(nw_bss_info *);
}
namespace Air {
enum : int {
 Name=1,Auth=2,Channel=4,PowerSave=5,Rate=8,Peer=9,Scan=10,Row=11,Caps=12,
 State=13,Phy=14,Mode=15,Rssi=16,Noise=17,Power=19,Associate=20,Result=21,
 Leave=22,Channels=27,Deauth=29,Driver=43,Hardware=44,Country=51,Mcs=57,Multiple=86,
 Clear=90,Current=103,ChannelsInfo=207,HardwareChannels=254,Abort=382,
 More=94,NoMore=95,Gateway=450,Allow=552,Cleanup=560,Connection=563
};
struct Target {
 uint32_t length;
 uint8_t name[32],peer[6],unused[2];
 uint32_t version,bytes,cipher;
 uint16_t flags,index;
 uint8_t credential[64];
};
// 26C5035r _bsd_80211_event_callback (0x37). ControllerMonitor
// requires 248 bytes. Offsets 0x00..0x18 are words, 0x1c is a C string.
struct DriverEvent {
 uint32_t version,flags,available,eventID,reason,subreason,minor;
 char text[220];
};
static_assert(sizeof(DriverEvent)==248 && __builtin_offsetof(DriverEvent,available)==8 &&
              __builtin_offsetof(DriverEvent,text)==28);
struct AssocEvent {
 uint8_t attempts[10][52];
 uint32_t reserved[2],reason,result,valid;
 uint8_t peer[6],pad[2];
};
struct LinkEvent {
 uint8_t down,pad[3];
 int32_t rssi;
 uint16_t snr,noise;
 uint8_t spare[4],lost,unused[3];
 uint32_t reason,subreason,reserved;
};
static_assert(sizeof(Target)==124 && __builtin_offsetof(Target,credential)==60);
static_assert(sizeof(AssocEvent)==548 && __builtin_offsetof(AssocEvent,result)==0x214);
static_assert(sizeof(LinkEvent)==32 && sizeof(sheng_wifi_scan_result)==0x8e8);
static_assert(__builtin_offsetof(sheng_wifi_scan_result,timestamp)==0x8d0);

void wipe(void *p,unsigned size) {
 auto out=static_cast<volatile uint8_t *>(p);
 while(size--)*out++=0;
}
uint32_t word(const uint8_t *p) {uint32_t v;memcpy(&v,p,4);return v;}
uint64_t continuous() {
 uint64_t ns=0;
 absolutetime_to_nanoseconds(mach_continuous_time(),&ns);
 return ns;
}
void count(unsigned i){__atomic_fetch_add(pong_air_counts+i,1u,__ATOMIC_RELAXED);}
void note(PongAirMetric i){__atomic_fetch_add(pong_air_boot_counts+i,1u,__ATOMIC_RELAXED);}
void post(unsigned e,void *ptr=nullptr,unsigned n=0){
 int error=pong_air_event(e,ptr,n);
 count(error?6:5);
 if(e==55)note(error?AirAvailableError:AirAvailable);
 if(e==10 && !error)note(AirScanDone);
}
IOLock *lock;
struct Guard {
 Guard(){IOLockLock(lock);}
 ~Guard(){IOLockUnlock(lock);}
};
struct View {
 bool on,stopped,up,scanning,powerEvent,resume,disconnect,scan,afterLeave;
 bool queued,started,modern,client;
 bool away; // the radio is being started again (Restart.h)
 bool slept; // switched off by a system sleep, not by the owner
 unsigned result,connection,rows,generation,channelCount;
 uint64_t captured,submitted;
 uint16_t channels[128];
 nw_scan_want want;
 Target target;
 nw_bss_info current,list[48];
};
View view;
struct ChannelsReply {uint32_t version,count;sheng_wifi_channel items[401];uint32_t zero;};
static_assert(sizeof(ChannelsReply)==4824);
// Flags as in UniXNU-sheng's WifiLink.h: 8 2.4 GHz, 0x10 5 GHz, and the width.
sheng_wifi_channel channel(unsigned f,unsigned width=20){
 return {1,f==2484?14u:f<2500?(f-2407)/5:f<5000?(f-4000)/5:(f-5000)/5,
         (f<2500?8u:0x10u)|(width==160?0x800u:width==80?0x400u:width==40?4u:2u)};
}
bool valid(const nw_bss_info &b){
 return b.ssid_len<=32 && b.ie_len<=sizeof b.ie && !(b.bssid[0]&1) &&
        ((b.freq_mhz>=2412 && b.freq_mhz<=2484) || (b.freq_mhz>=5000 && b.freq_mhz<5925));
}
void row(uint8_t *data,unsigned room,const nw_bss_info &b,unsigned age,uint64_t ns,unsigned width=20) {
 // Build in the 0x3c00 kernel scratch space, return only the requested prefix.
 auto &r=*reinterpret_cast<sheng_wifi_scan_result *>(data);
 memset(&r,0,sizeof r);
 r.version=1;r.ch=channel(b.freq_mhz,width);r.rssi=b.signal_dbm;
 r.noise_known=1;r.noise=-95;r.snr=r.rssi>-95?r.rssi+95:0;
 r.beacon_interval=b.beacon_int;r.capability=b.caps;
 memcpy(r.bssid,b.bssid,6);r.ssid_length=b.ssid_len;memcpy(r.ssid,b.ssid,b.ssid_len);
 // Both the station limit and a short client buffer can split the
 // last IE. Do not let a torn tail invalidate an earlier complete RSN.
 unsigned limit=sheng_wifi_scan_elements_room(room);
 if(limit>b.ie_len)limit=b.ie_len;
 unsigned whole=0;
 while(whole+2<=limit && whole+2u+b.ie[whole+1]<=limit)whole+=2u+b.ie[whole+1];
 sheng_wifi_scan_result_stamp(&r,b.ie,whole,age,ns,room);
}
int submit(int type,uint32_t n,uint8_t *p,unsigned *cursor){
 auto &v=view;
 if(type==Power){
  if(n<12 || word(p+8)>1)return EINVAL;
  v.on=word(p+8)!=0;
  v.slept=false;
  note(v.on?AirPowerOn:AirPowerOff);
  if(!v.on && !v.away){
   // An idle power cycle suspends discovery. Only a real peer or
   // pending association needs teardown. Latch even a sub-tick cycle.
   unsigned pnow=counter(&phase);
   v.resume=!v.disconnect && !v.up && !v.started && !v.queued &&
            (pnow==5 || pnow==6 || pnow==14);
   v.disconnect=!v.resume;
   v.afterLeave=false;v.scan=false;
  }
  v.powerEvent=true;
  return 0;
 }
 if(type==Leave || type==Deauth){
  // An idle client reset during initial discovery has no peer to drop.
  unsigned phaseNow=counter(&phase);
  if(v.started || v.queued || v.up || phaseNow==12 || phaseNow==13 || phaseNow==15){
   note(v.up || phaseNow==15?AirLeaveUp:AirLeaveBusy);
   v.disconnect=true;v.afterLeave=false;
  }else note(AirLeaveIdle);
  return 0;
 }
 if(type==Clear || type==Abort){*cursor=0;if(type==Abort)v.scan=false;return 0;}
 if(type==Cleanup)return 0;
 if(!v.on)return ENETDOWN;
 if(v.away)return EBUSY;
 if(type==Scan || type==Multiple){
  const bool one=type==Scan;
  unsigned off=one?0x34:0x200;
  if(n<off+4)return EINVAL;
  unsigned names=one?1:word(p+8);
  if(names>10)return EINVAL;
  nw_scan_want want={};
  for(unsigned i=0;i<names;i++){
   unsigned size=word(p+16+i*40);
   if(size>32)return EINVAL;
   if(!size)continue;
   note(AirDirected);
   want.length[want.names]=static_cast<uint8_t>(size);
   memcpy(want.name[want.names++],p+20+i*40,size);
  }
  want.channels=sheng_wifi_scan_frequencies(p,n,one?SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT:SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT,
                                            one?SHENG_WIFI_SCAN_ONE_CHANNELS:SHENG_WIFI_SCAN_MULTIPLE_CHANNELS,want.mhz);
  *cursor=0;count(1);
  if(word(p+off)==3 && v.rows)return 0;
  if(v.scanning)return 0; // the in-flight scan supplies the event
  v.scan=true;
  v.want=want;
  return 0;
 }
 if(type!=Associate)return EOPNOTSUPP;
 if((n!=592 && n!=656) || word(p)!=1)return EINVAL;
 if(v.queued || v.started)return EBUSY;
 auto a=reinterpret_cast<const Target *>(p+(n==592?12:16));
 if(!a->length || a->length>32)return EINVAL;
 // WPA2 or WPA3 Personal: the station decides by the RSN element, CCMP for our frames, CCMP or TKIP for broadcasts. Cipher 10 is a password,
 // 6 a key derived from it, which is of use for WPA2 only. Or no protection at all, when macOS asks for no authentication and brings no key:
 // WPA3 without its password or a user name, which we do not have, must not end up there.
 const uint32_t upper=n==592?word(p+8)&0xffff:word(p+12);
 if(!a->bytes){
  if(upper || a->cipher)return EOPNOTSUPP;
 }else if(a->cipher==10 && a->bytes>=8 && a->bytes<=63){
  for(unsigned i=0;i<a->bytes;i++)
   if(a->credential[i]<32 || a->credential[i]>126)return EINVAL;
 }else if(a->cipher!=6 || a->bytes!=32)return EOPNOTSUPP;
 // A disconnect followed immediately by a new join must drain the
 // old peer first, without cancelling the newer request.
 v.afterLeave=v.disconnect;
 v.target=*a;
 v.submitted=now();v.queued=true;v.modern=n==656;v.result=0;count(3);
 return 0;
}
int get(int type,int32_t &value,uint32_t &n,uint8_t *data,unsigned *cursor){
 const auto &v=view;
 count(0);
 bool linked=v.on && v.up && !v.disconnect;
 auto &b=v.current;
 nw_link_now link={};
 if(linked)nw_wifi_link_now(&link);
 auto bytes=[&](const void *src,unsigned size)->int {
  if(!n)return EINVAL;
  if(n>size)n=size;
  memcpy(data,src,n);return 0;
 };
 auto scalar=[&](unsigned val)->int{
  if(!n){value=static_cast<int32_t>(val);return 0;}
  if(n==4)return bytes(&val,4);
  const uint32_t w[2]={1,val};return bytes(w,sizeof w);
 };
 uint32_t w[13]={1,1};
 switch(type){
 case Power:w[2]=v.on;return bytes(w,24);
 case State:{
  unsigned stage=counter(&phase);
  return scalar(!v.on || v.disconnect?0:stage==13?3:v.queued||v.started||stage==12?2:linked?4:v.scanning?1:0);
 }
 case Auth:w[2]=!linked?0x10:nw_wifi_sae()?0x40:b.caps&0x10;return bytes(w,16);   // 0 is no password, 0x10 WPA2, 0x40 WPA3
 case Mode:return scalar(1);
 case PowerSave:return scalar(0);
 case Rate:return scalar(link.rate/10);
 case Mcs:return scalar(link.mcs);
 case Result:note(AirResult);return scalar(v.result);
 case Phy:w[1]=0x19f;w[2]=!linked?0:link.kind==4?0x100:link.kind==3?0x80:link.kind==2?0x10:b.freq_mhz<2500?8:2;return bytes(w,12);
 case Caps:{
  note(AirCaps);
  uint8_t caps[12]={};
  // 1 is TKIP: without it macOS refuses a mixed WPA/WPA2 network by itself (-3903). 13, WPA, stays off: no network that has only that.
  // 48 and 49 are protected management frames, as an offer and as a must, 75 and 76 SAE: without them macOS does not try a WPA3 network.
  const unsigned bits[]={1,2,3,9,10,14,17,19,22,46,48,49,75,76};
  for(unsigned bit:bits)caps[bit/8]|=uint8_t(1u<<(bit%8));
  if(counter(&pong_awdl)==1)caps[4]|=1;       // 32: there is an awdl0
  return bytes(caps,sizeof caps);
 }
 case Country:{   // for show: the rules are the firmware's
  char letters[4]={};nw_wifi_country_get(letters);return bytes(letters,3);
 }
 case Hardware:case Driver:{
  if(!n)return EINVAL;
  if(n>256)n=256;
  strlcpy(reinterpret_cast<char *>(data),type==Driver?"PongWifi 5":"WCN6855",n);
  return 0;
 }
 case Name:return linked?bytes(b.ssid,b.ssid_len):ENOENT;
 case Peer:return linked?bytes(b.bssid,6):ENOENT;
 case Channel:{
  if(!linked)return ENOENT;
  auto c=channel(b.freq_mhz,link.width);memcpy(w+1,&c,sizeof c);return bytes(w,16);
 }
 case Rssi:case Noise:
  if(!linked && type==Rssi)return ENOENT;
  for(unsigned i=3;i<13;i++)w[i]=uint32_t(type==Rssi?b.signal_dbm:-95);
  return bytes(w,sizeof w);
 case Channels:case HardwareChannels:{
  if(!n)return EINVAL;
  auto &out=*reinterpret_cast<ChannelsReply *>(data);
  out.version=1;out.count=v.channelCount;
  for(unsigned i=0;i<out.count;i++){
   out.items[i]=channel(v.channels[i]);out.items[i].flags|=0x80;
  }
  if(n>sizeof out)n=sizeof out;
  return 0;
 }
 case ChannelsInfo:w[1]=0;return bytes(w,16);
 case Connection:case Allow:{
  uint32_t id=type==Connection && linked?v.connection:0;
  if(!n)return scalar(id);
  return bytes(&id,4);
 }
 case Current:case Row:{
  if(!n)return EINVAL;
  uint64_t ns=continuous();
  if(type==Current){
   if(!linked)return ENOENT;
   note(AirCurrent);row(data,n,b,0,ns,link.width);
  }else{
   unsigned generation=v.generation<<8;
   unsigned i=(*cursor&~255u)==generation?(*cursor&255):0;
   for(;;){
    if(!v.on || i>=v.rows){*cursor=0;return EIO;}
    auto &r=v.list[i++];
    bool same=linked && !memcmp(b.bssid,r.bssid,6);
    uint64_t age=same?0:r.age_ms+(ns>v.captured?(ns-v.captured)/1000000:0);
    if(age>60000)continue;
    row(data,n,same?b:r,unsigned(age),ns,same?link.width:20);*cursor=generation|i;count(2);break;
   }
  }
  if(n>sizeof(sheng_wifi_scan_result))n=sizeof(sheng_wifi_scan_result);
  return 0;
 }
 default:return EOPNOTSUPP;
 }
}
// Apple's daemon wants to make its interface itself, by its role (6: AWDL). It is there already.
bool awdlAnswers(int type,int32_t value,uint32_t n,const uint8_t *data){
 if(counter(&pong_awdl)!=1)return false;
 return type==NoMore||type==Gateway||(type==More&&(n<16?uint32_t(value):word(data+12))==6);
}
} // namespace Air

// Who may ask besides an administrator. 1: any program: is it on, how good is the link. 2: programs with Apple's right to the wireless driver
// (System Information, which called Wi-Fi "Off" without it): also what tells where the phone is, the connected network's name and address and the
// country. All others hear that from macOS' own daemon, if they may know the location. 0: nobody: changes, and the list of a scan, which has one reader.
extern "C" int pong_air_public(int32_t type){
 using namespace Air;
 switch(type){
 case Power:case State:case Mode:case PowerSave:case Rate:case Mcs:case Phy:case Caps:case Hardware:case Driver:case Channel:case Rssi:case Noise:
 case Channels:case HardwareChannels:case ChannelsInfo:return 1;
 case Name:case Peer:case Current:case Auth:case Country:return 2;
 default:return 0;
 }
}
extern "C" int pong_air_dispatch(bool set,int32_t type,int32_t *value,uint32_t *n,uint8_t *data,unsigned *cursor){
 if(!Air::lock || *n>0x3c00)return ENXIO;
 int error;
 {
  Air::Guard guard;
  if(Air::view.stopped)return ENXIO;
  error=set&&Air::awdlAnswers(type,*value,*n,data)?0:set?Air::submit(type,*n,data,cursor):Air::get(type,*value,*n,data,cursor);
  if(!error)Air::view.client=true;
  if(error && set && type==Air::Associate){
   Air::note(AirRejected);
   __atomic_store_n(pong_air_boot_counts+AirLastError,unsigned(error),__ATOMIC_RELAXED);
  }
 }
 if(set && !error)signalWorker();
 if(set && type==Air::Associate && error==EOPNOTSUPP)
  IOLog("PongWifi: no such protection here: authentication %x, cipher %u\n",Air::word(data+(*n==592?8:12)),
    reinterpret_cast<const Air::Target *>(data+(*n==592?12:16))->cipher);
 return error;
}
