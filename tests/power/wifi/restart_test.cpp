// SPDX-License-Identifier: BSD-2-Clause-Patent
// The dispatcher, its restart, the part for macOS and Bluetooth's thread as built, on a clock of our own: with a made-up chip, a made-up
// Linux part whose variables lie in the same section as the real ones, and a made-up airportd. restart_test NAME. V=1: with the log.
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nw_abi.h"
#include "LinkNow.h"
#include "ScanWant.h"
#include <initializer_list>
extern "C" [[noreturn]] void _exit(int);
static int checks; static uint64_t ms=1000;
#define CHECK(c,...) do{checks++;if(!(c)){printf("FAIL %d at %llu ms: ",__LINE__,(unsigned long long)ms);printf(__VA_ARGS__);printf("\n");fflush(stdout);_exit(1);}}while(0)
// ---- threads: one runs at a time, a sleep hands over to the one that is due first
struct Thread{pthread_t p;pthread_cond_t c;uint64_t due;bool gone;void (*fn)(void *,int);void *arg;};
static Thread th[32];static unsigned threads=1,self;static pthread_mutex_t big=PTHREAD_MUTEX_INITIALIZER;static __thread unsigned me;
static void hand(bool gone){
 unsigned best=~0u;for(unsigned i=1;i<=threads;i++){unsigned k=(me+i)%threads;if(!th[k].gone&&(best==~0u||th[k].due<th[best].due))best=k;}
 if(th[best].due>ms)ms=th[best].due;
 self=best;if(best==me)return;
 pthread_cond_signal(&th[best].c);
 while(!gone&&self!=me)pthread_cond_wait(&th[me].c,&big);
}
extern "C" void IOSleep(unsigned n){th[me].due=ms+n;hand(false);}
extern "C" void IODelay(unsigned){}
static void *body(void *a){me=unsigned(uintptr_t(a));pthread_mutex_lock(&big);while(self!=me)pthread_cond_wait(&th[me].c,&big);th[me].fn(th[me].arg,0);CHECK(false,"a thread returned");return nullptr;}
typedef int kern_return_t,wait_result_t;typedef Thread *thread_t;enum{KERN_SUCCESS=0,THREAD_AWAKENED=0};static int noThread;
static kern_return_t kernel_thread_start(void (*fn)(void *,wait_result_t),void *arg,thread_t *t){
 if(noThread)return 5;
 Thread &n=th[threads];n.c=PTHREAD_COND_INITIALIZER;n.due=ms;n.fn=fn;n.arg=arg;*t=&n;pthread_create(&n.p,nullptr,body,reinterpret_cast<void *>(uintptr_t(threads++)));return 0;}
