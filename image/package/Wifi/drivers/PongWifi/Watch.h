// SPDX-License-Identifier: BSD-2-Clause-Patent
// A connection that looks alive and on which nothing comes back: two different keys, an access point that thinks we sleep, a lost frame that all
// later ones wait for. The rules are OPPO's (Opd2515WifiWatch.h, their pull request 423, unchanged). Here is what they need from this driver.
// Everything on the dispatcher, but the sysctls. kern.pong_wifi_watch: 0 off, 1 repair, 2 only count.
#include "Opd2515WifiWatch.h"
namespace Answers {
using opd2515_watch::Step;
opd2515_watch::Watch watch;
unsigned wanted=opd2515_watch::kRepair;
bool awake;              // the radio must not rest
uint64_t next;
unsigned acked,unacked;
void received(const uint8_t *frame,size_t len){
 if(watch.on())watch.heard(frame,unsigned(len),now());
 pong_wifi_rx(frame,len);
}
void ask(){
 nw_wifi_status st={};nw_wifi_status_get(&st);
 for(const auto &n:watch.who){
  if(!n.heardMs)continue;
  uint8_t arp[42];
  opd2515_watch::buildArpRequest(arp,st.mac,watch.ownIp,n.mac,n.ip);
  nw_wifi_tx(arp,sizeof arp);
 }
}
void tick(){
 const uint64_t t=now();
 if(t<next)return;
 next=t+250;
 const unsigned yes=counter(&nw_wifi_data_acked),no=counter(&nw_wifi_data_unacked);
 if(watch.busy()){watch.n.acked+=yes-acked;watch.n.notAcked+=no-unacked;}
 acked=yes;unacked=no;
 watch.mode=opd2515_watch::Mode(counter(&wanted));
 if(counter(&phase)!=15||!watch.on()){watch.stop();awake=false;return;}
 const Step s=watch.tick(t,Air::background);
 if(s==opd2515_watch::kNothing)return;
 if(s!=opd2515_watch::kAsk)IOLog("PongWifi: nobody answers: %s (acknowledged %u, not %u, for everybody %u)\n",
   opd2515_watch::stepName(s),watch.n.acked,watch.n.notAcked,watch.n.group);
 awake=s==opd2515_watch::kWakeUp||s==opd2515_watch::kBlockAck;
 if(s==opd2515_watch::kBlockAck)nw_wifi_ba_again();
 if(s==opd2515_watch::kJoinAgain)nw_wifi_let_go();       // comes back through lost(); macOS joins again as after every loss
 else if(s!=opd2515_watch::kBackToNormal)ask();
}
}
