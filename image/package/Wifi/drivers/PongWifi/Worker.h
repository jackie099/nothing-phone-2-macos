// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "WcnLease.h"
bool receiver,complete;
extern "C" int nw_wifi_scan_aborted;
extern "C" {
int pong_wifi_flag(int);
int pong_wifi_join(void);
int wifi_crypto_ready(void);
void pong_wifi_rx(const uint8_t *,size_t);
bool pong_wifi_drain(void);
int pong_wifi_link(bool);
void pong_wifi_net_stats(void);
void nw_wifi_scrub(void);
extern unsigned nw_wifi_rekey,nw_wifi_rekey_test;
int nw_wifi_rekey_text(char *,unsigned);
extern unsigned nw_wifi_agg,nw_wifi_count_again;
int nw_wifi_agg_text(char *,unsigned);
int nw_wifi_link_text(unsigned,char *,unsigned);
extern unsigned nw_wifi_fix,nw_wifi_break;
int nw_wifi_join_text(char *,unsigned);
int nw_wifi_dump_ready(void);
extern unsigned pong_wifi_rest,nw_wifi_rest;
void pong_awdl_turn(bool);
unsigned pong_awdl_wait(unsigned);
unsigned nw_wifi_resting(void);
bool pong_panel_dark(void);
void nw_wifi_dump_words(void);
extern unsigned nw_wifi_data_acked,nw_wifi_data_unacked;
void nw_wifi_ba_again(void);
void nw_wifi_let_go(void);
}
unsigned joinRequest,enableData,stats,autoDisabled;
#include "Retry.h"
Retry retry;
unsigned attach;
bool autoJoin,autoData,manualData;
uint64_t nextAttach,attachUntil;

