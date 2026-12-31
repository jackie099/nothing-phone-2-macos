// SPDX-License-Identifier: BSD-2-Clause-Patent
// All radio operations here run on the original PCIe dispatcher.
namespace Air {
bool background,nativeJoin;
constexpr unsigned SelectionMs=15000, BootSelectionMs=45000;
// Late en1 attachment uses airportd's interfaceAdded path. It initializes
// driverAvailable to false. KEV 55 is separate from power and carrier.
// A successful KEV post does not mean that a listener was attached yet.
// Repeat the same level at most twice, only during initial discovery.
bool named,selectionClosed;
unsigned notices;
uint64_t notifyAt;
void disconnected(const char *cause,int detail=0,unsigned delay=0){
 __atomic_store_n(&phase,14u,__ATOMIC_RELEASE);
 IOLog("PongWifi: state=14 cause=%s detail=%d retrySeconds=%u\n",cause,detail,delay);
}
uint64_t lastScan,linkAt,sampleAt,fallbackAt,backgroundUntil;
// After a sleep the first scan looks for the network of the last connection, on its channel only: 0.1 s instead of 1.5. Not there: then at all channels,
// before macOS hears of any scan (Worker.h).
bool slept;
struct {uint8_t name[32];unsigned length,mhz;} home;
bool homeHeard(){
 static nw_bss_info b;
 for(int i=0,n=nw_wifi_bss_count();i<n;i++)
  if(!nw_wifi_bss_get(i,&b) && b.ssid_len==home.length && !memcmp(b.ssid,home.name,home.length))return true;
 return false;
}
// The scan on the air, and when each channel had its last whole one (WifiScanPolicy.h).
nw_scan_want asked;
sheng_wifi_air visited;
int look(const nw_scan_want *want){
 asked=want?*want:nw_scan_want{};
 return want?nw_wifi_scan_want(want):nw_wifi_scan(nullptr,0);
}
// Not needed, the held networks answer. A join or a new link keeps the radio on its channel. A link that has settled asks again for what is 20 s old. With no
// link 3 s are enough: macOS' services ask one after the other for the same channels. A name that nobody has answered to is worth a scan of its own.
bool answered(const nw_scan_want &want,unsigned v,uint64_t t){
 if(!view.on || view.queued || view.started || v==12 || v==13)return true;
 const bool up=v==15;
 for(unsigned i=0,k;!up && i<want.names;i++){
  for(k=0;k<view.rows;k++)
   if(view.list[k].ssid_len==want.length[i] && !memcmp(view.list[k].ssid,want.name[i],want.length[i]))break;
  if(k==view.rows)return false;
 }
 return !sheng_wifi_scan_on_air(&visited,ShengWifiLinkUp,up?t-linkAt:SHENG_WIFI_LINK_SETTLE_MS,view.rows!=0,want.mhz,want.channels,
                                up?t:t+SHENG_WIFI_RESCAN_MS-3000);
}
void initialSelection(){
 fallbackAt=now()+BootSelectionMs;
}
void announce(uint64_t t){
 if(!named || selectionClosed || notices>=3 || counter(&phase)!=6)return;
 {
  Guard guard;
  if(!view.client || !view.generation || !view.on || view.resume ||
     view.disconnect || view.started || view.queued || view.up)return;
  if(!notifyAt){
   notifyAt=t+(slept?0:1000);   // after a sleep it is listening already
   // One extension for a late listener. Repeated reads cannot starve
   // the fallback. Allow a scan and native selection after the event.
   if(autoJoin && fallbackAt && fallbackAt<notifyAt+30000)fallbackAt=notifyAt+30000;
  }
  if(t<notifyAt || (view.scanning && t>=lastScan+60000))return;
  notifyAt=t+(notices?10000:4000);
  ++notices;
 }
 DriverEvent event={};
 event.version=1;event.available=1;event.eventID=notices;
 post(55,&event,sizeof event);
}
bool open(){
 uint16_t channels[128]={};
 unsigned n=nw_wifi_channels(channels,128);
 const bool first=!lock;
 if(first)lock=IOLockAlloc();
 if(!lock || n>128)return false;
 Guard guard;
 view.channelCount=n;
 memcpy(view.channels,channels,n*sizeof(uint16_t));
 if(first)view.on=true; // later it is as macOS has set it
 view.away=false;view.scanning=true;
 asked={};asked.channels=slept && home.mhz;asked.mhz[0]=home.mhz; // as the start has it (Worker.h)
 return true;
}
void scanStart(){if(lock){Guard guard;view.scanning=true;}}
void scanDone(){
 // Snapshot a complete scan before the Linux cache can be reset.
 static nw_bss_info scratch[48];
 unsigned used=0;
 int n=nw_wifi_bss_count();
 for(int i=0;i<n && used<48;i++){
  auto &r=scratch[used];
  memset(&r,0,sizeof r);
  if(!nw_wifi_bss_get(i,&r) && valid(r))++used;
 }
 {
  Guard guard;
  view.scanning=false;
  view.rows=used;view.captured=continuous();++view.generation;
  memcpy(view.list,scratch,sizeof(scratch));
 }
 lastScan=now();
 if(!nw_wifi_scan_aborted)sheng_wifi_air_mark(&visited,asked.mhz,asked.channels,lastScan);
 background=false;
 post(10);
}
void linkChange(const nw_bss_info *b,bool lost=false,unsigned reason=0){
 LinkEvent link={};
 uint32_t change[7]={};
 if(b){
  link.rssi=b->signal_dbm;
  link.noise=uint16_t(-95);
  link.snr=link.rssi>-95?uint16_t(link.rssi+95):0;
  change[6]=3;
 }else{
  link.down=1;link.lost=lost;link.reason=reason;change[6]=2;
  post(4,&link,sizeof link);
 }
 post(2);post(3,change,sizeof change);
 if(b)post(4,&link,sizeof link);
}
void completed(unsigned result,const nw_bss_info *b=nullptr,bool involuntary=false,unsigned reason=0){
 if(!lock)return;
 bool pending,modern,wasUp;
 {
  Guard guard;
  pending=view.started;modern=!pending || view.modern;wasUp=view.up;
  view.started=false;view.up=b!=nullptr;
  view.result=view.queued?0:result;
  if(b){
   view.current=*b;
   if(!++view.connection)++view.connection;
  }else memset(&view.current,0,sizeof view.current);
 }
 nativeJoin=false;
 // A successful profile association also has a real peer, authorization
 // and carrier. Publish its 27.3 completion before identity/link changes.
 // Never attribute it to an Apple80211 Associate request.
 if(pending || b){
  AssocEvent e={};e.result=result;e.valid=1;
  if(b){memcpy(e.attempts[0],b->bssid,6);memcpy(e.peer,b->bssid,6);if(pending)count(4);else note(AirProfileUp);}
  post(9,modern?&e:nullptr,modern?sizeof e:0);
 }
 if(b){linkAt=now();sampleAt=linkAt+1000;}
 if(b || wasUp)linkChange(b,involuntary,reason);
}
void shutdown(){
 if(!lock)return;
 {
  Guard guard;
  view.stopped=true;view.on=false;
  wipe(&view.target,sizeof view.target);
  if(view.queued){view.queued=false;view.started=true;}
 }
 completed(2);
}
// Restart.h. For macOS the access point is gone. Nothing is accepted until open().
void pause(){
 if(!lock)return;
 bool waiting;
 {
  Guard guard;
  view.away=true;
  wipe(&view.target,sizeof view.target);
  if(view.queued){view.queued=false;view.started=true;}
  waiting=view.scanning||view.scan;
  view.scanning=view.scan=view.disconnect=view.resume=view.afterLeave=false;
 }
 completed(2,nullptr,true);
 if(waiting)post(10);
}
// The dispatcher's part as before the first start: macOS hears "driver available" again and selects first.
void again(bool afterSleep){
 slept=afterSleep;
 background=nativeJoin=selectionClosed=false;
 notices=0;
 notifyAt=lastScan=linkAt=sampleAt=fallbackAt=backgroundUntil=0;
 visited={};
}
// A system sleep does what the switch in the settings does. The wake undoes it, unless macOS has said something else since.
void systemSleep(bool down){
 if(!lock)return;
 Guard guard;
 if(down?!view.on:!view.slept)return;
 uint32_t power[3]={1,1,!down};unsigned cursor=0;
 (void)submit(Power,sizeof power,reinterpret_cast<uint8_t *>(power),&cursor);
 view.slept=down;
}
// The goodbye has gone out, or there is nobody to say it to.
bool left(){
 const unsigned v=counter(&phase);
 const bool works=(v>=5&&v<=8)||(v>=12&&v<=15);
 return !lock||!works||!(view.powerEvent||view.disconnect||view.up);
}
void activated(){
 nw_bss_info current={};nw_wifi_current(&current);
 if(valid(current)){
  home.length=current.ssid_len;home.mhz=current.freq_mhz;memcpy(home.name,current.ssid,sizeof home.name);
  completed(1,&current);
 }else {
  if(pong_wifi_link(false))finish(true);
  nw_wifi_disconnect();
  completed(2);disconnected("invalid-peer");
 }
}
void refresh(uint64_t t){
 if(counter(&phase)!=15 || t<sampleAt)return;
 sampleAt=t+1000;
 nw_wifi_status status={};nw_wifi_status_get(&status);
 Guard guard;
 if(view.up && status.state==NW_STA_UP && !memcmp(view.current.bssid,status.bssid,6))
  view.current.signal_dbm=status.signal_dbm;
}
bool canActivate(){
 if(!lock)return true;
 Guard guard;
 return view.on && !view.disconnect && !view.queued;
}
bool wantsData(){
 Guard guard;
 return view.started && view.on && !view.disconnect;
}
bool blockManual(){
 if(!lock)return false;
 Guard guard;
 return !view.on || view.resume || view.queued || view.started || view.disconnect || view.scanning;
}
void relinquish(){
 selectionClosed=true;
 autoJoin=autoData=manualData=false;
 fallbackAt=0;retry={};
 __atomic_store_n(&joinRequest,0u,__ATOMIC_RELEASE);
 __atomic_store_n(&enableData,0u,__ATOMIC_RELEASE);
}
void detachStation(bool timeout,const char *cause="port"){
 relinquish();
 initDeadline=0;
 if(pong_wifi_link(false))finish(true);
 nw_wifi_disconnect();
 completed(timeout?9:2);
 disconnected(cause);
}
void tick(){
 if(!lock||view.away)return;
 uint64_t t=now();
 refresh(t);
 // No new scan or association while the previous hardware scan drains.
 if(background && t>=backgroundUntil)finish(true);
 unsigned v=counter(&phase);
 bool power=false,switchPeer=false,leave=false,join=false,expired=false,scan=false,held=false;
 Target a={};
 static nw_scan_want want;
 {
  Guard guard;
  power=view.powerEvent;view.powerEvent=false;
  leave=view.disconnect;view.disconnect=false;
  if(view.resume && view.on){
   view.resume=false;
   if(autoJoin && !leave && !view.started && !view.queued){
    // A cached query is synchronous. Refresh an expired initial list
    // before advertising readiness after a long off interval.
    if(v==6 && !selectionClosed && !view.scanning && t>=lastScan+60000)
     view.scan=true;
    if(fallbackAt<t+SelectionMs)fallbackAt=t+SelectionMs;
    // A failed attempt needs a fresh scan. Keep its budget and
    // never shorten a longer backoff on power-up.
    if(v==14 && retry.due<fallbackAt)retry.due=fallbackAt;
   }
  }
  expired=(view.started || view.queued) && t>=view.submitted && t-view.submitted>=30000;
  if(leave || expired){
   if(view.queued && (expired || !view.afterLeave)){
    view.queued=false;view.started=true;wipe(&view.target,sizeof view.target);
   }
   view.afterLeave=false;
  }else if(view.queued && !view.scanning && v!=5){
   // Switch only after the old peer and queued TX have been retired.
   if(v==12 || v==13 || v==15)switchPeer=leave=true;
   else{
    a=view.target;wipe(&view.target,sizeof view.target);
    view.queued=false;view.started=true;join=true;
   }
  }else if(view.scan && !view.scanning){
   view.scan=false;
   held=answered(view.want,v,t);
   if(!held){scan=true;view.scanning=true;want=view.want;}
  }
 }
 if(power)post(1);
 if(leave || expired){
  detachStation(expired,expired?"timeout":power?"power":switchPeer?"switch":"leave");
  return;
 }
 if(join){
  relinquish();
  state(12);nativeJoin=true;
  bool fixed=false,broadcast=true;
  for(auto octet:a.peer){fixed|=octet!=0;broadcast&=octet==255;}
  if(broadcast)fixed=false;
  const uint8_t *ap=fixed? a.peer:nullptr;
  int error=!a.bytes?nw_wifi_connect_open(a.name,a.length,ap):!wifi_crypto_ready()?ENOTSUP:
     a.cipher==6?nw_wifi_connect_pmk(a.name,a.length,ap,a.credential):
     nw_wifi_connect(a.name,a.length,ap,reinterpret_cast<char *>(a.credential),a.bytes);
  wipe(&a,sizeof a);
  if(error){completed(2);disconnected("native",error);}
  return;
 }
 if(scan){
  if(look(&want)){
   {Guard guard;view.scanning=false;}
   held=true;
  }else{background=true;backgroundUntil=t+30000;}
 }
 if(held)post(10);
 announce(t);
 // Give airportd first selection. A scan alone never takes ownership of
 // the link. Profile and automatic data still require their original flags.
 if(fallbackAt && t>=fallbackAt && !background && !blockManual()){
  bool allowed=autoJoin && permitted();
  unsigned expected=6;
  {
   // The flag lookup can sleep. Recheck airportd ownership under
   // its lock before claiming the profile request.
   Guard guard;
   if(!view.on || view.resume || view.queued || view.started || view.disconnect || view.scanning)return;
   fallbackAt=0;
   if(!allowed || !__atomic_compare_exchange_n(&phase,&expected,12u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
   __atomic_store_n(&joinRequest,2u,__ATOMIC_RELEASE);
  }
  traceState(12);
 }
}
} // namespace Air