static void thread_deallocate(thread_t){}
static thread_t current_thread(){return th+me;}
[[noreturn]] static void thread_terminate(thread_t t){CHECK(t==th+me,"only itself");t->gone=true;hand(true);pthread_mutex_unlock(&big);pthread_exit(nullptr);}
#define THREAD_CONTINUE_NULL 0
static void thread_block(int){}
// ---- the kernel
static char logged[1<<20];
static void IOLog(const char *f,...){char b[600];va_list a;va_start(a,f);vsnprintf(b,sizeof b,f,a);va_end(a);strlcat(logged,b,sizeof logged);if(getenv("V"))printf("[%7llu] %s",(unsigned long long)ms,b);}
static void *IOMallocData(size_t n){return malloc(n);}
static void IOFreeData(void *p,size_t n){memset(p,0xdd,n);free(p);}
struct IOLock{bool held;};static IOLock *IOLockAlloc(){return new IOLock{};}
static void IOLockLock(IOLock *l){while(l->held)IOSleep(1);l->held=true;}static void IOLockUnlock(IOLock *l){l->held=false;}
static int PE_parse_boot_argn(const char *n,void *v,size_t){if(strcmp(n,"pong-wifi"))return 0;*static_cast<unsigned *>(v)=1;return 1;}
static uint64_t mach_continuous_time(){return ms*1000000;}static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *n){*n=t;}
static unsigned gpu=5,touch=208;static int shutting;
extern "C" int get_system_inshutdown(void){return shutting;}extern "C" void bt_ring(void){}
// ---- the board
namespace {
unsigned phase,stopRequested,rescan;bool quietBoot;uint64_t initDeadline;
static unsigned trace[256],traced;
void traceState(unsigned value){if(quietBoot)IOLog("PongWifi: state=%u\n",value);}
void bell();
void state(unsigned value){__atomic_store_n(&phase,value,__ATOMIC_RELEASE);trace[traced++]=value;bell();traceState(value);}
bool desktopReady(){return gpu==5&&touch==208;}
enum class AutoGate{Desktop,Adsp,OptIn};
AutoGate autoGate(){return desktopReady()?AutoGate::OptIn:AutoGate::Desktop;}
bool cancel(){return __atomic_load_n(&stopRequested,__ATOMIC_ACQUIRE)||get_system_inshutdown();}
uint64_t now(){return ms;}
void log(int level,const char *s){if(level<(quietBoot?5:7))IOLog("PongWifi[%d]: %s\n",level,s);}
}
// The chip: levels of the pins 80 to 207, what it was told, and that it writes into memory whenever it can.
static bool level[208],stuck[208];static bool liveRoute,armed;static unsigned lifeOfArena,lives;static int failLink,failRoute,failWithdraw,failStart,starts;
static bool alive(){return level[80]||level[81];}
static bool canWrite(){return level[80]&&level[94]&&liveRoute;}
struct Regs{bool v;unsigned r(unsigned o)const{unsigned p=80+o/4096;CHECK(p<208&&(o&4095)==4,"pin register %x",o);return level[p]?3:0;}void w(unsigned,unsigned){}};
struct Parf{unsigned r(unsigned){return 6;}void w(unsigned,unsigned){}};
static Regs tlmm;static Parf parf,cfg;static bool hostMmioReady=true;static struct{volatile uint8_t *v;}bar;static unsigned msiCap;
static void pin(unsigned p,unsigned,int v){if(v>=0&&!stuck[p])level[p]=v;}
constexpr size_t ArenaBytes=1<<20;static struct{unsigned at,bytes;bool used;}blocks[4];static unsigned blockCount;static bool dmaOwned;
static unsigned msiArrivals,dispatches,late,peakUs,pendingVectors;static uint64_t irqAt,nextCheck,hotUntil;static unsigned idleAgain;
static void reportMsi(){}
namespace {
#include "Idle.h"
Idle naps;
unsigned counter(const unsigned *p){return __atomic_load_n(p,__ATOMIC_RELAXED);}
// LinkRest.h: only that somebody asks. kern.pong_wifi_rest is 0 here, so the link must never be told to rest.
bool linkRests;unsigned linkAwake,linkAsleep;bool linkRest(bool on){CHECK(false,"link rests %d",on);return false;}void linkLook(){}
}
static unsigned idleMs(){return 10;}
static int dispatcher=-1;static bool woken;
static void signalWorker(){woken=true;if(dispatcher>=0&&th[dispatcher].due>ms)th[dispatcher].due=ms;}
static void waitWorker(unsigned n){if(woken){woken=false;return;}dispatcher=me;IOSleep(n);dispatcher=-1;woken=false;}
static bool isolation();static bool withdraw();
static int busy;extern "C" bool pong_audio_route_lock(void){if(busy)return false;busy=1;return true;}extern "C" void pong_audio_route_unlock(void){busy=0;}
static bool isolation(){CHECK(!liveRoute,"routed twice");if(failRoute){failRoute--;return false;}if(!desktopReady())return false;dmaOwned=liveRoute=true;return true;}
static bool withdraw(){if(!liveRoute)return true;if(!desktopReady())return false;if(failWithdraw){failWithdraw--;return false;}CHECK((!level[80]||stuck[80])&&!level[94],"the chip is off before its route goes");liveRoute=false;return true;}
static bool coldLink();static bool survey(bool,bool){return true;}static bool image(bool){return true;}static int cfgRead(int,int,uint32_t *){return 0;}static int cfgWrite(int,int,uint32_t){return 0;}
static int msiTarget(uint32_t *,uint32_t *,uint32_t *){return 0;}static void *mapPhys(uint64_t,size_t){return nullptr;}
static bool armMsi(){CHECK(!armed,"interrupts twice");armed=true;return true;}static void disarmMsi(){armed=false;}
namespace {
#include "Heap.h"
void *dmaAlloc(size_t,uint64_t *){return nullptr;}void dmaFree(size_t,void *,uint64_t){}uint64_t dmaMap(void *,size_t,int){return 0;}void dmaSync(uint64_t,size_t,int){}int fwGet(const char *,const uint8_t **,size_t *){return -1;}
[[noreturn]] void finish(bool,bool=false);
}
extern "C" int nw_wifi_firmware_error(void);
static void halt(){finish(true);}
static void poll(){if(cancel())finish(false);if(nw_wifi_firmware_error()){log(3,"firmware failed");halt();}if(initDeadline&&now()>initDeadline){log(3,"firmware/scan deadline");halt();}}
static void sleep(unsigned n){while(n){poll();unsigned part=n>100?100:n;IOSleep(part);n-=part;}poll();}
// ---- the made-up Linux part. All its variables lie where the real ones lie.
#define LINUX __attribute__((section("__DATA,__pong11")))
extern "C" {
LINUX int nw_wifi_scan_aborted=0;LINUX unsigned nw_wifi_rekey=0,nw_wifi_rekey_test=0,nw_wifi_agg=1,nw_wifi_count_again=0,nw_wifi_fix=31,nw_wifi_break=0,nw_wifi_band=0,nw_wifi_ghost=0,nw_wifi_rest=0,nw_wifi_first_mhz=0;LINUX struct nw_wifi_stats nw_wifi_stats={};
LINUX unsigned nw_wifi_reused=0,nw_wifi_allocated=0,nw_wifi_peak_rx=0,nw_wifi_step_busy=0,nw_wifi_step_idle=0,nw_wifi_refilled=0,nw_wifi_short=0,nw_wifi_rx_path[4]={},nw_wifi_tx_path[4]={};
}
LINUX static int running=0,firmwareError=0,secret=0;LINUX static unsigned sta=0,scanning=0;LINUX static uint64_t due=0;LINUX static const nw_wifi_events *ev=nullptr;LINUX static void *ring=nullptr;LINUX static int lockHeld=0;
static unsigned connects,scansAsked,goodbyes,homeScans;static nw_scan_want lastWant;static bool moved;LINUX static bool narrow=false;static uint8_t lastSwitches[4];
extern "C" {
int nw_wifi_firmware_error(void){return firmwareError;}
int nw_wifi_rekey_text(char *t,unsigned n){return snprintf(t,n,"rekey");}int nw_wifi_agg_text(char *t,unsigned n){return snprintf(t,n,"agg");}int nw_wifi_link_text(unsigned,char *,unsigned){return 0;}int nw_wifi_join_text(char *t,unsigned n){return snprintf(t,n,"join");}
unsigned nw_wifi_queue_drops(void){return 0;}int nw_wifi_dump_ready(void){return 1;}void nw_wifi_dump_words(void){}void nw_wifi_scrub(void){secret=0;}
void nw_wifi_set_events(const nw_wifi_events *e){ev=e;}
int nw_wifi_start(const lx_platform *p,const nw_board *){
 CHECK(!running&&!firmwareError&&!secret&&!sta&&!scanning&&!ring&&!lockHeld&&!nw_wifi_stats.stage&&!nw_wifi_break,"Linux starts as after a boot");
 CHECK(liveRoute&&level[80]&&level[94]&&blockCount==1&&!blocks[0].used&&blocks[0].bytes==ArenaBytes,"after the power, with the whole memory free");
 starts++;lifeOfArena=++lives;running=1;ring=p->alloc(100000);p->free(p->alloc(5000));memset(p->alloc(300),1,300);CHECK(heapBytes==100364,"the old heap is gone: %zu",heapBytes);nw_wifi_stats.stage=1;p->sleep_ms(1500);if(failStart){failStart--;nw_wifi_stats.last_err=-5;return -5;}nw_wifi_stats.stage=2;return 0;}
int nw_wifi_scan_want(const nw_scan_want *w){if(!running||scanning)return -1;scanning=1;narrow=false;scansAsked++;lastWant=*w;due=ms+(lastWant.channels?lastWant.channels*100:3000);nw_wifi_stats.scans++;return 0;}
int nw_wifi_scan(const uint8_t *,size_t){const nw_scan_want all{};return nw_wifi_scan_want(&all);}
int nw_wifi_bss_count(void){return running&&!(narrow&&moved)?1:0;}
static unsigned openJoins;static bool openNow,saeNow;int nw_wifi_sae(void){return sta==NW_STA_UP&&saeNow;}
int nw_wifi_bss_get(int i,struct nw_bss_info *b){if(i)return -1;memset(b,0,sizeof *b);b->ssid_len=4;memcpy(b->ssid,"test",4);b->caps=openNow?1:0x11;b->freq_mhz=5765;b->bssid[0]=2;return 0;}
static int connect(){if(!running||firmwareError)return -1;connects++;secret=1;sta=NW_STA_AUTH;due=ms+400;return 0;}
int nw_wifi_connect(const uint8_t *,size_t,const uint8_t *,const char *,size_t){return connect();}
int nw_wifi_connect_pmk(const uint8_t *,size_t,const uint8_t *,const uint8_t *){return connect();}
int nw_wifi_connect_open(const uint8_t *,size_t,const uint8_t *){openJoins++;openNow=true;return connect();}
unsigned nw_wifi_data_acked=0,nw_wifi_data_unacked=0;static unsigned windows,letGo,arps;static bool asked;
void nw_wifi_ba_again(void){CHECK(sta==NW_STA_UP,"without a link");windows++;}
void nw_wifi_let_go(void){CHECK(sta==NW_STA_UP,"without a link");letGo++;sta=NW_STA_IDLE;ev->link_lost(4);}
int nw_wifi_tx(const uint8_t *f,size_t n){CHECK(n==42&&f[12]==8&&f[13]==6&&f[21]==1&&f[0]==6&&!memcmp(f+28,"\xc0\0\2\x14",4)&&!memcmp(f+38,"\xc0\0\2\1",4),"asks the router");arps++;asked=true;nw_wifi_data_acked++;return 0;}
void nw_wifi_disconnect(void){if(sta==NW_STA_UP)goodbyes++;sta=NW_STA_IDLE;}
void nw_wifi_status_get(struct nw_wifi_status *s){memset(s,0,sizeof *s);s->state=sta;s->channels=running&&nw_wifi_stats.stage>=4?38:0;s->bssid[0]=2;}
unsigned nw_wifi_channels(uint16_t *c,unsigned){c[0]=5765;return 1;}
void nw_wifi_current(struct nw_bss_info *b){nw_wifi_bss_get(0,b);}
void nw_wifi_country_get(char *c){memcpy(c,"DE",3);}void nw_wifi_link_now(nw_link_now *l){*l={3,80,9,7800};}
// 0 goes on, 1 stops outside, 2 stops deep inside a wait with a lock held
static int stopNow;
extern unsigned pong_awdl;static bool awdlUp;
int nw_wifi_step(void){
 CHECK(!awdlUp||!nw_wifi_rest,"the radio rests with AWDL on it");
 CHECK(running,"step");if(canWrite())CHECK(lifeOfArena==lives,"memory of its own life");
 if(firmwareError)return firmwareError;
 if(nw_wifi_break||stopNow==1){stopNow=0;nw_wifi_break=0;firmwareError=-5;nw_wifi_stats.last_err=-5;return -5;}
 if(stopNow==2){stopNow=0;lockHeld=1;firmwareError=-5;nw_wifi_stats.last_err=-5;sleep(100);CHECK(false,"came back");}
 if(nw_wifi_stats.stage==2){nw_wifi_stats.stage=4;sta=NW_STA_IDLE;scanning=1;narrow=nw_wifi_first_mhz!=0;CHECK(!narrow||nw_wifi_first_mhz==5765,"the channel of the last network");homeScans+=narrow;nw_wifi_first_mhz=0;due=ms+(narrow?100:3000);return 1;}
 if(scanning&&ms>=due){scanning=0;if(sta==NW_STA_OFF)sta=NW_STA_IDLE;ev->scan_done();return 1;}
 if(sta==NW_STA_AUTH&&ms>=due){sta=NW_STA_UP;ev->connect_done(0);return 1;}
 return 0;}
int pong_wifi_flag(int){return 1;}int pong_wifi_join(void){return connect();}int wifi_crypto_ready(void){return 1;}
static bool carrier;static unsigned delivered;void pong_wifi_rx(const uint8_t *,size_t){delivered++;}bool pong_wifi_drain(void){return false;}void pong_wifi_net_stats(void){}int pong_wifi_en1(const uint8_t *){return 0;}
int pong_wifi_link(bool on){carrier=on;return 0;}
void read_random(void *p,size_t n){memset(p,4,n);}
extern unsigned pong_wifi_restart,pong_wifi_rest;unsigned pong_wifi_restart=3,pong_wifi_rest=0;unsigned nw_wifi_resting(void){return 0;}bool pong_panel_dark(void){return touch!=208;}
unsigned pong_air_counts[7];
// kern.pong_awdl: only when the second interface comes and goes
unsigned pong_awdl=0;static unsigned awdlTurns;
void pong_awdl_turn(bool air){CHECK(running&&(!air||(!nw_wifi_rest&&!firmwareError)),"AWDL without a radio");awdlTurns++;awdlUp=pong_awdl&&air;}
unsigned pong_awdl_wait(unsigned most){return awdlUp?0:most;}
unsigned pong_wifi_state(void);
}
// ---- airportd: hears the events
static struct{unsigned available,scanDone,assoc,down,up,power,failed;}heard;static bool native=true,joinsAfterLoss;static uint64_t joinAt;
extern "C" int pong_air_event(unsigned e,void *p,unsigned){
 if(e==55){heard.available++;if(native)joinAt=ms+500;}if(e==10)heard.scanDone++;if(e==1)heard.power++;if(e==3){if(static_cast<uint32_t *>(p)[6]==3)heard.up++;else{heard.down++;if(joinsAfterLoss)joinAt=ms+500;}}if(e==9){heard.assoc++;if(p&&static_cast<uint32_t *>(p)[133]!=1)heard.failed++;}return 0;}
