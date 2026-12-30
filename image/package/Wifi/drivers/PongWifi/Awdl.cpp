// SPDX-License-Identifier: BSD-2-Clause-Patent
// kern.pong_awdl: AirDrop's radio link. UniXNU's WifiAwdl.cpp answers macOS on awdl0, on any thread and with its own lock held. The
// Linux part belongs to the worker's thread alone. So requests are written down here, and the worker carries them over in its turn.
// Frames from the air go the other way without a stop. While the switch has never been on, nothing here exists.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <sys/errno.h>
#include "nw_abi.h"
#include "WifiAwdl.h"
#include "WifiAwdlIoucRing.h"
#include "Awdl.h"
extern "C" {
void pong_wifi_kick(void);
bool pong_awdl_port(uint8_t address[6]);
void pong_awdl_port_grant(bool on);
bool pong_awdl_ring(void *ring,uint32_t size,void *state,uint16_t *sequence,uint32_t code,const void *data,size_t length,uint64_t seconds,uint64_t microseconds);
unsigned pong_awdl;          // kern_exec.c and Air.h look at it too
int pong_awdl_set(unsigned on);
int pong_awdl_text(char *text,unsigned size);
void pong_awdl_turn(bool air);
unsigned pong_awdl_wait(unsigned most);
void pong_awdl_say(int level,const char *format,...) __attribute__((format(printf,2,3)));
void pong_awdl_country(char out[3]);
int pong_awdl_may(uint32_t mhz);
void pong_awdl_bt(int on);
void pong_awdl_set_events(const struct nw_wifi_awdl_events *);
int pong_awdl_configure(int enable,uint32_t mode,const uint8_t *mac);
int pong_awdl_set_chanseq(const uint16_t *mhz,size_t count);
int pong_awdl_set_service_tlvs(const uint8_t *tlvs,size_t length);
int pong_awdl_tx(const uint8_t *frame,size_t length);
int pong_awdl_tx_action(const uint8_t *to,uint32_t mhz,const uint8_t *body,size_t length);
void pong_awdl_status_get(struct nw_wifi_awdl_status *out);
void pong_awdl_sleep_quiesce(void);
}
namespace {
unsigned load(const unsigned *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
constexpr unsigned MostServices=2048,MostBody=1600,Depth=128,PerTurn=32;
// What macOS wants. `news` are the parts that changed. After a new start of the radio the worker gives all of them again.
enum {Settings=1,Channels=2,Services=4};
struct Wanted {
 unsigned news;
 uint32_t mode;
 uint16_t channels[16],services;
 uint8_t mac[6],count;
 bool on,haveMac;
 uint8_t tlvs[MostServices];
};
struct Item {uint32_t mhz;uint16_t length;bool action;uint8_t to[6],body[MostBody];};
IOSimpleLock *guard;
Wanted *wanted,*taken;       // taken: the worker's copy
Item *queue[Depth];
unsigned head,tail;
nw_wifi_awdl_status status;
uint32_t numbers[AwdlNumbers];
char country[3]={'X','X',0};
const struct nw_wifi_awdl_events *events;
// The channels that WifiAwdlCore.h may offer, and which of them the regulatory data allows us.
constexpr uint16_t Offered[]={2437,5180,5200,5220,5240,5745,5765,5785,5805,5825};
unsigned allowed,bluetooth;
unsigned dropped,refusals,turns,starts,rests,resting,starting;
struct Hold {
 boolean_t interrupts;
 Hold():interrupts(IOSimpleLockLockDisableInterrupt(guard)){}
 ~Hold(){IOSimpleLockUnlockEnableInterrupt(guard,interrupts);}
};
template<class T> void change(unsigned part,T edit){
 {Hold h;edit(*wanted);wanted->news|=part;}
 pong_wifi_kick();
}
Item *next(){Hold h;return head==tail?nullptr:queue[head++%Depth];}
void forget(){while(Item *i=next())IOFreeData(i,sizeof *i);}
int post(const uint8_t *to,uint32_t mhz,const uint8_t *body,size_t length,bool action){
 if(!guard)return -ENXIO;
 if(!body||!length||length>MostBody)return -EINVAL;
 Item *item=static_cast<Item *>(IOMallocData(sizeof *item));
 if(!item)return -ENOMEM;
 item->mhz=mhz;item->length=uint16_t(length);item->action=action;
 memcpy(item->body,body,length);
 bzero(item->to,6);if(to)memcpy(item->to,to,6);
 int error=0;
 {
  Hold h;
  // Without a radio nothing is kept: it would go out long after it was meant to.
  if(!load(&pong_awdl)||!wanted->on||load(&resting))error=-ENETDOWN;
  else if(tail-head>=Depth)error=-ENOBUFS;
  else queue[tail++%Depth]=item;
  if(error)++dropped;
 }
 if(error)IOFreeData(item,sizeof *item);else pong_wifi_kick();
 return error;
}
}
extern "C" uint64_t PongWifiNs(void){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns;}

// ---- What WifiAwdl.cpp calls in place of nw_wifi_awdl_*. Never waits. ----
extern "C" int pong_awdl_configure(int enable,uint32_t mode,const uint8_t *mac){
 if(!guard)return -ENXIO;
 change(Settings,[&](Wanted &w){w.on=enable;w.mode=mode;if(mac){memcpy(w.mac,mac,6);w.haveMac=true;}});
 return 0;
}
extern "C" int pong_awdl_set_chanseq(const uint16_t *mhz,size_t count){
 if(!guard)return -ENXIO;
 if(!mhz||!count||count>16)return -EINVAL;
 change(Channels,[&](Wanted &w){memcpy(w.channels,mhz,count*2);w.count=uint8_t(count);});
 return 0;
}
extern "C" int pong_awdl_set_service_tlvs(const uint8_t *tlvs,size_t length){
 if(!guard)return -ENXIO;
 if(length>MostServices)return -EMSGSIZE;
 if(length&&!tlvs)return -EINVAL;
 change(Services,[&](Wanted &w){if(length)memcpy(w.tlvs,tlvs,length);w.services=uint16_t(length);});
 return 0;
}
extern "C" void pong_awdl_sleep_quiesce(void){if(guard)change(Settings,[](Wanted &w){w.on=false;});}
extern "C" int pong_awdl_tx(const uint8_t *frame,size_t length){return post(nullptr,0,frame,length,false);}
extern "C" int pong_awdl_tx_action(const uint8_t *to,uint32_t mhz,const uint8_t *body,size_t length){return post(to,mhz,body,length,true);}
extern "C" void pong_awdl_status_get(struct nw_wifi_awdl_status *out){
 if(!guard){bzero(out,sizeof *out);return;}
 Hold h;*out=status;
}
extern "C" void pong_awdl_country(char out[3]){
 memcpy(out,"XX",3);
 if(guard){Hold h;memcpy(out,country,3);}
}
extern "C" int pong_awdl_may(uint32_t mhz){
 for(unsigned i=0;i<sizeof Offered/sizeof *Offered;i++)if(Offered[i]==mhz)return load(&allowed)>>i&1;
 return 0;
}
// The firmware shares its antennas with its own Bluetooth half by itself. Only counted.
extern "C" void pong_awdl_bt(int on){if(on)__atomic_fetch_add(&bluetooth,1u,__ATOMIC_RELAXED);}
extern "C" void pong_awdl_set_events(const struct nw_wifi_awdl_events *e){events=e;}
extern "C" void pong_awdl_say(int level,const char *format,...){
 if(level>6)return;
 char line[200];
 va_list a;va_start(a,format);vsnprintf(line,sizeof line,format,a);va_end(a);
 IOLog("PongWifi: %s\n",line);
}

extern "C" bool pong_awdl_ring(void *ring,uint32_t size,void *state,uint16_t *sequence,uint32_t code,const void *data,size_t length,
                               uint64_t seconds,uint64_t microseconds){
 return sheng_awdl_iouc_ring_write(static_cast<uint8_t *>(ring),size,static_cast<sheng_awdl_iouc_ring_state *>(state),sequence,code,"awdl0",data,length,seconds,microseconds);
}

// ---- The worker (Worker.h). air: the radio is up and may be used. ----
static void look(bool soon){
 static uint64_t next;
 // With the station at full speed there are thousands of turns a second.
 const uint64_t t=PongWifiNs();
 if(soon&&t<next)return;
 next=t+20000000;
 nw_wifi_awdl_status s;uint32_t n[AwdlNumbers];char c[3];
 nw_wifi_awdl_status_get(&s);nw_wifi_awdl_numbers(n);nw_wifi_awdl_country(c);
 unsigned may=0;
 for(unsigned i=0;i<sizeof Offered/sizeof *Offered;i++)may|=unsigned(nw_wifi_awdl_allowed(Offered[i]))<<i;
 __atomic_store_n(&allowed,may,__ATOMIC_RELEASE);
 Hold h;status=s;memcpy(numbers,n,sizeof n);memcpy(country,c,sizeof c);
}
extern "C" void pong_awdl_turn(bool air){
 static bool active;          // this thread's: the Linux part may have something of AWDL
 const bool on=load(&pong_awdl);
 if(!on&&!active)return;
 if(!on||!air){
  if(!load(&resting)){
   __atomic_store_n(&resting,1u,__ATOMIC_RELEASE);
   ++rests;forget();
   if(active){nw_wifi_awdl_rest();look(false);}
  }
  if(!on){nw_wifi_awdl_end();active=false;}
  return;
 }
 active=true;++turns;
 const bool all=nw_wifi_awdl_begin();
 if(all){++starts;forget();nw_wifi_awdl_set_events(events);}      // what waited through a restart is too old
 __atomic_store_n(&resting,0u,__ATOMIC_RELEASE);
 unsigned news=0;
 {Hold h;news=all?Settings|Channels|Services:wanted->news;if(news){*taken=*wanted;wanted->news=0;}}
 // The channels and services first: the bridge begins with them when it is switched on.
 if(news&Channels&&taken->count&&nw_wifi_awdl_set_chanseq(taken->channels,taken->count))++refusals;
 if(news&Services&&nw_wifi_awdl_set_service_tlvs(taken->tlvs,taken->services))++refusals;
 if(news&Settings&&taken->haveMac&&nw_wifi_awdl_configure(taken->on,taken->mode,taken->mac))++refusals;
 for(unsigned i=0;i<PerTurn;i++){
  Item *item=next();
  if(!item)break;
  const int error=item->action?nw_wifi_awdl_tx_action(item->to,item->mhz,item->body,item->length):nw_wifi_awdl_tx(item->body,item->length);
  if(error)++dropped;
  IOFreeData(item,sizeof *item);
 }
 nw_wifi_awdl_turn();
 look(!all);
}
extern "C" unsigned pong_awdl_wait(unsigned most){
 if(!load(&pong_awdl)||load(&resting))return most;
 {Hold h;if(head!=tail)return 0;}
 return nw_wifi_awdl_wait(most);
}

// ---- The switch and what can be seen ----
extern "C" int pong_awdl_set(unsigned on){
 static bool made;
 static uint8_t address[6];
 if(on>3)return EINVAL;
 unsigned none=0;
 if(!__atomic_compare_exchange_n(&starting,&none,1u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
 int error=0;
 const unsigned was=load(&pong_awdl);
 if(on&&!guard){
  taken=IOMallocType(Wanted);wanted=IOMallocType(Wanted);
  resting=1;
  __atomic_store_n(&guard,IOSimpleLockAlloc(),__ATOMIC_RELEASE);
 }
 // The interface stays until the next reboot. macOS does not take well to one that goes.
 if(on&&!made){
  if(!pong_awdl_port(address))error=ENXIO;
  else {
   __atomic_store_n(&pong_awdl,on,__ATOMIC_RELEASE);
   sheng_wifi_awdl_start(address);made=true;
  }
 }
 if(!error){
  if(!on&&was)sheng_wifi_awdl_radio_power(0);
  __atomic_store_n(&pong_awdl,on,__ATOMIC_RELEASE);
  if(on&&!was)sheng_wifi_awdl_radio_power(1);
  // Without Apple's daemon nobody would switch the radio part on: UniXNU's own channels, and an address that is not the station's.
  if(on>1)change(Settings,[](Wanted &w){w.on=w.haveMac=true;w.mode=1;memcpy(w.mac,address,6);if(w.mac[0]&2)w.mac[5]^=1;w.mac[0]|=2;});
  else if(was>1)change(Settings,[](Wanted &w){w.on=false;});
  pong_awdl_port_grant(on==1);
 }
 __atomic_store_n(&starting,0u,__ATOMIC_RELEASE);
 pong_wifi_kick();
 return error;
}
static char letter(uint32_t c){c&=0xff;return c>' '&&c<0x7f?char(c):'-';}
// Counts only: no addresses, names or services.
extern "C" int pong_awdl_text(char *text,unsigned size){
 if(!guard)return snprintf(text,size,"switch=0, never on");
 nw_wifi_awdl_status s;uint32_t n[AwdlNumbers];
 {Hold h;s=status;memcpy(n,numbers,sizeof n);}
 return snprintf(text,size,
  "switch=%u radio=%s device=%u enabled=%u sync=%u master=%u mode=%u peers=%u channel=%u visit=%u\n"
  "sent: psf=%u mif=%u data=%u to the radio=%u late=%u held back=%u not allowed=%u errors=%u\n"
  "received: psf=%u mif=%u data=%u dropped=%u; data ways good=%u reo=%u wbm=%u rxdma=%u, form raw=%u native=%u dix=%u 802.3=%u\n"
  "visits=%u errors=%u yields=%u; turns=%u starts=%u rests=%u; queue dropped=%u settings refused=%u; channels allowed=%u of %u; on channel 6=%u\n"
  "country: first=%c%c now=%c%c heard=%c%c scan=%#x seen=%#x",
  load(&pong_awdl),load(&resting)?"resting":"on",n[AwdlDevice],s.enabled,s.sync_enabled,s.is_master,s.oper_mode,s.peer_count,s.current_freq_mhz,n[AwdlVisitFrequency],
  s.tx_psf,s.tx_mif,s.tx_data,n[AwdlSent],n[AwdlLate],n[AwdlHeld],n[AwdlNotAllowed],n[AwdlSendErrors],
  s.rx_psf,s.rx_mif,s.rx_data,s.rx_dropped,n[AwdlGood],n[AwdlRefused],n[AwdlLost],n[AwdlUnknown],n[AwdlRaw],n[AwdlNative],n[AwdlDix],n[AwdlEther],
  n[AwdlVisits],n[AwdlVisitErrors],n[AwdlYields],turns,starts,rests,dropped,refusals,
  unsigned(__builtin_popcount(load(&allowed))),unsigned(sizeof Offered/sizeof *Offered),load(&bluetooth),
  letter(n[AwdlFirstCountry]>>8),letter(n[AwdlFirstCountry]),letter(n[AwdlCountry]>>8),letter(n[AwdlCountry]),letter(n[AwdlHeardCountry]>>8),letter(n[AwdlHeardCountry]),n[AwdlCountryScan],n[AwdlCountrySeen]);
}
