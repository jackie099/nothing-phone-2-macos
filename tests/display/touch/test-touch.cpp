// Host harness. The production worker, GPIO, clock, EV, FIFO and Berlin paths
// are unmodified. The only simulated surfaces are OS services and hardware.
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <string>
#include <vector>
#include <algorithm>
extern "C" int pong_touch_request(unsigned);
extern "C" unsigned pong_touch_state();
static unsigned hardwareStep();
static void (*onGpi)(unsigned);
using wait_result_t = int;
using thread_t = void *;
[[maybe_unused]] constexpr int KERN_SUCCESS = 0;
static unsigned now, delayed, jobs, requests, accesses, afterFailure;
static bool defer, failLaunch, cancelPoll, cancelPulse, sealed, interlock;
static std::string logs;
// The clock in nanoseconds, as absolute time.
static void IOSleep(unsigned);
static uint64_t mach_absolute_time(){return now*1000000ull;}
static void absolutetime_to_nanoseconds(uint64_t t,uint64_t *ns){*ns=t;}
static void nanoseconds_to_absolutetime(uint64_t ns,uint64_t *t){*t=ns;}
static void clock_delay_until(uint64_t t){while(mach_absolute_time()<t)IOSleep(1);}
extern "C" {
void pong_usbirq_ring(){}
int pong_rest;uint64_t pong_gpu_touch_at;void pong_cpufreq_touch(){}
bool pong_display_edge(uint64_t,uint64_t *,uint64_t *){return false;} // no display clock to follow
void pong_ltpo_touch(){}
int PE_parse_boot_argn(const char *,void *,int){return 0;}
unsigned kdebug_enable;void kernel_debug(uint32_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t){}
}
[[maybe_unused]] static void pong_panel_contact() {}
[[maybe_unused]] static bool pong_panel_blank() {return false;}
[[maybe_unused]] static void pong_panel_dark_contact() {}
namespace PongUsb {
#include "TouchRecord.h"
#include "UsbBank.h"
}
static void (*onSleep)();
static unsigned timeLimit=1000000;
static bool bsdShutdown, wantContinuous;
static std::vector<unsigned> minuteTimes;
extern "C" {
volatile uint32_t native_legacy_stage, pong_display_copies, pong_display_transfers;
int pong_metal_pid;
int get_system_inshutdown(){return bsdShutdown;}
void pong_smp_line(const char *line){
  assert(hardwareStep()==208);
  assert(strstr(line,"pong-touch: IRQ minute ")==line);
  assert(minuteTimes.empty()||now-minuteTimes.back()>=60000);
  minuteTimes.push_back(now);logs+=line;
}
}
static void input();
static void pollCdc();
static void IOSleep(unsigned n) {
  now += n;pollCdc();
  assert(now<timeLimit);
  if(onSleep)onSleep();
  if(n==20)input();
  if ((n==5 && cancelPoll) || (n==1 && cancelPulse)) {
    assert(pong_touch_request(1)==EBUSY);
    assert(!pong_touch_request(0) && pong_touch_state()==16);
    assert(pong_touch_request(1)==EBUSY);
    cancelPoll=cancelPulse=false;
  }
}
static void IODelay(unsigned n){if(n==20){pollCdc();return;} delayed+=n;}
static void thread_terminate(void *) {}
static void *current_thread(){return nullptr;}
static void thread_deallocate(thread_t) {}
static int kernel_thread_start(void (*worker)(void *,int),void *,thread_t *) {
  if(failLaunch)return 1;
  ++jobs;
  if(!defer)worker(nullptr,0);
  return 0;
}
static void IOLog(const char *fmt, ...) __attribute__((format(printf,1,2)));
static void IOLog(const char *fmt, ...) {
  char buf[1024];va_list ap;va_start(ap,fmt);
  int n=vsnprintf(buf,sizeof buf,fmt,ap);va_end(ap);
  assert(n>0&&n<int(sizeof buf));
  logs+=buf;
  if(strstr(buf,"no more MMIO"))interlock=true;
}
// Model synchronous unbuffered output separately from IOLog. Each
// peripheral access must consume one fresh, fenced marker.
static std::string transcript, stamp;
static bool trackTrace, flushed;
static unsigned fences, checked;
static void traceFlush(int option) {
  assert(option==15); ++fences;
  if(stamp.find("pong-touch:")==0) {
    logs+=stamp;
    if(stamp.find("no more MMIO")!=std::string::npos)interlock=true;
  }
  flushed=true;
}
#define __builtin_arm_dsb traceFlush
extern "C" void console_write_unbuffered(char c){
  if(flushed)stamp.clear();
  flushed=false;stamp+=c;
  if(trackTrace)transcript+=c;
}
static void put16(uint8_t *p,unsigned x){p[0]=x;p[1]=x>>8;}
static void seal(uint8_t *p,unsigned n){
  unsigned sum=0;for(unsigned i=0;i<n-2;++i)sum+=p[i];put16(p+n-2,sum);
}
static uint8_t chip[0x20000];
static unsigned Report, peerDelay;
static void frame(unsigned count){
  auto p=chip+Report;
  p[0]=128;p[2]=count;seal(p,8);
  for(unsigned i=0;i<count;++i){
    auto t=p+8+i*8;t[0]=i<<4;put16(t+2,1079-i);put16(t+4,2411-i);
  }
  if(count)seal(p+8,count*8+2);
}
enum Fault { Good, BusyPeer, ChangedPeer, InvalidEE, InvalidId, BadFields, MissingEE,
             BlockMask, BadLog, NoLatch, StuckStatus, BadAck, NoRelease, ClearState, CancelAlloc,
             BadClock, NoVote, DropVote, MissingMap, LateMode, BusySE, LostClock, IgnoreSerial,
             ShortRx, ControllerFail, Timeout, LastWord, IgnoreRestore, CancelRead, DeadChip, BadReset,
             NoMemory, ShortPage, LostRoute, BankFault, GlobalFault, Race, IgnoreRoute, IgnoreMatch,
             IgnoreRemove, IgnoreFault, WrongTre, WrongHigh, BadCode, ShortEvent, ErrorStatus,
             WrongType, WrongChannel, CancelPosted, NoEvent, EngineFailure, DmaError, GpiError,
             SleepPeer, WrongState, StaleRx, BlankWire, BadChecksum, Overrun, Underrun, TwoEvents,
             RxOnly, Duplicate, BadProducer, BadTxRp, StaleRxRp, NoRxLatch, WrongRxID, OldDefault,
             BadDefault, CancelStart, StopFail, StopTransition, ResetDefault, IgnoreEv, BadTxFields,
             BadEr, RxStartFailure, Sibling, LatePeer, BadBase,
             BadEvHigh, AfterInstall, HalfStart, BeforeTx, BadRxSetup, IgnoreSetting,
             BadRestore, ChangedRoute, PeerRoute, CancelMatch, MidReleaseFault, BadStopEcho, GpiGlobal,
             AfterHighPort, BadQos, EarlyScratch, StickyScratch, InaccessibleScratch, StickyState, ChNotice, BothNotice, BadMask, TempMask, LateSecond,
             EarlyIrq, NoIeob, PendingDone, PendingBusy, StuckIeob, LateIrq, Coalesced, LateEvIrq, LiveProducer, StopFailTx, TxErr, TypeOnly,
             TimeLimit, StaleEvent, NoTxEvent, StuckSe, LateDone, LostAck,
             DelayedRx, OwnFault, Stalled, AsidHint, BusySync, LateSync, SlowSync, BadTcr, BadTTBR,
             NoDisable, BadLeaf, BadExtra, DriftCB, DriftPair, SharedCB, AfterCheck, Replaced, BadTreAfter, BadRequestAfter, EarlyWrite, QFault, QSyncFail, QCollision, QBadLeaf, QMoved, QChanged, CdcTimeout, CdcEventTimeout, CdcEnd,
             Live0851, BadPair, ChInError, SeCancel, SeAbort, SeStuck, GeneralBus, ForeignSource,
             SEUnknown, NoEVReset, NoErrReset, NoStopBad, SeLoop, SEStuckDma, BothInError,
             TwoBadEvents, DualFault, SeEdge, SeControlBusy };