#include "WcnLease.h"
#include "Worker_test.inc"
extern "C" {unsigned pong_air_boot_counts[AirMetricCount];}
// ---- Bluetooth
static unsigned btSessions,btDelay=150,btFault,btPark;static bool btHangs;
namespace {void bell(){}}
static int bt_offlineSeen;static bool mending;static void bt_offline(int e){CHECK(e,"an error for the client");bt_offlineSeen=e;mending=false;}
static void bt_mending(bool on){CHECK(!on||!mending,"told twice");mending=on;}static bool bt_rearm(){return true;}static bool bt_needed(){return true;}static bool pong_bt_flag(){return true;}static unsigned pauses;static bool bt_pause(){pauses++;return true;}
namespace bt {
#include "BtStop_test.inc"
static void record(int,int){}enum{Result,Faults,Overlay};static void bump(int){}static unsigned romOnly,native;static bool unclean;
static int cycle(bool,bool,bool &attempted){
 attempted=true;
 CHECK(!mending,"BlueTool still waits for a radio that starts");
 {WcnLease lease;if(!lease.held||stopped())return EBUSY;if(!desktopReady()||pong_wifi_state()<5)return EAGAIN;
  CHECK(level[80],"Bluetooth needs the rails and the clock");level[204]=true;level[81]=true;IOSleep(5);level[204]=false;
  for(int i=0;i<30;i++){IOSleep(100);if(stopped()){IOSleep(btDelay);level[81]=btHangs;return ECANCELED;}}}
 btSessions++;publish(13);
 int rc=0;for(;;){if(stopped()){rc=ECANCELED;break;}if(btFault){btFault=0;rc=EIO;break;}if(btPark){btPark=0;break;}IOSleep(200);}
 IOSleep(btDelay);level[81]=btHangs;return rc;}
#include "BtWorker_test.inc"
}
static bool coldLink(){
 CHECK(!level[80]&&!level[81]&&!level[94]&&!level[204]&&!liveRoute&&!armed,"cold: 80=%d 81=%d 94=%d 204=%d route=%d",level[80],level[81],level[94],level[204],liveRoute);
 CHECK(desktopReady(),"votes need the desktop");CHECK(phase==1,"state 1");CHECK(!running&&!firmwareError,"Linux as before the first start");
 tlmm.v=true;IOSleep(400);if(failLink){failLink--;return false;}level[80]=level[94]=true;IOSleep(800);return !cancel();}