extern "C" int pong_wifi_en1(const uint8_t *);
extern "C" {
extern unsigned nw_wifi_reused,nw_wifi_allocated,nw_wifi_peak_rx,nw_wifi_step_busy,nw_wifi_step_idle;
extern unsigned nw_wifi_refilled,nw_wifi_short;
extern unsigned nw_wifi_rx_path[4],nw_wifi_tx_path[4];
unsigned nw_wifi_queue_drops(void);
}
void summary(){
 reportMsi();pong_wifi_net_stats();
 IOLog("PongWifi: irqBatches=%u dispatch2ms=%u maxUs=%u busy=%u idle=%u\n",
       dispatches,late,peakUs,nw_wifi_step_busy,nw_wifi_step_idle);
 IOLog("PongWifi: rxPeak=%u rxOverflow=%u refill=%u short=%u reuse=%u fresh=%u\n",
       nw_wifi_peak_rx,nw_wifi_queue_drops(),nw_wifi_refilled,nw_wifi_short,nw_wifi_reused,nw_wifi_allocated);
 // sweep: with or without a vector in the same round. kern.pong_wifi_irq_status has them apart.
 IOLog("PongWifi: vector/sweep/queued rxRefill=%u/%u/%u txDone=%u/%u/%u\n",
       nw_wifi_rx_path[0],nw_wifi_rx_path[1]+nw_wifi_rx_path[2],nw_wifi_rx_path[3],
       nw_wifi_tx_path[0],nw_wifi_tx_path[1]+nw_wifi_tx_path[2],nw_wifi_tx_path[3]);
 char text[640];
 nw_wifi_rekey_text(text,sizeof text);
 IOLog("PongWifi: %s\n",text);
 nw_wifi_agg_text(text,sizeof text);
 IOLog("PongWifi: %s\n",text);
 nw_wifi_join_text(text,sizeof text);
 IOLog("PongWifi: %s\n",text);
 for(unsigned line=0;nw_wifi_link_text(line,text,sizeof text)>0;line++)IOLog("PongWifi: %s\n",text);
}
bool permitted(){return !cancel()&&!counter(&autoDisabled)&&pong_wifi_flag(0);}
#include "Air.h"
#include "AirWorker.h"
#include "Watch.h"
void down(int result=NW_RES_FAILED,bool lostLink=false,int reason=0){
 initDeadline=0;
 autoData=manualData=false;
 if(pong_wifi_link(false)){log(3,"carrier down failed");finish(true);}
 Air::completed(result==NW_RES_TIMEOUT?9:result==NW_RES_BAD_KEY?21:2,nullptr,lostLink,reason);
 // A manual join is a one-shot. A manual rescan can also override a backoff.
 unsigned delay=autoJoin?retry.failed(now()):0;
 if(!delay)autoJoin=false;
 Air::disconnected(lostLink?"lost":"failure",lostLink?reason:result,delay);
}
void joined(int result){
 initDeadline=0;
 if(!quietBoot)IOLog("PongWifi: join result=%d\n",result);
 if(result)down(result);
 else{
  retry.connected(now());
  Answers::watch.linkUp();
  autoData=autoJoin;
  if(Air::nativeJoin && Air::wantsData()){manualData=true;attachUntil=0;}
  state(13);
 }
 if(!quietBoot)summary();
}
void lost(int reason){
 if(!quietBoot)IOLog("PongWifi: link lost=%d\n",reason);
 down(NW_RES_FAILED,true,reason);
}
void requestPort(){
 nextAttach=now();
 attachUntil=nextAttach+180000;
}
void servicePort(){
 if(__atomic_exchange_n(&attach,0u,__ATOMIC_ACQ_REL))requestPort();
 if(__atomic_exchange_n(&enableData,0u,__ATOMIC_ACQ_REL)&&counter(&phase)==13){
  manualData=true;
  requestPort();
 }
 if((manualData||autoData)&&!attachUntil)requestPort();
 if(!attachUntil||now()<nextAttach)return;
 nw_wifi_status st={};nw_wifi_status_get(&st);
 int rc=pong_wifi_en1(st.mac);
 if(rc==EAGAIN&&now()<attachUntil){nextAttach=now()+250;return;}
 attachUntil=0;
 if(rc==EAGAIN)rc=ETIMEDOUT;
 if(!rc)Air::named=true;
 bool data=(manualData&&(!Air::nativeJoin||Air::wantsData()))||(autoData&&permitted()&&pong_wifi_flag(1));
 manualData=autoData=false;
 if(!data||counter(&phase)!=13||cancel()||st.state!=NW_STA_UP||!Air::canActivate()){
  if(!quietBoot||rc)IOLog("PongWifi: en1 inactive attach rc=%d\n",rc);
  return;
 }
 if(!rc)rc=pong_wifi_link(true);
 if(!quietBoot||rc)IOLog("PongWifi: en1 data rc=%d\n",rc);
 if(!rc){state(15);Air::activated();}
 else if(Air::nativeJoin)Air::detachStation(false);
}
void scanAgain(){
 Air::scanStart();
 initDeadline=now()+30000;
 if(Air::look(nullptr))finish(true);
}
void serviceRequests(){
 if(__atomic_exchange_n(&rescan,0u,__ATOMIC_ACQ_REL)){
  autoJoin=false;retry={};
  scanAgain();
 }
 if(retry.due&&now()>=retry.due&&!Air::blockManual()){
  retry.due=0;
  unsigned expected=14;
  if(!permitted())autoJoin=false;
  if(autoJoin&&__atomic_compare_exchange_n(&phase,&expected,5u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
   traceState(5);
   scanAgain();
  }
 }
 unsigned join=__atomic_exchange_n(&joinRequest,0u,__ATOMIC_ACQ_REL);
 if(join){
  autoJoin=join==2;
  if((autoJoin&&!permitted()) || Air::blockManual()){
   autoJoin=false;state(6);
  }else{
   Air::selectionClosed=true;
   int err=pong_wifi_join();
   if(err){IOLog("PongWifi: profile rc=%d\n",err);down();}
   else initDeadline=now()+30000;
  }
 }
 Air::tick();
 servicePort();
}
// kern.pong_wifi_rest: 1 the link rests between two transfers, 2 the radio rests between beacons while the screen is dark, 4 always.
void restTick(){
 static uint64_t next;
 const uint64_t t=now();
 if(t<next)return;
 next=t+100;
 const unsigned want=counter(&pong_wifi_rest);
 if(bool(want&1)!=linkRests&&!linkRest(want&1)){log(3,"the link has no rest states");__atomic_fetch_and(&pong_wifi_rest,~1u,__ATOMIC_RELAXED);}
 linkLook();
 const bool rest=!Answers::awake&&(want&4||(want&2&&pong_panel_dark()));
 if(rest)pong_awdl_turn(false);       // AWDL goes before the radio rests
 __atomic_store_n(&nw_wifi_rest,rest,__ATOMIC_RELAXED);
}
void scanned(){complete=true;}
void results() {

 const int count=nw_wifi_bss_count();
 unsigned valid=0;
 for(int i=0;i<count;i++){
  nw_bss_info b={};
  if(nw_wifi_bss_get(i,&b)||b.ssid_len>32||!b.freq_mhz||(b.bssid[0]&1))continue;
  valid++;
 }
 unsigned msi=__atomic_load_n(&msiArrivals,__ATOMIC_RELAXED);
 if(!quietBoot)IOLog("PongWifi: scan done seq=%u aborted=%d err=%d BSS=%u frames=%u MSI=%u\n",
  nw_wifi_stats.scans,nw_wifi_scan_aborted,nw_wifi_stats.last_err,valid,nw_wifi_stats.frames,msi);
 state(nw_wifi_scan_aborted||nw_wifi_stats.last_err?8:valid?6:7);
}
extern "C" bool pong_audio_route_lock(void);
extern "C" void pong_audio_route_unlock(void);
bool wifiRoute(bool enable) {
 if(!pong_audio_route_lock())return false;
 bool ok=enable?isolation():withdraw();
 pong_audio_route_unlock();
 return ok;
}
#include "Restart.h"
[[noreturn]] void finish(bool failed,bool planned) {
 // Trouble with the route itself (state 2) is nothing to try again.
 bool again=planned||(failed&&counter(&phase)!=2&&mayRestart());
 __atomic_store_n(&planned16,planned,__ATOMIC_RELEASE);
 state(again?Restarting:9);
 if(again)Air::pause();
 else Air::shutdown();
 if(!quietBoot)IOLog("PongWifi: stopping stage=%u err=%d MSI=%u\n",nw_wifi_stats.stage,nw_wifi_stats.last_err,
  __atomic_load_n(&msiArrivals,__ATOMIC_RELAXED));
 pong_wifi_link(false);if(!quietBoot)summary();nw_wifi_scrub();
 // A stopped firmware is still writing down why. Reads only.
 if(nw_wifi_firmware_error()){
  for(unsigned i=0;i<30&&!nw_wifi_dump_ready();i++)IOSleep(100);
  nw_wifi_dump_words();
 }
 // One dispatcher, external producers now gated. Never re-enter Linux
 // teardown from nested waits or after RDDM. Retain every backing page.
 if(receiver)disarmMsi();
 if(tlmm.v){
  pin(94,1u|1u<<9,0);IOSleep(10);
  if(hostMmioReady)parf.w(0x1b0,parf.r(0x1b0)&~(1u<<8));
  // A concurrent BT worker owns the XO pulse and will unwind on phase 9 or 16.
  for(unsigned i=0;i<250 && counter(&wcnBusy);i++)IOSleep(1);
  WcnLease lease;
  pin(80,1u|1u<<9,0);
  if(lease.held)pin(204,1u|1u<<9,0);
  IOSleep(20);
  if((tlmm.r((80-80)*4096+4)|tlmm.r((94-80)*4096+4)|(lease.held?tlmm.r((204-80)*4096+4):0))&2){
   failed=true;again=false;log(3,"reset output mismatch");
  }else log(6,"PERST# asserted WLAN_EN=0 XO=0");
 }
 if(!liveRoute)log(6,"no confirmed SID, retaining any partial setup");
 else if(!wifiRoute(false)){failed=true;log(3,"route uncertain, retained");}
 else log(6,"SID detached");
 // The restart looks at pins and route again and gives up if either is not as it must be.
 if(again){
  if(startAgain(planned)){thread_terminate(current_thread());thread_block(THREAD_CONTINUE_NULL);__builtin_unreachable();}
  log(3,"no thread for a restart");
 }
 Air::shutdown();
 state(failed?11:10);
 log(6,"worker stopped, shared rails and DMA retained until reboot");
 thread_terminate(current_thread());thread_block(THREAD_CONTINUE_NULL);__builtin_unreachable();
}
void worker(void *automatic,wait_result_t) {
 autoJoin=automaticStart=automatic!=nullptr;
 quietBoot=autoJoin;
 if(!linuxFirst){
  keepLinux();
  // Before the first join: a new handshake needs the PMK of this one.
  PE_parse_boot_argn("pong-wifi-rekey",&nw_wifi_rekey,sizeof nw_wifi_rekey);
  unsigned agg=0;
  if(PE_parse_boot_argn("pong-wifi-agg",&agg,sizeof agg)&&agg<=256)__atomic_store_n(&nw_wifi_agg,agg,__ATOMIC_RELAXED);
  unsigned fix=0;
  if(PE_parse_boot_argn("pong-wifi-fix",&fix,sizeof fix)&&fix<=127)__atomic_store_n(&nw_wifi_fix,fix,__ATOMIC_RELAXED);
  unsigned most=0;
  if(PE_parse_boot_argn("pong-wifi-restart",&most,sizeof most)&&most<=MostRestarts)__atomic_store_n(&pong_wifi_restart,most,__ATOMIC_RELAXED);
  unsigned sleeps=1;
  if(PE_parse_boot_argn("pong-wifi-irq",&sleeps,sizeof sleeps)&&!sleeps)naps.allow(false);
 }
 traceState(1);
 if(!quietBoot)IOLog("PongWifi: corecrypto ready=%d\n",wifi_crypto_ready());
 log(6,"cold start, WCN6855 hw2.1 / 04866.5 / r32");
 if(!desktopReady()||cancel())finish(!cancel());
 if(autoJoin&&(autoGate()!=AutoGate::OptIn||!permitted()||cancel()||autoGate()!=AutoGate::OptIn))finish(false);
 if(!coldLink())finish(!cancel());
 state(2);
 if(cancel())finish(false);
 if(!wifiRoute(true))finish(true);
 state(3);
 if(cancel())finish(false);
 static const nw_wifi_events events={scanned,joined,lost,Answers::received};
 nw_wifi_set_events(&events);
 receiver=true;
 if(!armMsi())finish(true);
 blocks[0]={0,uint32_t(ArenaBytes),false};blockCount=1;
 static const lx_platform platform={now,sleep,poll,log,halt,alloc,freeHeap,dmaAlloc,dmaFree,dmaMap,dmaSync,fwGet};
 static nw_board board;
 board={const_cast<uint8_t *>(bar.v),0x200000,0x1103,uint16_t(msiCap),800,cfgRead,cfgWrite,msiTarget,mapPhys};
 if(!survey(false,true)||!image(true)||cfgWrite(4,2,6)||(cfg.r(4)&6)!=6){
  log(3,"bus master interlock");finish(true);}
 state(4);
 initDeadline=now()+90000;
 bool atHome=(nw_wifi_first_mhz=Air::slept?Air::home.mhz:0)!=0;
 int rc=nw_wifi_start(&platform,&board);
 if(rc){IOLog("PongWifi: ath11k start failed=%d\n",rc);finish(true);}
 unsigned rounds=0;
 bool ready=false,irqSeen=false;
 for(;;){
  if(!irqSeen&&__atomic_load_n(&msiArrivals,__ATOMIC_RELAXED)){irqSeen=true;log(6,"MSI delivered");}
  poll();
  if(counter(&asleep)&&canRestart())finish(false,true);
  if(__atomic_exchange_n(&stats,0u,__ATOMIC_ACQ_REL))summary();
  serviceRequests();
  if(ready){Answers::tick();restTick();}
  bool more=pong_wifi_drain();
  int busy=nw_wifi_step();
  if(busy<0||nw_wifi_firmware_error())finish(true);
  if(ready)pong_awdl_turn(!counter(&nw_wifi_rest)&&__atomic_load_n(&Air::view.on,__ATOMIC_RELAXED));      // off before a system sleep too
  if(!ready){
   if(nw_wifi_stats.last_err&&!complete)finish(true);
   nw_wifi_status st={};nw_wifi_status_get(&st);
   if(st.channels&&st.state!=NW_STA_OFF&&nw_wifi_stats.stage>=4){
    ready=true;
    if(!Air::open())finish(true);
    requestPort();
    if(!quietBoot)IOLog("PongWifi: station ready channels=%u stage=%u\n",st.channels,nw_wifi_stats.stage);
    // nw_sta_ready queues the first scan on this same dispatcher.
    state(5);initDeadline=now()+30000;
   }
  }
  if(ready&&complete){
   complete=false;
   if(atHome){
    atHome=false;
    if(!Air::homeHeard()&&!Air::look(nullptr)){initDeadline=now()+30000;continue;}
   }
   bool background=Air::background;
   Air::scanDone();
   if(background)continue;
   initDeadline=0;results();if(!quietBoot)reportMsi();
   if(autoJoin){
    if(!permitted())autoJoin=false;
    else if(counter(&phase)==7||counter(&phase)==8)down();
    else if(!retry.count)Air::initialSelection();
    else if(!Air::fallbackAt)Air::fallbackAt=now();
   }
  }
  // One turn covers MSI -> NAPI -> RX and at most 64 queued TX.
  // Drain ready work immediately, including work generated by callbacks.
  if(busy||more){
   hotUntil=now()+100;
   if(++rounds<8)continue;
  }
  rounds=0;
  unsigned v=counter(&phase);
  bool fast=v==4||v==5||v==12;
  const unsigned ms=(busy||more)?1:fast?5:v==15?idleMs():50;
  if(!ms)continue;
  const unsigned awdl=ready?pong_awdl_wait(ms):ms;
  waitWorker(awdl?awdl:1);
 }
}
}
extern "C" void PongWifiRandom(void *p,size_t n){read_random(p,n);}
extern "C" int pong_wifi_rest_text(char *text,unsigned size){
 const unsigned r=nw_wifi_resting();
 return snprintf(text,size,"rest=%u link=%u awake/asleep=%u/%u radio=%u changes=%u",counter(&pong_wifi_rest),linkRests,counter(&linkAwake),counter(&linkAsleep),r&1,r>>1);
}
// What goes out, as Ethernet. On the dispatcher, from ScanNet.cpp.
extern "C" void pong_wifi_sent(const uint8_t *frame,size_t len){if(Answers::watch.on())Answers::watch.sent(frame,unsigned(len),now());}
extern "C" int pong_wifi_watch(int set){
 if(set<0)return int(counter(&Answers::wanted));
 if(set>2)return EINVAL;
 __atomic_store_n(&Answers::wanted,unsigned(set),__ATOMIC_RELAXED);
 return 0;
}
extern "C" int pong_wifi_watch_text(char *text,unsigned size){
 using namespace opd2515_watch;
 const Watch &w=Answers::watch;const Counters &n=w.n;
 unsigned known=0;for(const auto &who:w.who)known+=who.heardMs!=0;
 return snprintf(text,size,"watch=%u now=%s asked=%u neighbours=%u suspicions=%u blind=%u answered=%u dead=%u held=%u done/helped: awake=%u/%u blockAck=%u/%u join=%u/%u last: acked=%u notAcked=%u group=%u",
   counter(&Answers::wanted),stepName(w.at),w.askSeconds,known,n.suspicions,n.blind,n.answered,n.dead,n.held,
   n.steps[kWakeUp],n.helped[kWakeUp],n.steps[kBlockAck],n.helped[kBlockAck],n.steps[kJoinAgain],n.helped[kJoinAgain],n.acked,n.notAcked,n.group);
}
extern "C" int pong_wifi_restart_text(char *text,unsigned size){
 return snprintf(text,size,"restarts=%u allowed=%u state=%u sleeps=%u heapKB=%u",restarts,counter(&pong_wifi_restart),counter(&phase),sleeps,unsigned(heapBytes/1024));
}
// Before and after a deep sleep (Sleep/PongSleep.cpp). First as with the switch in the settings, so the access point hears that we go and takes us again
// at once. Then the chip is switched off, Bluetooth's half too, which ends its session at state 16. Waits for that, some 0.3 s, during a start up to 5.
// After the wake it starts as after a fault of its firmware, and macOS joins again by itself.
// True: the chip has no power, so there is nobody who could write to the memory. The last core asks as well: no locks.
extern "C" bool pong_wifi_rests(void){
 const unsigned v=counter(&phase);
 return !tlmm.v||((!v||(v>=9&&v<=11)||v==Restarting)&&dark());
}
extern "C" bool pong_wifi_sleep(bool down){
 if(down){
  Air::systemSleep(true);
  signalWorker();
  for(unsigned ms=0;ms<1500&&!Air::left();ms+=10)IOSleep(10);
 }
 __atomic_store_n(&asleep,down,__ATOMIC_RELEASE);
 if(!down)Air::systemSleep(false);
 signalWorker();
 for(unsigned ms=0;down&&ms<5000&&!pong_wifi_rests();ms+=10)IOSleep(10);
 return pong_wifi_rests();
}
extern "C" unsigned pong_wifi_state(void){return __atomic_load_n(&phase,__ATOMIC_ACQUIRE);}
static int requestWifi(unsigned command,bool automatic) {
 unsigned v=pong_wifi_state();
 if(!command){
  __atomic_store_n(&autoDisabled,1u,__ATOMIC_RELEASE);
  if((v&&v<9)||v>=12){__atomic_store_n(&stopRequested,1u,__ATOMIC_RELEASE);signalWorker();bt_ring();}
  return 0;
 }
 unsigned enabled=0;
 if(!PE_parse_boot_argn("pong-wifi",&enabled,sizeof enabled)||enabled!=1)return EPERM;
 if(!desktopReady()||cancel())return EAGAIN;
 if(command==6){
  if(v<4||(v>=9&&v<=11)||v==Restarting)return EBUSY;
  __atomic_store_n(&stats,1u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command>=7&&command<=9){
  if(v!=13&&v!=15)return EBUSY;
  __atomic_store_n(&nw_wifi_rekey_test,command-6,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command==13){
  if(v!=15)return EBUSY;
  __atomic_store_n(&nw_wifi_rekey_test,4u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command==10){
  __atomic_store_n(&nw_wifi_count_again,1u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command==11||command==12){
  if(v<5||(v>=9&&v<=11)||v==Restarting)return EBUSY;
  __atomic_store_n(&nw_wifi_break,command-10,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if((command==2||command==4||command==5) && v>=5 && Air::blockManual())return EBUSY;
 if(command==4){
  if(v!=6||!__atomic_compare_exchange_n(&phase,&v,12u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
  __atomic_store_n(&joinRequest,1u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command==5){
  if(v!=13)return EBUSY;
  __atomic_store_n(&enableData,1u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command==3){
  if(v!=6)return EBUSY;
  __atomic_store_n(&attach,1u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command==2){
  if(((v<6||v>8)&&v!=14)||!__atomic_compare_exchange_n(&phase,&v,5u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
  __atomic_store_n(&rescan,1u,__ATOMIC_RELEASE);signalWorker();return 0;
 }
 if(command!=1)return EINVAL;
 WcnLease lease;
 if(!lease.held)return EAGAIN;
 unsigned expected=0;
 if(!__atomic_compare_exchange_n(&phase,&expected,1u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return EBUSY;
 thread_t t=nullptr;
 if(automatic&&(counter(&autoDisabled)||autoGate()!=AutoGate::OptIn)){state(0);return EAGAIN;}
 if(kernel_thread_start(worker,automatic?&autoDisabled:nullptr,&t)!=KERN_SUCCESS){state(0);return EAGAIN;}
 thread_deallocate(t);return 0;
}

extern "C" int pong_wifi_request(unsigned command){return requestWifi(command,false);}
static void autoWorker(void *,wait_result_t){
 // Only acquire loads before readiness. No IOResources, file, power or
 // MMIO operations. Allow for ADSP's own 300 one-second waits without
 // making a live USB command a requirement for unattended Wi-Fi.
 const uint64_t deadline=now()+360000;
 AutoGate previous=AutoGate::Desktop;
 bool first=true;
 for(;;){
  if(cancel()||counter(&autoDisabled)||pong_wifi_state()){
   IOLog("PongWifi: auto inactive\n");break;
  }
  if(now()>=deadline){IOLog("PongWifi: auto timeout\n");break;}
  AutoGate waiting=autoGate();
  if(first||waiting!=previous){
   IOLog("PongWifi: auto wait=%s\n",waiting==AutoGate::Desktop?"desktop":
         waiting==AutoGate::Adsp?"adsp":"opt-in");
   previous=waiting;
   first=false;
  }
  if(waiting!=AutoGate::OptIn){IOSleep(1000);continue;}
  // The flag lookup releases its vnodes before returning. Data may be late.
  if(pong_wifi_flag(0)){
   int rc=requestWifi(1,true);
   if(rc!=EAGAIN){
    if(rc)IOLog("PongWifi: auto rc=%d\n",rc);
    break;
   }
  }
  IOSleep(5000);
 }
 thread_terminate(current_thread());
}
extern "C" void pong_wifi_auto_probe(void){
 unsigned persist=0,enabled=0;
 if(!PE_parse_boot_argn("pong-data-ufs",&persist,sizeof persist)||persist!=1||
    !PE_parse_boot_argn("pong-wifi",&enabled,sizeof enabled)||enabled!=1)return;
 thread_t t=nullptr;
 if(kernel_thread_start(autoWorker,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
 else IOLog("PongWifi: auto worker unavailable\n");
}