static Fault inject;
static std::string cdc;
static void pollCdc(){
  using namespace PongUsb::TouchRecord;
  uint8_t out[128];
  if(inject==CdcTimeout)return;
  unsigned n=take(out,64);
  if(!n)return;
  std::string line((char*)out,n);
  assert(n%64&&!take(out,64));
  if(line.find("CDC EV0[")!=std::string::npos){
    assert(logs.find("RAM EV0[")!=std::string::npos&&logs.find("interlock UNEXP_ERR")==std::string::npos);
    if(inject==CdcEventTimeout)return;
    if(inject==CdcEnd){assert(finish(false));return;}
  }
  cdc+=line;assert(finish(true));
}
constexpr unsigned GPI=0x914000, SE=0x990000, GCC=0x100000, PADS=0xf110000, GPIO=0xf114000;
static std::vector<unsigned> startup;
static bool dropLast;
static unsigned hw[0x18000/4],reg[0x4000/4],gpioPins[4],votes,branch;
static unsigned gReads,gWrites,cmds,evWrites,seReads,seWrites,pinWrites,gccWrites,txns,lowAt,highAt;
static unsigned cutAt,cutAtG, regLoss;
static unsigned softIndex,softAt,softAddr,softPa,softPattern;
static std::vector<uint8_t> tx,rx;
static unsigned &G(unsigned o){assert(!(o%4)&&o<sizeof hw);return hw[o/4];}
static unsigned &R(unsigned o){assert(!(o%4)&&o<sizeof reg);return reg[o/4];}
static void access(){
  ++accesses;
  if(sealed||interlock)++afterFailure;
  if(afterFailure)fprintf(stderr,"fault %u g=%u se=%u cut %u/%u state %u\n%s",unsigned(inject),gReads+gWrites,seReads+seWrites,cutAtG,cutAt,pong_touch_state(),logs.c_str());
  assert(!afterFailure && "MMIO after terminal error");
}
static unsigned damage(unsigned v){sealed=true;return v;}
#include "test-dma.h"
#include "test-power.h"
static void precheck(unsigned pa,unsigned o,bool store=false,unsigned v=0){
  if(traceDisabled()){assert(!store||pa==SE||pa==GPI);return;}
  if(hardwareStep()<194&&pong_touch_state()!=16)return;
  if(!flushed&&(pa==RSC||pong_touch_state()==16))return;
  assert(!store || (pong_touch_state()!=202 && pong_touch_state()!=204));
  assert(flushed);
  if(pa==GCC&&!store){
    unsigned order[]={0x27004,0x27008,0x33000,0x3300c,0x274e8,0x274f8,0x62008,0x274dc,0x27500};
    assert(stamp.size()==1&&stamp[0]>='1'&&stamp[0]<='9'&&order[stamp[0]-'1']==o);
  }else{
    char ch=pa==GPI?'g':pa==SMMU?'m':pa==SE?'s':pa==PADS?'t':pa==GPIO?'p':pa==DB?'d':pa==RSC?'r':'c';
    char b[40];
    if(store)snprintf(b,sizeof b,"!%c%x=%08x ",ch-32,o,v);
    else snprintf(b,sizeof b,"!%c%x ",ch,o);
    assert(stamp==b);
  }
  ++checked;
  stamp.clear();flushed=false;
}
static void seStore(unsigned o,unsigned v){
  ++seWrites;
  if(R(0x64)){
    assert(gWrites&&R(0xe18)==15&&R(0x258)&&!R(0xe1c));
    if(o==0x604){
      assert(!arms&&model[0]==4&&model[1]==4&&R(0x40)==1&&posted&&S(qMatch())&&S(ms()));
      assert((v==4&&logs.find("issue SE4 CANCEL")!=std::string::npos)||
             (v==2&&logs.find("issue SE4 ABORT")!=std::string::npos));
      if(inject==SeCancel||(inject==SeAbort&&v==2)){
        R(0x40)=0;R(0xe40)=0;R(0x610)|=v==4?16:32;
      }
      return;
    }
    if(o==0x618||o==0x648||o==0xc44||o==0xd44){
      unsigned &raw=R(o-(o<0xc00?8:4));
      unsigned mask=o==0x618?0x8000080u:o==0x648?0x8000000u:0;
      assert(!R(0x40)&&!R(0xe40)&&posted&&v&&(raw&~mask)==v);
      assert(!(v&~(o<0xc00?1u:3u))||(!arms&&model[0]==4&&model[1]==4));
      if(inject!=StuckSe)raw&=~v;
      if(dropLast && o==0x618){R(0x610)&=~0x8000000u;R(0x640)&=~0x8000000u;}
      return;
    }
    assert(o==0x810||o==0x814||o==0x614||o==0x644||o==0x25c);
    if(o==0x614&&((inject==IgnoreSetting&&v)||(inject==BadRestore&&!v)))return;
    R(o)=v;return;
  }
  assert(!gWrites);
  assert(!R(0xe1c));
  if(o!=0xe18)assert(!R(0xe18));
  switch(o){
    case 0x48:
      if((inject==IgnoreSerial&&v==0x51)||(inject==IgnoreRestore&&v==0x11))return;
      break;
    case 0x224:case 0x22c:case 0x230:case 0x24c:case 0x250:case 0x254:
    case 0x258:case 0x25c:case 0x260:case 0x264:case 0x268:case 0x26c:
    case 0x270:case 0x278:case 0x284:case 0x288:case 0x614:case 0x80c:
    case 0x810:case 0x814:case 0xe18:break;
    case 0x618:assert(v==R(0x610)&&v&1);R(0x610)=0;
      if(inject==CancelRead)assert(!pong_touch_request(0));
      return;
    case 0x600:
      assert(v==(3u<<27)&&!R(0x258)&&R(0x614)==0x7f007e3f);
      assert(tx.empty()&&rx.empty()&&R(0x48)==0x51);
      assert(R(0x260)==0x7f8fe&&R(0x264)==0xffefe&&R(0x268)==4);
      assert(R(0x284)==0x7f8fe&&R(0x288)==0xffefe);
      assert(R(0x810)==13&&R(0x814)==14&&R(0x26c)<=52);
      ++txns;R(0x40)=1;return;
    case 0x700:{
      unsigned n=R(0x26c);assert(n==R(0x270)&&n>8);
      for(unsigned j=0;j<4&&tx.size()<n;++j)tx.push_back(v>>(8*j));
      if(tx.size()!=n)return;
      unsigned a=0;for(unsigned j=1;j<5;++j)a=(a<<8)|tx[j];
      assert(tx[0]==0xf1&&tx[5]==255&&tx[6]==255&&tx[7]==255);
      for(unsigned j=8;j<n;++j)assert(!tx[j]);
      assert((a==0x10014&&n==36)||(a>=0x10070&&a+n-8<=0x10070+190)||
             (a>=Report&&a+n-8<=Report+90));
      if(pinWrites)assert(pinWrites==3&&now-highAt>=105);
      tx.clear();
      if(inject==Timeout)return;
      if(!(gpioPins[1]&1)||inject==DeadChip)rx.resize(n);
      else {rx.resize(8);rx.insert(rx.end(),chip+a,chip+a+n-8);}
      if(inject==ShortRx)rx.resize(n-4);
      R(0x610)=inject==ControllerFail?3:1;
      R(0x40)=0;return;
    }
    default:assert(false && "unexpected SE store");
  }
  R(o)=v;
}
namespace PongUsb {
static unsigned smmuSlot,smmuBank,smmuPages;
constexpr unsigned kSmmuFsrFault=0xc00001fe;
static uint64_t nowMs(){return now;}
struct Map {
  unsigned pa=0;
  bool p=false;
  bool open(unsigned base,unsigned len){
    access();
    if(base==PADS||base==DB||base==RSC||base==GPIO){
      assert((pong_touch_state()==205||(pong_touch_state()==206||pong_touch_state()==207||hardwareStep()==208))&&!posted);
      assert(len==(base==DB?0x20000:base==RSC?0x10000:0x4000));
      pa=base;return p=true;
    }
    assert((base==GPI&&len==0x18000)||((base==SE||base==GPIO)&&len==0x4000));
    if(base!=GPIO)assert(votes==0x4002c3c0&&branch==0x4220);
    if(inject==MissingMap&&base==GPI)return false;
    pa=base;return p=true;
  }
  unsigned r(unsigned o){
    precheck(pa,o);
    unsigned v=raw(o);
    // One transient readback error from the first route store through
    // teardown. Avoid injecting actual faults in this comparison sweep.
    if(!swrites||pa==GCC||pa==PADS||pa==GPIO||pa==RSC||pa==DB)return v;
    if(pa==SMMU&&(o==0x48||o>=0x1000))return v;
    if(pa==GPI&&(o==0x3100||o==0x3118))return v;
    if(pa==SE&&(o==0x610||o==0x640||o==0xc40||o==0xd40))return v;
    if(++softIndex!=softAt)return v;
    softAddr=o;softPa=pa;
    if(softPattern==1)return 0;
    if(softPattern==2)return v^0x100000;
    return v^16;
  }
  unsigned raw(unsigned o){
    access();assert(p);
    if(pa==PADS){
      assert(o<=0x3000&&!(o%4096));return padCfg[o/4096];
    }
    if(pa==RSC)return powerRead(o);
    if(pa==DB)return D(o);
    if(pa==SMMU)return sRead(o);
    if(pa==GPIO){
      assert(o==0||o==4||o==0x1000||o==0x1004);
      if(o==0x1004 && pinWrites==4 && now-highAt<startup.size()) return startup[now-highAt];
      if(o==0x1004 && peerDelay && clears==2 && !pulseSeen && now-firstSubmit>=peerDelay) {
        pulseSeen=now;return 0;
      }
      if(o==0x1004 && pulseAt && posted==4 && !pulseSeen && now>=pulseAt) {
        assert(heads==1&&!chip[Report]);pulseSeen=now;frame(2);remaining=1;return 0;
      }
      if(irqFell&&!quietLine&&(!posted||chip[Report])&&o==0x1004&&pinWrites==4&&now-highAt>=10&&(!pulseOnly||now-highAt<18))return 0;
      return gpioPins[(o>>11)+(o%8)/4];
    }
    if(pa==GCC){
      switch(o){
        case 0x27004:return 0;
        case 0x27008:return 0x80000002;
        case 0x33000:case 0x3300c:return inject==BadClock?0x80004220:0x4220;
        case 0x274e8:return 0x100000;
        case 0x274f8:return 0x21;
        case 0x27500:return 1;
        case 0x62008:return votes;
        case 0x274dc:
          if((inject==LostClock&&evWrites)||(cutAt&&seReads+seWrites==cutAt)||
             (cutAtG&&gReads+gWrites==cutAtG))return damage(0x80004220);
          return branch;
        default:assert(false);
      }
    }
    assert(votes==0x4002c3c0&&branch==0x4220);
    if(pa==GPI){
      ++gReads;if(onGpi)onGpi(o);unsigned a=o%0x4000;
      switch(a){
        case 0:case 0x80:case 0x1000:case 0x3080:case 0x3088:case 0x3090:
        case 0x3094:case 0x3100:case 0x3118:case 0x3200:break;
        case 0x309c:assert(o==a);break;
        default:
          assert(o==a&&pinned);
          assert((a>=4&&a<=16)||(a>=92&&a<=108)||(a>=132&&a<=144)||(a>=220&&a<=236)||
            (a>=0x1004&&a<=0x1010)||a==0x1020||(a>=0x1028&&a<=0x1034)||
            a==0x3098||a==0x30b0||a==0x30b8);
      }
      if(inject==LiveProducer&&o==0x1010&&posted&&!model[0])G(o)+=16;
      if(inject==TempMask&&posted&&o==0x3098&&!glitch){glitch=true;G(o)=3;return 1;}
      if(inject==TimeLimit&&posted&&o==0x1010)now+=60;
      if(inject==ChangedPeer&&o==0x14000&&gReads>60)return damage(1<<20);
      if((inject==InvalidEE||inject==InvalidId||inject==BadFields)&&evWrites&&a==0x1000)
        return damage(G(o));
      if(inject==StuckStatus&&cmds&&o==0x3100)return damage(1);
      if(inject==InaccessibleScratch&&arms==2&&o==0xe0)return damage(~0u);
      if(inject==BadLog&&o==0x3200&&G(o)==0xbad)return damage(G(o));
      if(inject==AfterHighPort&&o==0x1020&&highWrites[2]==1&&!glitch){
        assert(!G(0x2104)&&highPort[2]==0&&S(0x9bc)==0x800005b6);
        glitch=true;return 1;
      }
      if(inject==StopTransition&&(o==0||o==128)&&((G(o)>>20)&15)==4&&!G(0x3090)){
        G(0x3090)=o?2:1;
        G(o)-=0x100000;
        return G(o)+0x100000;
      }
      return G(o);
    }
    assert(pa==SE&&o<=0xe40&&!(o%4));++seReads;
    if(inject==LateMode&&o==0x64&&seWrites)return damage(1);
    if(inject==BusySE&&o==0x40)return damage(1);
    if(regLoss==o&&regLoss)return damage(~0u);
    if(o==0x780){
      assert(!rx.empty()&&!R(0x64)&&!R(0x258)&&!R(0xe18));
      unsigned w=0;
      for(unsigned j=0;j<4&&!rx.empty();++j){
        w|=unsigned(rx.front())<<(8*j);rx.erase(rx.begin());
      }
      return w;
    }
    if(o==0x804&&!rx.empty())
      return 0x80000000u|((inject==LastWord?7u:unsigned(rx.size()%4))<<28)|((rx.size()+3)/4);
    if(inject==ControllerFail&&o==0x610&&txns)return damage(3);
    return R(o);
  }
  void w(unsigned o,unsigned v){
    precheck(pa,o,true,v);
    access();assert(p);
    if(pa==SMMU||pa==GPI||pa==SE) {
      if(++writeNo==failWrite){if(pa==SMMU){if(o==qRoute()||o==qMatch())++qWrites;else ++swrites;}return;}
      // Sweep changed settings and commands with acknowledgements.
      // Neither half of a doorbell supports readback.
      if(recordWrites) {
        bool track = pa==SMMU || (pa==SE && R(o)!=v);
        if(pa==GPI&&(o<0x2000||o>0x2104)){
          if(o==0x3010||o==0x3008||o==0x30a0||o==0x30a4) track=true;
          else if(o==0x30c0)track=false;
          else if(o==0||o==0x80||o==0x1000)track=(G(o)&0xff01000f)!=v;
          else track=G(o)!=v;
        }
        if(track)writesToVerify.push_back(writeNo);
      }
    }
    if(pa==SMMU)return sStore(o,v);
    if(pa==GCC){
      ++gccWrites;assert(o==0x62008&&v==(votes^0x4000));
      if(inject==NoVote)return;
      votes=v;
      branch=(v&0x4000)&&inject!=DropVote?0x4220:0x80004220;return;
    }
    if(pa==PADS){
      assert(!arms&&!bells&&pinWrites==3&&gpioPins[0]==0x2c3&&!gpioPins[1]);
      assert((pong_touch_state()==206||pong_touch_state()==207||hardwareStep()==208)&&o<=0x3000&&!(o%4096)&&v==0x84);
      assert(!(padCfg[o/4096]&~0x1c3u)&&o<prevPad);
      prevPad=o;
      if(++padWrites!=ignorePad)padCfg[o/4096]=v;
      return;
    }
    if(pa==GPIO)return pinStore(o,v);
    if(pa==RSC)return powerStore(o,v);
    assert(votes==0x4002c3c0&&branch==0x4220);
    if(pa==GPI)return gStore(o,v);
    assert(pa==SE);seStore(o,v);
  }
};
static Map gcc,smmu;
}
#include "test-io.h"
#include "PongTouch.h"
using namespace PongTouch;
static unsigned hardwareStep(){return rawState();}
static bool traceDisabled(){return polling;}
static bool has(const char *s){return logs.find(s)!=std::string::npos;}
static void boot(Spi4::Mode mode=Spi4::GpiOnly){
  assert(!rawState()&&!deadline&&!inputReady);
  onGpi=nullptr; lastResult=0;
  assert(!pong_touch_state());
  resetting=bsdShutdown=automatic=wantContinuous=false;
  onSleep=nullptr;minuteTimes.clear();timeLimit=1000000;
  native_legacy_stage=0;pong_display_copies=0;pong_display_transfers=0;pong_metal_pid=0;
  polling=false;Spi4::Gpi::surveyed=0;stage=Fresh;halted=unwindable=rejected=false;Spi4::initial=Spi4::Unknown;
  Spi4::changedGsi=0;
  Spi4::Gpi::dataPosted=Spi4::Gpi::pending=Spi4::Gpi::draining=false;
  Spi4::Gpi::allocated=Spi4::Gpi::running=Spi4::Gpi::stoppedMask=0;
  Spi4::Gpi::Stream::rings={0x5b6,0,0,0,false,false,false,false,false,false};
  Spi4::Gpi::Stream::payload={0x5a3,0,0,0,false,false,false,false,false,false};
  Spi4::recoveringSE=false;
  PongUsb::TouchRecord::state=0;PongUsb::TouchRecord::inFlight=false;cdc.clear();
  qb=2;qslot=110;qStores=qSyncs=qInv=qWrites=0;live0851=false;
  Spi4::raised=Spi4::admitted=Spi4::Gpi::exclusive=false;
  dropLast=false;startup.clear();live0934=false;powerBoot();TouchPower::db={};TouchPower::rsc={};TouchPower::pins={};TouchPower::pads={};
  Spi4::se={};gpioPins[0]=1;gpioPins[1]=gpioPins[2]=0;gpioPins[3]=1;
  Spi4::Gpi::ap={};PongUsb::gcc={GCC,true};
  PongUsb::smmu={SMMU,true};
  PongUsb::smmuSlot=0;PongUsb::smmuBank=73;PongUsb::smmuPages=128;
  Spi4::gsiOwned=Spi4::Gpi::dma=false;
  Spi4::Gpi::owner=nullptr;Spi4::Gpi::mem=nullptr;
  pinned=false;physical=0x9dc33c000;
  chosen=1;pair=111;trapped=denyStore=bankStores=syncs=invalidations=wideReads=0;
  admissions=announcements=pausedStores=held=tlbBusy=0;waitCancel=false;

  startedScratch[0]=0x16000000;
  startedScratch[1]=0x17000000;
  memset(model,0,sizeof model);
  memset(highPort,0,sizeof highPort);
  memset(highWrites,0,sizeof highWrites);
  glitch=false;softIndex=softAt=softAddr=softPa=0;
  memset(mapRegs,0,sizeof mapRegs);memset(device,0xcc,sizeof device);
  memset(cpu,0x77,sizeof cpu);memset(commands,0,sizeof commands);
  sreads=swrites=bells=posted=arms=freed=banks=failWrite=writeNo=smCut=0;
  S(0)=0x200406;S(0x20)=0x4c017e71;S(0x24)=0x6000004b;S(0x28)=0x5111;
  S(0x800)=0x80000000;S(0xc00)=73;S(0x9c0)=0x800000e0;S(0xdc0)=74;
  S(0xdbc)=0x20000;S(0x1124)=S(0x1128)=0x10000;S(0x1924)=S(0x1928)=1;
  order.clear();stamp.clear();transcript.clear();flushed=false;fences=checked=0;
  inject=Good;logs.clear();tx.clear();rx.clear();
  now=delayed=jobs=accesses=afterFailure=cutAt=cutAtG=regLoss=0;
  defer=failLaunch=cancelPoll=cancelPulse=sealed=interlock=false;
  votes=0x400283c0;branch=0x80004220;
  memset(reg,0,sizeof reg);memset(hw,0,sizeof hw);memset(chip,0,sizeof chip);
  gReads=gWrites=cmds=evWrites=seReads=seWrites=pinWrites=gccWrites=txns=lowAt=highAt=0;
  R(0x68)=0x102;R(0x48)=0x11;R(0x64)=mode==Spi4::GpiOnly;
  R(0x258)=mode!=Spi4::Fifo;R(0xe18)=mode==Spi4::Fifo?0:15;
  R(0xe24)=0x20102864;R(0xe28)=0x20104800;R(0x24)=0x7f;
  R(0x260)=R(0x284)=0x7f807;R(0x28)=0x7f;R(0xe30)=15;R(0xe20)=1;
  unsigned errors[]={0x48a3f629,0x66200503,0x49bdfb3c,0x198c5305,0x5fea6ace,0xa1c69365};
  for(unsigned i=0;i<6;++i){G(i*0x4000+0x3088)=0x7f;G(i*0x4000+0x3200)=errors[i];}
  uint8_t *v=chip+0x10014,*p=chip+0x10070;
  const uint8_t berlin[]={66,69,82,76,73,78,2,0,4,0,57,57,49,54,82,0,0,0,35,0,1,17,0,255,0,0,33,4};
  memcpy(v,berlin,28);
  peerDelay=0;Report=0x10300;put16(p,190);p[32]=1;put16(p+39+44,Report);put16(p+39+46,Report>>16);
  put16(p+39+48,8);put16(p+39+50,8);seal(p,190);frame(10);
}
static void issue(unsigned step){
  if(step==201&&pair==111&&!S(0x9b8))S(0xdb8)=0x20000;
  ++requests;
  if(int rc=pong_touch_request(step)){fprintf(stderr,"failed request %u rc=%d\n%s",step,rc,logs.c_str());abort();}
  assert(!pong_touch_state()&&!afterFailure);
}
static void reject(unsigned step,int rc=EINVAL){
  unsigned before=accesses;
  if(int got=pong_touch_request(step);got!=rc){fprintf(stderr,"reject %u expected %d got %d\n",step,rc,got);abort();}
  assert(accesses==before);
}
static void stopped(){
  if(!halted)fprintf(stderr,"Did not stop f=%u cut=%u/%u/%u\n%s",inject,cutAtG,cutAt,smCut,logs.c_str());
  assert(halted&&interlock&&!afterFailure&&has("blocked=1"));
  for(unsigned s:{1,8,33,37,39,45,47,65,69,193,194,197,198,199,200,201,202,203,204,205,206,207,208})reject(s,EIO);
}
static void eligible(Spi4::Mode m=Spi4::GpiOnly){
  boot(m);issue(1);assert(!gReads&&!gWrites&&!seWrites&&!pinWrites);issue(65);
  assert(!halted&&stage==Idle&&gReads&&!gWrites&&!seWrites&&!pinWrites&&votes==0x400283c0);
}
#include "test-cases.h"
#include "test-recovery.h"
#include "test-power-cases.h"
#include "test-hid.h"
#include "test-continuous.h"
#include "test-position.h"
#include "fix.h"
int main(int argc,char **argv){
  // One part of the suite, or all of it.
  const std::string part=argc>1?argv[1]:"all";
  const auto wanted=[&](const char *name){return part=="all"||part==name;};
  if(wanted("input")){fixTests();continuousTests();positionTests();hidTests();powerTests();recoveryTests();}
  if(wanted("contexts"))contextTests();
  if(wanted("dma")||wanted("cuts")||part.rfind("soft",0)==0)dmaTests(part);
  if(!wanted("steps")){puts("ALL PASS");return 0;}
  boot();
  for(unsigned i=1;i<512;++i)if(i!=1)reject(i);
  reject(~0u);failLaunch=true;reject(1,EAGAIN);failLaunch=false;
  defer=true;assert(!pong_touch_request(1));reject(1,EBUSY);assert(!pong_touch_request(0));
  assert(pong_touch_state()==16);worker(nullptr,0);assert(!accesses&&!pong_touch_state());
  for(auto f:{BadClock,NoVote,DropVote,BusySE}){
    boot();inject=f;issue(1);stopped();assert(!gReads&&!seWrites&&!pinWrites);
    if(f!=BusySE)assert(!seReads);
  }
  for(unsigned off:{0x68,0x2bc,0x7c,0x40,0x604,0x634,0x610,0x640,0xe1c,0x800,
                    0x804,0xc40,0xd40,0xe40,0xe24,0xe28,0x24,0x28,0xe30,0xe20}){
    boot();regLoss=off;issue(1);stopped();assert(!seWrites&&!gReads);
  }
  boot();PongUsb::gcc.p=false;issue(1);stopped();assert(!seReads);

  boot();votes|=0x4000;branch=0x4220;issue(1);assert(!gccWrites&&!halted);
  puts("PASS exact request whitelist, cancel, no GPIO writes before 206, 207 or 208, votes and SE interlocks");
  for(unsigned i=0;i<6;++i)for(unsigned off:{0,0x80,0x1000,0x3080,0x3090,0x3094,0x3100,0x3118}){
    boot();issue(1);G(0x4000*i+off)=1;issue(65);stopped();assert(!gWrites);
  }
  for(auto f:{ChangedPeer,MissingMap}){
    boot();issue(1);inject=f;issue(65);stopped();assert(!gWrites);
  }
  eligible();for(unsigned s:{33,37,39,45,47,69,71,77,79})reject(s);
  issue(193);assert(!halted&&stage==Finished&&has("EV0 proof OK")&&cmds==3);
  assert(has("word=10110012")&&has("word=100010")&&!seWrites&&!pinWrites);
  assert(G(0x3088)==0x7f&&!G(0x309c)&&votes==0x400283c0);
  unsigned gcount=gReads+gWrites;
  reject(193);reject(1);reject(65);
  printf("SIMULATED measured handoff 1,65,193\n%s",logs.c_str());
  for(auto f:{CancelAlloc,ClearState,ResetDefault,OldDefault}){
    eligible();inject=f;issue(193);assert(!halted&&cmds==3&&has("EV0 proof OK"));
  }
  for(auto f:{InvalidEE,InvalidId,BadFields,MissingEE,BlockMask,BadLog,NoLatch,
              StuckStatus,BadAck,NoRelease,LostClock,BadDefault,IgnoreEv}){
    eligible();inject=f;issue(193);stopped();
    if(f==InvalidEE||f==InvalidId||f==BadFields||f==LostClock)assert(cmds==1&&evWrites==1);
    if(f==MissingEE||f==BadAck)assert(cmds==1&&!evWrites);
    if(f==NoLatch||f==NoRelease)assert(delayed==20000);
    if(f==InvalidEE)printf("SIMULATED wrong owner, no rollback\n%s",logs.c_str());
  }
  eligible();G(0x3200)^=1;issue(193);stopped();assert(!gWrites);
  eligible();R(0x64)=0;issue(193);stopped();assert(!gWrites&&!seWrites);
  for(unsigned i=1;i<=gcount;++i){
    boot();cutAtG=i;issue(1);issue(65);if(!halted)issue(193);
    stopped();assert(gReads+gWrites==i);
  }
  printf("PASS busy peers, owner, latches, timeout, readback and %u GPI clock-loss boundaries\n",gcount);
  for(auto mode:{Spi4::Fifo,Spi4::Routable}){
    boot(mode);issue(1);stopped();assert(!gWrites&&!pinWrites&&!seWrites&&!swrites);
  }
  printf("PASS failures, cancellation and stale masks. %u accepted requests, no MMIO after terminal fault\n",requests);
}