// ---- the test
static bool until(unsigned want,unsigned most){for(uint64_t end=ms+most;ms<end;){if(phase==want)return true;IOSleep(20);}return phase==want;}
static int air(bool set,int type,unsigned n,uint8_t *d){static unsigned cur;int32_t v=0;uint32_t len=n;return pong_air_dispatch(set,type,&v,&len,d,&cur);}
static uint8_t big_[0x3c00];
static int associate(){memset(big_,0,sizeof big_);uint32_t w=1;memcpy(big_,&w,4);auto t=reinterpret_cast<Air::Target *>(big_+16);t->length=4;memcpy(t->name,"test",4);t->cipher=6;t->bytes=32;return air(true,Air::Associate,656,big_);}
// Without a password: key and cipher are 0, and so is the authentication. The old request has 16 bits for it, right after the lower half.
static int associateOpen(unsigned size,uint32_t lower,uint32_t upper,uint32_t cipher){memset(big_,0,sizeof big_);uint32_t w=1;memcpy(big_,&w,4);if(size==592){w=lower<<16;memcpy(big_+4,&w,4);w=upper|0xabcd0000;memcpy(big_+8,&w,4);}else{memcpy(big_+8,&lower,4);memcpy(big_+12,&upper,4);}
 auto t=reinterpret_cast<Air::Target *>(big_+(size==592?12:16));t->length=4;memcpy(t->name,"test",4);t->cipher=cipher;return air(true,Air::Associate,size,big_);}
static int scan(){memset(big_,0,sizeof big_);return air(true,Air::Scan,0x38,big_);}
// As airportd asks: request 86 with names, request 10 without, both with a list of channels (3 GHz bits wrong: a 6 GHz one).
static int ask(std::initializer_list<unsigned> channels,std::initializer_list<const char *> names={}){
 memset(big_,0,sizeof big_);const bool one=!names.size();uint32_t w;unsigned at=one?0x44:0x210,k=0;
 auto put=[&](unsigned o,uint32_t v){w=v;memcpy(big_+o,&w,4);};
 put(at,uint32_t(channels.size()));for(unsigned c:channels){const unsigned o=at+4+12*k++;put(o,1);put(o+4,c);put(o+8,c>200?0x2000:c<15?0xa:0x12);}
 k=0;put(8,uint32_t(names.size())+1);if(!one)for(const char *n:names){put(16+40*k,uint32_t(strlen(n)));memcpy(big_+20+40*k++,n,strlen(n));}else put(8,0);
 return air(true,one?Air::Scan:Air::Multiple,one?5528:0x14e8,big_);}
static int power(unsigned on){memset(big_,0,sizeof big_);memcpy(big_+8,&on,4);return air(true,Air::Power,12,big_);}
static bool powerIs(){memset(big_,0,sizeof big_);CHECK(!air(false,Air::Power,24,big_),"power");uint32_t v;memcpy(&v,big_+8,4);return v;}
static void airportd(void *,int){for(;;){IOSleep(100);if(pong_wifi_state()>=6){uint8_t p[24];(void)air(false,Air::Power,24,p);}if(joinAt&&ms>=joinAt&&(pong_wifi_state()==6||(joinsAfterLoss&&pong_wifi_state()==14))){joinAt=0;(void)associate();}}}
static void bluetooth(){IOSleep(5000);thread_t t;bt::publish(1);kernel_thread_start(bt::workerBT,&bt::native,&t);}
static void up();extern "C" void pong_wifi_sent(const uint8_t *,size_t);extern "C" int pong_wifi_watch(int);extern "C" int pong_wifi_watch_text(char *,unsigned);
static void up(){thread_t t;kernel_thread_start(airportd,nullptr,&t);CHECK(!requestWifi(1,true),"start");CHECK(until(15,60000),"first link, state %u",phase);CHECK(connects==1&&heard.up==1&&carrier&&ms<15000,"joined by macOS");}
static bool has(const char *s){return strstr(logged,s);}
static uint64_t stopAt;static void stopIt(int how){stopAt=ms;stopNow=how;for(int i=0;i<300&&stopNow;i++)IOSleep(20);CHECK(!stopNow,"stopped");IOSleep(400);}
static void backAgain(unsigned pause,unsigned nth){
 const unsigned before=connects;const auto was=heard;
 CHECK(phase==Restarting&&!carrier,"state %u",phase);IOSleep(1000);CHECK(!level[80]&&!level[81]&&!level[94]&&!liveRoute&&!armed,"all off");
 CHECK(until(1,pause*1000+3000)&&ms-stopAt>=pause*1000&&ms-stopAt<pause*1000+4000,"pause of %u s, was %llu ms",pause,(unsigned long long)(ms-stopAt));
 CHECK(until(15,60000),"back, state %u",phase);CHECK(connects>before&&heard.up==was.up+1&&heard.available>was.available&&carrier,"by macOS's own join");CHECK(restarts==nth,"count");}
