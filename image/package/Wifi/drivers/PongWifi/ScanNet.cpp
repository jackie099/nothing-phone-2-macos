// SPDX-License-Identifier: BSD-2-Clause-Patent
// IONetworkingFamily owns DLIL, BPF, media and link notifications.
// Only the dispatcher calls the station or enters IONetworkInterface for RX.
#include <IOKit/IOLib.h>
#include <sys/socket.h>
#include <sys/systm.h>
#include <sys/kpi_mbuf.h>
#include <sys/errno.h>
#include "nw_abi.h"
extern "C" void nw_wifi_kind(unsigned);   // of the next packet, mbuf_traffic_class_t
extern "C" {
void pong_wifi_kick(void);
int pong_wifi_port(const uint8_t *);
bool pong_wifi_carrier(bool);
bool pong_wifi_input(mbuf_t,unsigned);
void pong_wifi_sent(const uint8_t *,size_t);
extern unsigned nw_wifi_data_acked,nw_wifi_data_unacked;
}
namespace {
IOSimpleLock *guard;
bool registered;
unsigned online,admin,tx,rx,drops,arp[2],dhcp[2],peak,epoch;
void note(const uint8_t *e,size_t n,unsigned direction){
 if(n<14)return;
 if(e[12]==8&&e[13]==6){arp[direction]++;return;}
 if(n<42||e[12]!=8||e[13]||e[23]!=17||(e[14]>>4)!=4)return;
 unsigned udp=14+4*(e[14]&15);
 if(udp>=34&&udp+8<=n&&!e[udp]&&!e[udp+2]&&
    e[udp+1]==67+direction&&e[udp+3]==68-direction)dhcp[direction]++;
}
constexpr unsigned Depth=256;
struct Pending {mbuf_t packet;unsigned epoch;};
Pending queue[Depth];
unsigned head,tail;
unsigned readFlag(unsigned *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
bool active(){return readFlag(&online)&&readFlag(&admin);}
void drop(){__atomic_fetch_add(&drops,1u,__ATOMIC_RELAXED);}
void setTrafficFlag(unsigned *flag,bool on){
 auto intr=IOSimpleLockLockDisableInterrupt(guard);
 if(!on)++epoch;
 __atomic_store_n(flag,unsigned(on),__ATOMIC_RELEASE);
 IOSimpleLockUnlockEnableInterrupt(guard,intr);
}
}
extern "C" void pong_wifi_admin(bool enabled){
 setTrafficFlag(&admin,enabled);
 pong_wifi_kick();
}
extern "C" int pong_wifi_output(mbuf_t packet){
 size_t len=mbuf_pkthdr_len(packet);
 auto intr=IOSimpleLockLockDisableInterrupt(guard);
 int rc=!active()?ENETDOWN:len<14||len>1514?EMSGSIZE:tail-head>=Depth?ENOBUFS:0;
 bool kick=head==tail;
 if(!rc){
  queue[tail++%Depth]={packet,epoch};
  if(tail-head>readFlag(&peak))__atomic_store_n(&peak,tail-head,__ATOMIC_RELAXED);
 }
 IOSimpleLockUnlockEnableInterrupt(guard,intr);
 if(rc){mbuf_freem(packet);drop();}
 else if(kick)pong_wifi_kick();
 return rc;
}
extern "C" void pong_wifi_net_stats(void){
 IOLog("PongWifi: txAck=%u txNoAck=%u DHCP tx=%u rx=%u ARP tx=%u rx=%u\n",
   nw_wifi_data_acked,nw_wifi_data_unacked,dhcp[1],dhcp[0],arp[1],arp[0]);
 IOLog("PongWifi: en1 named=%u link=%u enabled=%u txQueued=%u rxDelivered=%u drops=%u qPeak=%u\n",
       unsigned(registered),readFlag(&online),readFlag(&admin),tx,rx,readFlag(&drops),readFlag(&peak));
}
extern "C" void pong_wifi_rx(const uint8_t *frame,size_t len){
 if(!active())return;
 if(len<14||len>1514||(frame[12]==0x88&&frame[13]==0x8e)){drop();return;}
 mbuf_t m=nullptr;unsigned segs=1;
 if(mbuf_allocpacket(MBUF_DONTWAIT,len+2,&segs,&m)){drop();return;}
 // Align IP after the Ethernet header, as for USB.
 auto hdr=static_cast<uint8_t *>(mbuf_data(m))+2;
 if(segs!=1||mbuf_setdata(m,hdr,len)){mbuf_freem(m);drop();return;}
 memcpy(hdr,frame,len);
 mbuf_pkthdr_setlen(m,len);
 note(hdr,len,0);
 if(pong_wifi_input(m,unsigned(len)))++rx;else drop();
}
extern "C" bool pong_wifi_drain(void){
 if(!registered)return false;
 static uint8_t bytes[1514];
 unsigned budget=active()?64:Depth;
 while(budget--){
  auto intr=IOSimpleLockLockDisableInterrupt(guard);
  Pending p=head==tail?Pending{}:queue[head++%Depth];
  bool usable=p.epoch==epoch&&active();
  IOSimpleLockUnlockEnableInterrupt(guard,intr);
  if(!p.packet)return false;
  auto len=mbuf_pkthdr_len(p.packet);
  nw_wifi_kind(unsigned(mbuf_get_traffic_class(p.packet)));
  if(usable&&len>=14&&len<=sizeof bytes&&!mbuf_copydata(p.packet,0,len,bytes)&&
     !(bytes[12]==0x88&&bytes[13]==0x8e)&&!nw_wifi_tx(bytes,len)){
   note(bytes,len,1);++tx;pong_wifi_sent(bytes,len);
  }else drop();
  mbuf_freem(p.packet);
 }
 return active();
}
extern "C" int pong_wifi_link(bool on){
 if(!registered)return on?ENXIO:0;
 if(readFlag(&online)==unsigned(on))return 0;
 setTrafficFlag(&online,on);
 bool ok=pong_wifi_carrier(on);
 if(on&&!ok){setTrafficFlag(&online,false);pong_wifi_carrier(false);}
 if(!on||!ok)pong_wifi_drain();
 return ok?0:EIO;
}
extern "C" int pong_wifi_en1(const uint8_t *mac){
 if(registered)return 0;
 if(!guard)guard=IOSimpleLockAlloc();
 if(!guard)return ENOMEM;
 int rc=pong_wifi_port(mac);
 registered=!rc;
 return rc;
}
