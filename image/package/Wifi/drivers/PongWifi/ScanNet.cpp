// SPDX-License-Identifier: BSD-2-Clause-Patent
// IONetworkingFamily owns DLIL, BPF, media and link notifications.
// Only the dispatcher calls the station or enters IONetworkInterface for RX.
#include <IOKit/IOLib.h>
#include <sys/socket.h>
#include <sys/systm.h>
#include <sys/kpi_mbuf.h>
#include <sys/errno.h>
#include "nw_abi.h"
extern "C" {
void pong_wifi_kick(void);
int pong_wifi_port(const uint8_t *);
bool pong_wifi_carrier(bool);
bool pong_wifi_input(mbuf_t,unsigned);
mbuf_t pong_wifi_take(unsigned kind,unsigned most);   // from macOS's queues for a kind, mbuf_traffic_class_t
void pong_wifi_flush(void);
void pong_wifi_sent(const uint8_t *,size_t);
void nw_wifi_kind(unsigned);                          // of the next packet
unsigned nw_wifi_in_flight(void);
extern unsigned nw_wifi_data_acked,nw_wifi_data_unacked,pong_wifi_most,pong_wifi_room,pong_wifi_held,pong_wifi_waits;
}
unsigned pong_wifi_most=1024;    // kern.pong_wifi_most: packets in the radio at once at most, 0 no limit
unsigned pong_wifi_room=256;     // what it is now
unsigned pong_wifi_held;         // how often macOS had to wait
unsigned pong_wifi_waits;        // something is left: the dispatcher comes again in a millisecond, nobody has to wake it
namespace {
bool registered;
unsigned online,admin,tx,rx,drops,arp[2],dhcp[2];
void note(const uint8_t *e,size_t n,unsigned direction){
 if(n<14)return;
 if(e[12]==8&&e[13]==6){arp[direction]++;return;}
 if(n<42||e[12]!=8||e[13]||e[23]!=17||(e[14]>>4)!=4)return;
 unsigned udp=14+4*(e[14]&15);
 if(udp>=34&&udp+8<=n&&!e[udp]&&!e[udp+2]&&
    e[udp+1]==67+direction&&e[udp+3]==68-direction)dhcp[direction]++;
}
unsigned readFlag(unsigned *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
bool active(){return readFlag(&online)&&readFlag(&admin);}
void drop(){__atomic_fetch_add(&drops,1u,__ATOMIC_RELAXED);}

// What waits stays with macOS, which has a fair queue for each connection and tells programs to slow down. The radio has what it finishes in
// 20 ms: given more than the air takes, its firmware throws most of it away and spends the air on that. The rate is taken while something
// waits. If the radio finishes nothing for a quarter of a second, nothing is limited: a report that got lost must not stop everything.
constexpr uint64_t Ms=1000000;
constexpr unsigned Least=64;
unsigned given,finished,before;
uint64_t moved,since;
bool measuring;
unsigned room(uint64_t now){
 const unsigned top=readFlag(&pong_wifi_most),has=nw_wifi_in_flight(),done=given-has;
 if(done!=finished||!has){finished=done;moved=now;}
 if(measuring&&now-since>=20*Ms){
  const uint64_t n=uint64_t(done-before)*20*Ms/(now-since);
  pong_wifi_room=(pong_wifi_room+unsigned(n<Least?Least:n<8192?n:8192))/2;
  since=now;before=done;
 }
 if(!top||now-moved>250*Ms)return ~0u/2;
 if(pong_wifi_room>top)pong_wifi_room=top;
 return pong_wifi_room;
}
}
extern "C" void pong_wifi_admin(bool enabled){
 __atomic_store_n(&admin,unsigned(enabled),__ATOMIC_RELEASE);
 pong_wifi_kick();
}
// Nothing is pushed: PongEthernet pulls (pong_wifi_take). A packet that comes this way all the same goes no further.
extern "C" int pong_wifi_output(mbuf_t packet){
 mbuf_freem(packet);drop();
 return ENOBUFS;
}
extern "C" void pong_wifi_net_stats(void){
 IOLog("PongWifi: txAck=%u txNoAck=%u DHCP tx=%u rx=%u ARP tx=%u rx=%u\n",
   nw_wifi_data_acked,nw_wifi_data_unacked,dhcp[1],dhcp[0],arp[1],arp[0]);
 IOLog("PongWifi: en1 named=%u link=%u enabled=%u tx=%u rxDelivered=%u drops=%u radio=%u/%u waits=%u\n",
       unsigned(registered),readFlag(&online),readFlag(&admin),tx,rx,readFlag(&drops),nw_wifi_in_flight(),pong_wifi_room,pong_wifi_held);
}
extern "C" void pong_wifi_rx(const uint8_t *frame,size_t len){
 if(!active())return;
 if(len<14||len>1514){drop();return;}
 note(frame,len,0);
 mbuf_t packet=nullptr;unsigned chunks=1;
 if(mbuf_allocpacket(MBUF_DONTWAIT,len+2,&chunks,&packet)){drop();return;}
 auto data=(uint8_t *)mbuf_data(packet)+2;
 if(chunks!=1||mbuf_setdata(packet,data,len)){mbuf_freem(packet);drop();return;}
 memcpy(data,frame,len);
 mbuf_pkthdr_setlen(packet,len);
 pong_wifi_input(packet,len);
 ++rx;
}
// True: come again soon.
extern "C" bool pong_wifi_drain(void){
 if(!registered)return false;
 __atomic_store_n(&pong_wifi_waits,0u,__ATOMIC_SEQ_CST);                              // before the look at what is there
 if(!active()){pong_wifi_flush();measuring=false;return false;}
 uint64_t now=0;absolutetime_to_nanoseconds(mach_absolute_time(),&now);
 const unsigned all=room(now);
 unsigned budget=64;
 bool waits=false;
 // Voice and video first, with room of their own. Then the usual, and after seven of those one of the background; that alone if nothing else is there.
 static const unsigned kinds[]={MBUF_TC_VO,MBUF_TC_VI,MBUF_TC_BK,MBUF_TC_BE,MBUF_TC_BK};
 static unsigned owed;
 static uint8_t bytes[1514];
 for(unsigned step=0;step<5&&budget;){
  const unsigned kind=kinds[step],share=step<2?2*all:all,has=nw_wifi_in_flight();
  if(has>=share){waits=true;step=step<2?step+1:5;continue;}
  if(step==2&&owed<7){step=3;continue;}
  unsigned n=share-has<budget?share-has:budget,did=0;
  if(step==2&&n>owed/7)n=owed/7;
  for(mbuf_t next,p=pong_wifi_take(kind,n);p;p=next,++did){
   next=mbuf_nextpkt(p);
   mbuf_setnextpkt(p,nullptr);
   const size_t len=mbuf_pkthdr_len(p);
   nw_wifi_kind(kind);
   if(len>=14&&len<=sizeof bytes&&!mbuf_copydata(p,0,len,bytes)&&
      !(bytes[12]==0x88&&bytes[13]==0x8e)&&!nw_wifi_tx(bytes,len)){
    note(bytes,len,1);++tx;++given;pong_wifi_sent(bytes,len);
   }else drop();
   mbuf_freem(p);
  }
  budget-=did<budget?did:budget;
  if(step==2){owed=did?owed-7*did:0;step=3;}
  else if(step==3&&did){owed=owed+did<448?owed+did:448;step=2;}
  else if(!did)++step;
 }
 if(waits){
  ++pong_wifi_held;
  if(!measuring){measuring=true;since=now;before=given-nw_wifi_in_flight();}
 }else if(budget)measuring=false;
 if(!waits&&budget)return false;
 __atomic_store_n(&pong_wifi_waits,1u,__ATOMIC_RELEASE);
 return true;
}
extern "C" int pong_wifi_link(bool on){
 if(!registered)return on?ENXIO:0;
 if(readFlag(&online)==unsigned(on))return 0;
 pong_wifi_flush();                              // nothing of the network before
 __atomic_store_n(&online,unsigned(on),__ATOMIC_RELEASE);
 bool ok=pong_wifi_carrier(on);
 if(on&&!ok){__atomic_store_n(&online,0u,__ATOMIC_RELEASE);pong_wifi_carrier(false);}
 if(!on||!ok)pong_wifi_drain();
 return ok?0:EIO;
}
extern "C" int pong_wifi_en1(const uint8_t *mac){
 if(registered)return 0;
 int rc=pong_wifi_port(mac);
 registered=!rc;
 return rc;
}