static void stops(){
 up();bluetooth();IOSleep(10000);CHECK(btSessions==1&&level[81],"Bluetooth runs");
 nw_wifi_fix=29;nw_wifi_agg=8;nw_wifi_rekey=3;nw_wifi_band=5;nw_wifi_ghost=0;naps.allow(false);
 unsigned down=heard.down;stopIt(2);CHECK(heard.down==down+1,"macOS hears that the link is lost");CHECK(associate()==EBUSY&&scan()==EBUSY,"nothing is accepted meanwhile");CHECK(powerIs(),"power stays on");
 for(unsigned c=1;c<=12;c++)if(c!=10)CHECK(requestWifi(c,false)==EBUSY,"request %u",c);
 backAgain(5,1);CHECK(nw_wifi_fix==29&&nw_wifi_agg==8&&nw_wifi_rekey==3&&nw_wifi_band==5&&!naps.allowed,"switches stay");
 IOSleep(40000);CHECK(btSessions==2&&level[81],"Bluetooth is back");
 stopIt(1);backAgain(30,2);IOSleep(40000);CHECK(btSessions==3,"Bluetooth again");CHECK(!requestWifi(11,false),"by request");stopAt=ms;IOSleep(400);backAgain(120,3);IOSleep(40000);CHECK(btSessions==4,"and again");
 stopIt(1);IOSleep(2000);CHECK(phase==11&&!level[80]&&!level[81]&&!liveRoute&&!carrier,"the fourth stays off: state %u",phase);IOSleep(400000);CHECK(phase==11&&starts==4&&bt::phaseBT==11,"for good, Bluetooth %u",bt::phaseBT);CHECK(associate()==ENXIO,"macOS is told so");}
static void off(){up();bluetooth();IOSleep(10000);pong_wifi_restart=0;stopIt(2);IOSleep(1000);CHECK(phase==11&&trace[traced-2]==9&&!liveRoute&&!level[80],"as before");IOSleep(400000);CHECK(starts==1&&phase==11&&bt::phaseBT==11&&associate()==ENXIO,"for good");}
static void dark_(){up();touch=100;stopIt(1);CHECK(phase==Restarting&&liveRoute&&!level[80],"the route waits for the touch panel");IOSleep(3600000);CHECK(phase==Restarting&&liveRoute&&starts==1,"for as long as the screen is off");touch=208;CHECK(until(15,30000)&&starts==2,"then it goes on, state %u",phase);}
static void cancelled(){up();stopIt(1);CHECK(phase==Restarting,"waits");CHECK(!requestWifi(0,false),"off by request");IOSleep(1500);CHECK(phase==10&&associate()==ENXIO&&starts==1,"state %u",phase);IOSleep(100000);CHECK(phase==10,"stays");}
static void shutdown_(){up();stopIt(1);shutting=1;IOSleep(1500);CHECK(phase==10&&starts==1,"shutdown, state %u",phase);}
static void firstStart(){failLink=1;failStart=1;thread_t t;kernel_thread_start(airportd,nullptr,&t);CHECK(!requestWifi(1,true),"start");CHECK(until(Restarting,10000)&&associate()==ENXIO,"no link, and macOS has not met the radio yet");CHECK(until(15,90000)&&restarts==2&&starts==2,"third time lucky: state %u restarts %u",phase,restarts);}
static void route(){up();stopIt(1);failRoute=1;CHECK(until(11,30000),"state %u",phase);CHECK(starts==1&&restarts==1&&!level[80]&&!level[94],"no second try with the route");}
static void routeStays(){up();failWithdraw=5;stopIt(1);CHECK(until(11,30000)&&liveRoute&&starts==1&&has("route uncertain"),"state %u",phase);}
static void routeLater(){up();failWithdraw=1;stopIt(1);CHECK(until(15,30000)&&starts==2,"one refusal is asked again, state %u",phase);}
static void pinStays(){up();stuck[80]=true;stopIt(1);CHECK(phase==11&&starts==1&&has("reset output mismatch"),"state %u",phase);}
static void btStays(){up();btHangs=true;bluetooth();IOSleep(10000);stopIt(1);CHECK(phase==Restarting,"waits");CHECK(until(11,30000)&&starts==1&&has("still has power"),"state %u",phase);}
static void btStarts(){up();thread_t t;bt::publish(1);kernel_thread_start(bt::workerBT,&bt::native,&t);IOSleep(1000);CHECK(counter(&wcnBusy),"in the middle of its start");btDelay=6000;stopIt(1);CHECK(until(15,60000)&&starts==2,"waits for it, state %u",phase);IOSleep(60000);CHECK(btSessions==1&&level[81],"then Bluetooth");}
static void btParked(){up();bluetooth();IOSleep(10000);btPark=1;IOSleep(1500);btFault=0;stopIt(1);CHECK(until(15,60000),"state %u",phase);IOSleep(60000);CHECK(btSessions>=2&&level[81]&&bt::phaseBT==13,"phase %u",bt::phaseBT);}
static void btOwnFault(){up();bluetooth();IOSleep(10000);btFault=1;IOSleep(30000);CHECK(btSessions==2,"its own fault as before");CHECK(phase==15&&starts==1,"Wi-Fi does not care");bt::stopBT=1;IOSleep(1000);CHECK(bt::phaseBT==11&&!level[81],"ends");}
static void powerOff(){up();stopIt(1);CHECK(!power(0),"off in the pause");CHECK(until(6,60000),"starts all the same, state %u",phase);IOSleep(120000);CHECK(!powerIs()&&phase==6&&connects==1&&heard.power,"but does not join");CHECK(!power(1),"on");IOSleep(500);CHECK(!associate(),"macOS joins");CHECK(until(15,10000),"state %u",phase);}
// What macOS shows about the link: channel 153, 80 MHz wide, 802.11ac, 780 Mbit/s at step 9, Germany.
extern "C" int pong_air_public(int32_t);
static void told(){up();
 for(int type:{Air::Power,Air::State,Air::Rate,Air::Channel,Air::Rssi,Air::Channels})CHECK(pong_air_public(type)==1,"everybody may ask %d",type);
 for(int type:{Air::Name,Air::Peer,Air::Current,Air::Country,Air::Auth})CHECK(pong_air_public(type)==2,"tells where the phone is: %d",type);
 for(int type:{Air::Row,Air::Scan,Air::Multiple,Air::Associate,Air::Connection,Air::Result})CHECK(!pong_air_public(type),"changes something, or has one reader: %d",type);
 for(int type=0;type<600;type++)CHECK(pong_air_public(type)<=2&&(type<400||!pong_air_public(type)),"only what is known: %d",type);
 uint32_t w[6]={};auto asks=[&](int type,unsigned n){memset(w,0,sizeof w);return air(false,type,n,reinterpret_cast<uint8_t *>(w));};
 CHECK(!asks(Air::Channel,16)&&w[2]==153&&w[3]==0x410,"channel %u flags %x",w[2],w[3]);CHECK(!asks(Air::Phy,12)&&w[1]==0x19f&&w[2]==0x80,"mode %x",w[2]);
 CHECK(!asks(Air::Rate,8)&&w[1]==780,"rate %u",w[1]);CHECK(!asks(Air::Mcs,8)&&w[1]==9,"step %u",w[1]);CHECK(!asks(Air::Country,3)&&!memcmp(w,"DE",3),"country");
 CHECK(!asks(Air::Channels,1000)&&w[4]==0x92,"a channel of the list is 20 MHz: %x",w[4]);
 CHECK(!power(0),"off");IOSleep(300);CHECK(asks(Air::Channel,16)==ENOENT,"no channel");CHECK(!asks(Air::Rate,8)&&!w[1],"no rate");CHECK(!asks(Air::Phy,12)&&!w[2],"no mode");}
// Only a request that says so itself is one for a network without a password. WPA3 and user names bring no key either, or one we do not know.
static void withoutPassword(){up();uint32_t w[4]={};auto kind=[&]{memset(w,0,sizeof w);CHECK(!air(false,Air::Auth,16,reinterpret_cast<uint8_t *>(w)),"asked");return w[2];};
 CHECK(kind()==0x10,"WPA2: %x",w[2]);
 for(unsigned size:{592u,656u})for(uint32_t upper:{1u,4u,8u,0x10u,0x40u,0x80u,0x1000u,0x8000u})CHECK(associateOpen(size,1,upper,0)==EOPNOTSUPP,"authentication %x in %u bytes",upper,size);
 for(unsigned size:{592u,656u})for(uint32_t cipher:{1u,5u,6u,10u})CHECK(associateOpen(size,1,0,cipher)==EOPNOTSUPP,"cipher %u without a key",cipher);
 CHECK(!openJoins&&phase==15,"still the old link");
 for(unsigned size:{592u,656u}){const unsigned n=openJoins;openNow=false;CHECK(!associateOpen(size,1,0,0),"%u bytes",size);IOSleep(3000);CHECK(until(15,20000)&&openJoins==n+1,"joined, state %u",phase);CHECK(!kind(),"no password: %x",w[2]);}
 openNow=false;saeNow=true;CHECK(kind()==0x40,"WPA3: %x",w[2]);CHECK(!power(0),"off");IOSleep(300);CHECK(kind()==0x10,"no link: %x",w[2]);saeNow=false;
 uint8_t can[23];memset(can,0xee,sizeof can);CHECK(!air(false,Air::Caps,23,can),"what we can do");for(unsigned bit:{1u,3u,10u,48u,49u,75u,76u})CHECK(can[bit/8]>>bit%8&1,"says %u",bit);for(unsigned bit:{13u,32u,50u,77u})CHECK(!(can[bit/8]>>bit%8&1),"does not say %u",bit);}
// The scans of macOS' services: only the channels asked for, and none for what was just heard.
static void scans(){
 native=false;CHECK(!requestWifi(1,true),"start");CHECK(until(6,60000),"first scan");IOSleep(5000);unsigned n=scansAsked,done=heard.scanDone;
 auto went=[&](const char *what,unsigned channels,unsigned names,unsigned first){IOSleep(200+channels*100);CHECK(scansAsked==n+1&&heard.scanDone==done+1,"%s: goes on the air, %u scans %u answers state %u",what,scansAsked-n,heard.scanDone-done,phase);n++;done++;
  CHECK(lastWant.channels==channels&&lastWant.names==names&&(!channels||lastWant.mhz[0]==first),"%s: %u channels from %u, %u names",what,lastWant.channels,lastWant.mhz[0],lastWant.names);};
 auto held=[&](const char *what){IOSleep(300);CHECK(scansAsked==n&&heard.scanDone==done+1,"%s: answered at once",what);done++;};
 CHECK(!ask({153,7,157,233}),"three and one of 6 GHz");went("three",3,0,5765);CHECK(!ask({7,153}),"");held("two of them");
 CHECK(!ask({7,153},{"test"}),"");held("with a name that is there");CHECK(!ask({7,153},{"test","hidden"}),"");went("a hidden one",2,2,2442);CHECK(!strcmp(reinterpret_cast<char *>(lastWant.name[1]),"hidden"),"its name");
 CHECK(!ask({153,161}),"");went("one more",2,0,5765);IOSleep(3000);CHECK(!ask({153}),"");went("after 3 s",1,0,5765);
 CHECK(!ask({}),"");IOSleep(3200);went("all",0,0,0);CHECK(!ask({36,1}),"");held("part of all");
 IOSleep(20000);CHECK(!associate(),"join");CHECK(until(15,5000),"state %u",phase);n=scansAsked;done=heard.scanDone;CHECK(!ask({11}),"");held("a new link stays on its channel");IOSleep(16000);
 CHECK(!ask({11,1},{"hidden"}),"");went("a settled link",2,1,2462);IOSleep(15000);CHECK(!ask({1}),"");held("20 s");IOSleep(5000);CHECK(!ask({1}),"");went("after them",1,0,2412);
 nw_wifi_scan_aborted=1;CHECK(!ask({40}),"");went("broken off",1,0,5200);nw_wifi_scan_aborted=0;CHECK(!ask({40}),"");went("so again",1,0,5200);
 CHECK(ask({1},{"0123456789012345678901234567890123"})==EINVAL,"a name of 34");}
// A connection on which nothing comes back (Watch.h). macOS asks a server once a second; the router answers for both until `deaf`, then only after a repair.
enum Heals{Never,Bright,Window,Join};static bool deaf,serverDown,macosAsks=true;static Heals heals;static unsigned lost_,windowsThen,joinsThen;
static void network(void *,int){
 static uint8_t out[60]={6,1,1,1,1,1, 2,0,0,0,0,9, 8,0, 0x45,0,0,40, 0,0,0x40,0, 64,17,0,0, 192,0,2,20, 192,0,2,1, 0xc0,0,0,53, 0,20},in[60]={2,0,0,0,0,9, 6,1,1,1,1,1, 8,0, 0x45,0,0,40, 0,0,0x40,0, 64,17,0,0, 192,0,2,1, 192,0,2,20, 0,53,0xc0,0, 0,20},
  who[42]={2,0,0,0,0,9, 6,1,1,1,1,1, 8,6, 0,1,8,0,6,4,0,2, 6,1,1,1,1,1, 192,0,2,1, 2,0,0,0,0,9, 192,0,2,20},all[60]={0xff,0xff,0xff,0xff,0xff,0xff,6,1,1,1,1,1,8,0,0x45};
 for(unsigned n=0;;n++){IOSleep(250);
  if(sta!=NW_STA_UP||phase!=15){asked=false;continue;}
  if(deaf&&((heals==Bright&&!nw_wifi_rest)||(heals==Window&&windows>windowsThen)||(heals==Join&&connects>joinsThen)))deaf=false;
  if(n%4==0)ev->rx(all,60);                        // broadcasts always arrive
  if(asked){asked=false;if(!deaf)ev->rx(who,42);else lost_++;}
  if(n%4||!macosAsks)continue;
  pong_wifi_sent(out,60);nw_wifi_data_acked++;IOSleep(20);
  if(sta==NW_STA_UP&&phase==15&&!deaf){if(n%40==0)ev->rx(who,42);if(!serverDown)ev->rx(in,60);}
 }}
static void silent(){
 thread_t t;up();joinsAfterLoss=true;kernel_thread_start(network,nullptr,&t);auto &n=Answers::watch.n;using namespace opd2515_watch;auto fails=[](Heals h){heals=h;windowsThen=windows;joinsThen=connects;deaf=true;};
 IOSleep(120000);CHECK(!n.suspicions&&!arps&&delivered>200,"all is well: %u suspicions, %u questions, %u frames",n.suspicions,arps,delivered);
 serverDown=true;IOSleep(60000);CHECK(n.suspicions&&n.answered==n.suspicions&&!n.dead&&!letGo,"a server that is down is not our fault: %u of %u",n.answered,n.suspicions);serverDown=false;IOSleep(5000);
 pong_wifi_rest=2;touch=100;IOSleep(1000);CHECK(nw_wifi_rest,"dark");fails(Bright);IOSleep(20000);CHECK(!deaf&&n.helped[kWakeUp]==1&&!windows&&!letGo,"awake helps: %u",n.helped[kWakeUp]);CHECK(nw_wifi_rest,"and it rests again");touch=208;pong_wifi_rest=0;IOSleep(5000);
 fails(Window);IOSleep(20000);CHECK(!deaf&&n.helped[kBlockAck]==1&&windows==1&&!letGo,"new windows help: %u",windows);
 const auto was=heard;fails(Join);const uint64_t from=ms;while(deaf&&ms<from+60000)IOSleep(50);CHECK(!deaf&&letGo==1&&heard.down==was.down+1,"let go once: %u, macOS hears of it",letGo);CHECK(until(15,5000)&&carrier&&heard.up==was.up+1,"joined again");CHECK(ms-from<20000,"soon: %llu ms",(unsigned long long)(ms-from));
 IOSleep(10000);CHECK(n.helped[kJoinAgain]==1,"and counted");
 fails(Never);IOSleep(120000);CHECK(letGo==1&&n.held,"not again within five minutes");IOSleep(400000);CHECK(letGo>=2&&letGo<=3,"then rarely: %u",letGo);deaf=false;IOSleep(20000);
 CHECK(!pong_wifi_watch(2)&&pong_wifi_watch(-1)==2&&pong_wifi_watch(3)==EINVAL,"only counts");unsigned dead=n.dead,gone=letGo;fails(Never);IOSleep(30000);CHECK(n.dead>dead&&letGo==gone,"counted, not touched");
 CHECK(!pong_wifi_watch(0),"off");IOSleep(1000);dead=n.suspicions;IOSleep(60000);CHECK(n.suspicions==dead&&!Answers::watch.busy(),"nobody looks");
 pong_wifi_watch(1);deaf=false;IOSleep(20000);macosAsks=false;deaf=true;gone=letGo;IOSleep(60000);CHECK(letGo==gone,"nobody asked, nobody minds");
 char text[400];CHECK(pong_wifi_watch_text(text,sizeof text)<int(sizeof text),"text");}
static void powerTwice(){up();stopIt(1);CHECK(!power(0)&&!power(1),"off and on in the pause");CHECK(until(15,60000)&&powerIs(),"state %u",phase);}
static void systemSleeps(){up();bluetooth();IOSleep(20000);CHECK(!pong_wifi_rests()&&btSessions==1&&level[81],"at work");
 auto down=[](const char *what,unsigned most){const uint64_t t=ms;CHECK(pong_wifi_sleep(true)&&pong_wifi_rests()&&ms-t<most,"%s: at rest after %llu ms",what,(unsigned long long)(ms-t));
  CHECK(phase==Restarting&&!alive()&&!level[94]&&!level[204]&&!carrier,"%s: the chip is off",what);};
 auto on=[](const char *what){(void)pong_wifi_sleep(false);CHECK(until(6,8000),"%s: runs again, state %u",what,phase);};
 for(int n=1;n<=5;n++){const auto was=heard;const unsigned joins=connects;const int first=starts;touch=100;down("night",1500);CHECK(heard.down==was.down+1&&goodbyes==unsigned(n),"the link is closed once, and the access point knows");
  IOSleep(60000);CHECK(phase==Restarting&&starts==first&&!powerIs()&&pong_wifi_rests(),"nobody starts it meanwhile");CHECK(scan()==ENETDOWN&&associate()==ENETDOWN,"nor looks around");
  (void)pong_wifi_sleep(false);IOSleep(5000);CHECK(starts==first,"it waits for the screen");touch=208;CHECK(powerIs(),"on again");
  moved=n==3;const unsigned full=scansAsked;const uint64_t from=ms;CHECK(until(15,8000)&&carrier&&connects==joins+1&&heard.up==was.up+1,"macOS joins, state %u",phase);
  CHECK(homeScans==unsigned(n)&&scansAsked==full+(moved?1:0),"looks on its channel first, everywhere only if it is not there");CHECK(moved||ms-from<4500,"soon: %llu ms",(unsigned long long)(ms-from));moved=false;
  CHECK(restarts==0&&sleeps==unsigned(n)&&heapBytes==100364,"no fault: %u %u, heap %zu",restarts,sleeps,heapBytes);IOSleep(8000);CHECK(btSessions==unsigned(n)+1&&level[81]&&pauses==unsigned(n)&&!bt_offlineSeen,"Bluetooth is back, its client saw no fault");IOSleep(20000);}
 CHECK(!scan(),"scan");IOSleep(200);const unsigned scans=heard.scanDone;down("in a scan",3000);CHECK(heard.scanDone>scans,"it is answered");on("scan");
 CHECK(!power(0),"off by the owner");IOSleep(300);down("off",1000);on("off");IOSleep(20000);CHECK(!powerIs()&&phase==6,"stays off");
 CHECK(!power(1),"on");IOSleep(300);down("again",1000);CHECK(!power(0),"off by macOS in the middle");on("again");IOSleep(1000);CHECK(!powerIs(),"that counts");CHECK(!power(1),"on");
 IOSleep(100);stopNow=1;IOSleep(400);CHECK(phase==Restarting&&restarts==1,"a fault");CHECK(pong_wifi_sleep(true),"it has no power already");IOSleep(60000);CHECK(phase==Restarting,"no start in a sleep");on("fault");
 IOSleep(5000);down("start",1500);(void)pong_wifi_sleep(false);IOSleep(700);CHECK(phase&&phase<5,"in the middle of a start");down("start",5000);on("start");
 stuck[80]=true;CHECK(!pong_wifi_sleep(true)&&phase==11&&!pong_wifi_rests(),"a chip that keeps its power is no rest, state %u",phase);(void)pong_wifi_sleep(false);}
static void awdl(){up();IOSleep(1000);CHECK(!awdlUp,"off");pong_awdl=1;IOSleep(400);CHECK(awdlUp,"on");
 for(int n=0;n<3;n++){pong_wifi_rest=2;touch=100;IOSleep(1000);CHECK(!awdlUp&&nw_wifi_rest,"dark: the radio rests, without AWDL");touch=208;IOSleep(1000);CHECK(awdlUp&&!nw_wifi_rest,"bright");}
 pong_wifi_rest=0;CHECK(!power(0),"off by the owner");IOSleep(500);CHECK(!awdlUp,"off with Wi-Fi");CHECK(!power(1),"on");IOSleep(500);CHECK(awdlUp,"on with Wi-Fi");
 IOSleep(20000);CHECK(pong_wifi_sleep(true)&&!awdlUp,"it went before the power");const unsigned was=awdlTurns;IOSleep(60000);CHECK(awdlTurns==was,"nobody asks a chip without power");(void)pong_wifi_sleep(false);CHECK(until(6,8000),"state %u",phase);IOSleep(20000);CHECK(awdlUp,"back after the sleep");
 stopIt(1);awdlUp=false;CHECK(until(6,60000),"state %u",phase);IOSleep(20000);CHECK(awdlUp,"back after a fault");pong_awdl=0;IOSleep(500);CHECK(!awdlUp,"off");}
static void askedBefore(){up();IOSleep(30000);CHECK(!associate(),"another join");CHECK(until(12,5000)||true,"");const unsigned failed=heard.failed;stopIt(1);CHECK(heard.failed==failed+1,"it gets its answer");CHECK(until(15,60000),"state %u",phase);
 IOSleep(30000);const unsigned scans=heard.scanDone;CHECK(!scan(),"scan");IOSleep(200);stopIt(1);CHECK(heard.scanDone==scans+1,"a scan under way is answered");}
static void profile(){native=false;thread_t t;(void)t;CHECK(!requestWifi(1,true),"start");CHECK(until(15,90000)&&connects==1,"by the profile");stopIt(1);CHECK(until(15,120000)&&connects==2&&starts==2,"again by the profile, state %u",phase);}
static void noneLeft(){up();noThread=1;stopIt(1);CHECK(phase==11&&associate()==ENXIO,"no thread: state %u",phase);}
int main(int,char **argv){
 setvbuf(stdout,nullptr,_IOLBF,0);th[0].c=PTHREAD_COND_INITIALIZER;pthread_mutex_lock(&big);level[95]=level[96]=true;
 static const struct{const char *name;void (*f)();}all[]={{"stops",stops},{"told",told},{"withoutPassword",withoutPassword},{"scans",scans},{"silent",silent},{"off",off},{"screenOff",dark_},{"cancelled",cancelled},{"shutdown",shutdown_},{"firstStart",firstStart},{"route",route},{"routeStays",routeStays},{"routeLater",routeLater},{"pinStays",pinStays},{"btStays",btStays},{"btStarts",btStarts},{"btParked",btParked},{"btOwnFault",btOwnFault},{"powerOff",powerOff},{"powerTwice",powerTwice},{"systemSleeps",systemSleeps},{"awdl",awdl},{"askedBefore",askedBefore},{"profile",profile},{"noThread",noneLeft}};
 if(!argv[1]){for(auto &a:all)puts(a.name);return 0;}
 for(auto &a:all)if(!strcmp(a.name,argv[1])){a.f();printf("PASS %s %d checks, %llu s\n",a.name,checks,(unsigned long long)(ms/1000));fflush(stdout);_exit(0);}
 return 2;}
