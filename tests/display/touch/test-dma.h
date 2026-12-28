// Host-only DMA engine, SMMU and register model. Independent addresses.
using IOByteCount = uint64_t;
using IOOptionBits = uint32_t;
constexpr int kIODirectionInOut=1,kIOMemoryPhysicallyContiguous=2,kIOMemoryMapperNone=4,kernel_task=0;
constexpr unsigned SMMU=0x15000000;
static unsigned mapRegs[0x100000/4],sreads,swrites,bells,posted,arms,freed,banks,commands[3];
static unsigned failWrite,writeNo,smCut;
static unsigned model[3],highPort[3],highWrites[3];
// Upper bytes applied at START from the decoded touch10 capture.
static unsigned startedScratch[2];
static bool glitch;
static std::vector<unsigned> writesToVerify;
static bool recordWrites;
static unsigned &S(unsigned o){assert(!(o%4)&&o<sizeof mapRegs);return mapRegs[o/4];}
static bool pinned;
alignas(16384) static uint8_t cpu[49152],device[49152];
static uint64_t physical;
constexpr uint64_t bus=0x100000;
#include "test-smmu.h"
static void simulateCache(uint8_t *m,unsigned start,unsigned length,bool invalidate) {
  assert(pinned&&m==cpu&&start+length<=sizeof cpu&&(!interlock||invalidate));
  unsigned lo=start&~63u,hi=(start+length+63)&~63u;
  if(invalidate)memcpy(cpu+lo,device+lo,hi-lo);
  else memcpy(device+lo,cpu+lo,hi-lo);
}
struct IOBufferMemoryDescriptor {
  static IOBufferMemoryDescriptor *inTaskWithOptions(int k,unsigned opts,unsigned len,unsigned align){
    assert(!k&&opts==7&&len==49152&&align==16384&&!pinned);
    static IOBufferMemoryDescriptor descriptor;
    if(inject==NoMemory)return nullptr;
    pinned=true;return &descriptor;
  }
  uint64_t getPhysicalSegment(int off,IOByteCount *n,unsigned opts){
    assert(!off&&opts==4);*n=inject==ShortPage?4096:49152;return physical;
  }
  uint8_t *getBytesNoCopy(){return cpu;}
  void release(){
    assert(pinned&&!interlock&&!S(ms())&&S(rt())==0x20000&&(!bankStores||(!S(cbBase())&&!quad(cbBase()+32)&&!quad(cbBase()+40)&&syncs&&syncs==invalidations)));
    if(qStores)assert(!S(qMatch())&&S(qRoute())==0x20000&&!S(qBase())&&!quad(qBase()+32)&&!quad(qBase()+40)&&qSyncs==qInv&&qSyncs);
    assert(!model[0]&&!model[1]&&!model[2]&&G(0x3088)==0x7f);
    pinned=false;++freed;
  }
};
// Only words 2 and 3 are intact in the saved tail. Keep the first
// two synthetic, including an invalid pointer high word.
static unsigned errorEvent[4]={0x101010,0x800,0x10000000,0x00220004};
static void recordEvent(unsigned i,bool rxEv){
  unsigned ptr=unsigned(bus)+(rxEv?5120:4128);
  unsigned e[]={ptr,unsigned(bus>>32),0x02000024,rxEv?0x1220000u:0x220000u};
  if(inject==WrongTre)e[0]-=16;
  if(inject==WrongHigh)e[1]=9;
  if(inject==BadCode)e[2]=0x10000024;
  if(inject==ShortEvent)e[2]--;
  if(inject==ErrorStatus)e[3]++;
  if(inject==WrongType)e[3]=0x310000;
  if(inject==WrongChannel)e[3]=0xff220000;
  if(inject>=Live0851&&inject!=SeLoop)memcpy(e,errorEvent,sizeof e);
  memcpy(device+16*i,e,sizeof e);
}
static bool irqFell;
#include "test-irq-peer.h"
static void readyPower();
static void engine(){
  readyPower();
  if(irqFell||posted)return irqPeer();
  assert(pinned&&bells==3&&posted==0&&swrites==2&&arms==2);
  checkTables();checkQup();
  if(!admissions)assert(logs.find("auto check=215 next=208")!=std::string::npos);
  else assert(admissions==1&&announcements==1);
  ++posted;
  assert(R(0xe18)==15&&R(0x258)==1&&!R(0xe1c)&&!R(0x25c)&&R(0x810)==13&&R(0x814)==14);
  assert(R(0x614)==0x33c0007e&&R(0x644)==0x03003e3e);
  const unsigned lo=unsigned(bus),hi=unsigned(bus>>32);
  unsigned desc[]={0x3000004,0,5,0x220001,3,0,0,0x200801,lo+8192,hi,36,0x100200};
  unsigned in[]={lo+12288,hi,36,0x100000};
  assert(!memcmp(device+4096,desc,sizeof desc)&&!memcmp(device+5120,in,sizeof in));
  uint8_t pkt[36]={0xf1,0,1,0,0x14,255,255,255};
  assert(!memcmp(pkt,device+8192,36));
  for(unsigned j=0;j<36;++j)assert(device[12288+j]==(0x96^j));
  if(inject==CancelPosted)assert(!pong_touch_request(0));
  if(inject==NoEvent)return;
  if(inject==EngineFailure)R(0x610)=4;
  if(inject==DmaError)R(0xd40)=4;
  if(inject==GpiError)G(0x3200)=8;
  if(inject==GpiGlobal)G(0x3100)=1;
  if(inject==SleepPeer)G(0x8000)=1;
  if(inject==WrongState)G(0x80)=0x10f00112;
  if(inject!=StaleRx) {
    memset(device+12288,0,36);
    if(inject!=BlankWire)memcpy(device+12296,chip+0x10014,28);
    if(inject==BadChecksum)device[12296]^=1;
  }
  if(inject==Overrun)device[12288+36]=0;
  if(inject==Underrun)device[12287]=0;
  recordEvent(0,inject==TwoEvents||inject==RxOnly);
  bool two=inject==TwoEvents||inject==Duplicate||inject==TwoBadEvents;
  if(two)recordEvent(1,false);
  G(0x1010)=lo+(two?32:16);
  if(live0934){
    memcpy(device,captured,32);
    unsigned i=8;
    for(unsigned o:{0x3080,0x3090,0x3094,0x30b0,0x3100,0x3118,0x3200,0x10,0x90,0x1010})G(o)=captured[i++];
    for(unsigned o:{0x40,0x610,0x640,0xc40,0xd40,0xe40})R(o)=captured[i++];
    assert(i==24);
  }
  if(live0934)return;
  if(inject==BadProducer)G(0x1010)+=4;
  G(0x10)=lo+(inject==BadTxRp?4160:4144);
  G(0x90)=lo+(inject==StaleRxRp?5120:5136);
  G(0x30b0)=inject!=NoIeob;
  if(inject==ChNotice||inject==BothNotice||inject==NoTxEvent||inject==TxErr) {
    G(0x3090)=inject==BothNotice?3:1;G(0x3080)=9;
    if(inject==TxErr)G(0)=0x10f0001a;
    if(inject==NoTxEvent)G(0x1010)=lo;
  }
  if(inject==TypeOnly)G(0x3080)=8;
  if(inject==BadMask||inject==TempMask)G(0x3098)=1;
  if(inject==EarlyIrq||inject==TimeLimit)G(0x1010)=lo;
  if(inject==PendingDone||inject==StuckSe){
    R(0x610)=R(0x640)=1;R(0xc40)=3;R(0xd40)=2;
  }
  if(inject==PendingBusy)R(0xe40)=3;
  if(inject==DelayedRx)G(0x90)=lo+5120;
  if(inject>=Live0851){
    for(unsigned j=0;j<36;++j)device[12288+j]=0x96^j;
    G(0x10)=0x101020;G(0x90)=0x101400;
    if(inject==ChInError||inject==BothInError||inject==NoErrReset){
      G(0)=0x10f0001a;G(0x3090)=1;G(0x3080)=9;
      if(inject==BothInError){G(128)=0x10f00112;G(0x3090)=3;}
    }
    if(inject==BadPair)G(0)^=0x10;
    if(inject==SeCancel||inject==SeAbort||inject==SeStuck){R(0x40)=1;R(0xe40)=3;R(0xc40)=4;}
    if(inject==SEStuckDma)R(0xe40)=3;
    if(inject==SEUnknown)R(0x610)=0x10000;
    if(inject==SeEdge)R(0x610)=0xc00040;
    if(inject==SeControlBusy){R(0x40)=1;R(0x604)=1;}
    if(inject==GeneralBus){G(0x3118)=2;G(0x3100)=1;G(0x3200)=0x4001;G(0x3080)=0x4c;}
    if(inject==ForeignSource)G(0x3090)=4;
  }
}
static std::vector<unsigned> order;
static void gCommand(unsigned o,unsigned v) {
  unsigned ch=o==0x3010?2:v&255;
  unsigned op=v>>24;
  const char* name=ch==0?"TX0":ch==1?"RX1":"EV0";
  const char* action=op==0?"ALLOC":op==1?"START":op==2?"STOP":op==9?"RESET":"DEALLOC";
  char line[128];snprintf(line,sizeof line,"issue %s %s off=%x value=%08x",name,action,o,v);
  assert(logs.rfind(line)!=std::string::npos);
  assert(ch<=2&&v==((op<<24)|(ch==2?0:ch)));
  unsigned off=ch==2?0x1000:ch*128,src=ch==2?0x3094:0x3090;
  unsigned id=ch==1?0x110:0x10,bit=ch==1?2:1;
  assert(G(0x309c)==1&&!G(src)&&(!G(0x3200)||(inject==GpiError&&op>=2)));
  if(ch!=2)assert(G(0x3098)==3&&bells>=1&&bells<=1+4*(posted+1));
  order.push_back(ch*100+op);
  ++cmds;
  ++commands[ch];
  if(op==0){
    assert(!G(off)&&!model[ch]);
    if(inject==NoLatch||(inject==NoRxLatch&&ch==1))return;
    model[ch]=1;
    G(off)=0x10100000|id;
    if(inject==MissingEE)G(off)^=0x10;
    if(inject==WrongRxID&&ch==1)G(off)^=0x100;
    if(inject==OldDefault)G(off)&=0x00ffffff;
    if(inject==BadDefault)G(off)|=1;
    if(inject==CancelAlloc)assert(!pong_touch_request(0));
  }else if(op==1){
    assert(ch!=2&&model[ch]==1&&G(off)==(ch?0x10100112:0x1010001a));
    model[ch]=2;
    assert(G(off+4)==1024&&G(off+96)==(ch?0x14:0x10014)&&G(off+92)==1);
    G(off+96)^=startedScratch[ch];
    if(inject==BadQos)G(off+92)|=0x16000000;
    G(off)+=0x100000;
    if(inject==HalfStart&&!ch)G(off)^=8;
    G(off+16)=G(off+8);++arms;
    if(inject==CancelStart&&ch==1)assert(!pong_touch_request(0));
  }else if(op==2){
    assert(ch!=2&&model[ch]==2);
    if(posted)assert(!G(0x3090)&&!G(0x3094)&&!G(0x30b0));
    if(inject==StopFail||inject==NoStopBad||(inject==StopFailTx&&ch==0))return;
    model[ch]=3;--arms;
    G(off)+=0x100000;
    if(inject==Coalesced){G(0x30b0)=1;G(0x3080)=9;}
    if(inject==BadStopEcho&&!ch)G(off)^=8;
    if(inject==StopTransition)G(off)+=0x100000;
  }else if(op==9){
    if((ch==2&&inject==NoEVReset)||(!ch&&inject==NoErrReset))return;
    if(model[ch]==2){
      assert(ch<2&&((G(off)>>20)&15)==15);
      --arms;
    }else assert((ch==1||!arms||((G(128)>>20)&15)==15)&&(model[ch]==1||model[ch]==3));
    model[ch]=4;
    G(off)=(G(off)&0xff0fffff)|0x100000;
    if(inject==ResetDefault)G(off)=0x10100000|id;
  }else{
    assert(op==10&&(model[ch]==4||(ch==2&&model[ch]==1&&pinned))&&((G(off)&0xf01ff0)==(0x100000|id)));
    if(ch==2)assert(!model[0]&&!model[1]&&!arms);
    if((inject==LateIrq&&ch==1)||(inject==LateEvIrq&&ch==2)){G(0x30b0)=1;G(0x3080)=8;}
    if(inject==StaleEvent&&ch==1){recordEvent(1,true);G(0x1010)+=16;G(0x30b0)=1;}
    if(inject==LateDone&&ch==2)R(0xd40)=3;
    if(inject==NoRelease)return;
    model[ch]=0;
    if(inject==ClearState||inject==Good)G(off)=0;
  }
  G(src)=bit;
  if(inject==StuckStatus)G(0x3100)=1;
}
static void gStore(unsigned o,unsigned v){
  ++gWrites;assert(o<0x4000);
  if(o>=0x2000&&o<=0x2104)assert((pong_touch_state()==206||pong_touch_state()==207||hardwareStep()==208)||pong_touch_state()==16);
  if(o==0x3088){
    if(inject==BlockMask&&!v)return;
    if(v)assert(v==0x7f&&cmds>=2&&!G(0x3090)&&!G(0x3094)&&!G(0x30b0)&&!G(0x3080)&&!arms&&!model[2]);
    G(o)=v;return;
  }
  assert(!G(0x3088));
  switch(o){
    case 0x3098:assert(v<=3);G(o)=v;return;
    case 0x30b8:case 0x309c:assert(v<=1);G(o)=v;return;
    case 0x3110:assert(posted&&v==1&&G(0x3100)==1);G(0x3100)=0;G(0x3080)&=~4u;return;
    case 0x3128:assert(posted&&v==2&&G(0x3118)==2);G(0x3118)=0;G(0x3080)&=~64u;return;
    case 0x3200:assert((!cmds||posted)&&!v);G(o)=inject==BadLog?0xbad:0;return;
    case 0x3010:case 0x3008:return gCommand(o,v);
    case 0x30a4:assert(v==1&&G(0x3094)==1);if(inject!=BadAck)G(0x3094)=0;return;
    case 0x30a0:
      assert(G(0x3090)==v);
      if(inject==LostAck&&v==2&&model[1]==3)return;
      G(0x3090)=0;G(0x3080)&=~1u;
      return;
    case 0x30c0:
      assert(v==1&&posted);
      if(inject!=StuckIeob){G(0x30b0)=0;G(0x3080)&=~8u;}
      if(inject==EarlyIrq)G(0x1010)=unsigned(bus)+16;
      return;
    case 0x1000:
      assert(v==(evWrites?0u:0x10010002u));
      ++evWrites;G(o)=v|0x100010;
      if(inject==InvalidEE)G(o)^=0x30;
      if(inject==InvalidId)G(o)|=0x100;
      if(inject==BadFields)G(o)^=0x10000;
      if(inject==IgnoreEv)G(o)=0x10100010;
      return;
    case 0:case 128:
      assert(v==0||v==(o?0x10000002:0x1000000a));
      G(o)=v|(o?0x100110:0x100010);
      if(inject==BadTxFields&&!o&&v)G(o)^=8;
      if(inject==BadEr&&o&&v)G(o)|=0x4000;
      return;
    case 0x2100:case 0x2000:case 0x2008:{
      unsigned ch=o==0x2100?2:o==0x2000?0:1;
      assert(qWrites==2&&S(qMatch())==0x800005a3&&S(qRoute())==qb&&pinned&&S(ms())==0x800005b6&&S(rt())==chosen&&highPort[ch]==(bus>>32));
      assert(highWrites[ch]==1&&!G(o+4));
      ++bells;
      if((irqFell && bells>=2) || (posted && bells>(inject==LateSecond?5u:4u))){
        unsigned stride=splitEot?4:3;
        unsigned calls=bells-(inject==LateSecond?1u:0u);
        if(o==0x2008)assert(v==bus+5120+16*(posted+1)%1024&&calls==2+stride*posted);
        else if(o==0x2000){assert(v==bus+4096+48*(posted+1)%1024);engine();}
        else if(splitEot&&calls==stride*posted){
          assert(o==0x2100&&v==bus+(32*posted-32)%4096);
          G(0x1010)=bus+(32*posted)%4096;G(0x30b0)=1;G(0x3080)=8;
        }else assert(o==0x2100&&calls==1+stride*posted&&v==bus+(32*posted-16)%4096);
      }else if(bells==1){
        assert(o==0x2100&&v==unsigned(bus)+4080&&G(0x1004)==4096&&G(0x1008)==unsigned(bus));
        G(0x1010)=unsigned(bus);
      }else if(bells==2){
        assert(o==0x2008&&v==unsigned(bus)+5136&&arms==2);
        if(inject==RxStartFailure)G(0x3118)=1;
        if(inject==BeforeTx)G(0x1000)^=2;
      }else if(bells==3){assert(o==0x2000&&v==unsigned(bus)+4144);engine();}
      else {
        assert(o==0x2100&&posted==1);
        assert(v==unsigned(bus)+(inject==TwoEvents||live0934||bells==5?16:0));
        if(inject==LateSecond&&bells==4){recordEvent(1,true);G(0x1010)+=16;G(0x30b0)=1;}
        if(inject==DelayedRx)G(0x90)=unsigned(bus)+5136;
      }
      return;
    }
    case 0x2004:case 0x200c:case 0x2104:{
      unsigned ch=o==0x2104?2:o==0x2004?0:1;
      assert(model[ch]==1||model[ch]==4);
      assert(v==(model[ch]==1?bus>>32:0));
      assert(G(ch==2?0x100c:ch*128+12)==v||model[ch]==4);
      highPort[ch]=v;++highWrites[ch];return;
    }
    default:
      assert(swrites==2&&pinned);
      unsigned a=o>=0x1000?o-0x1000:o%128;
      assert(a==4||a==8||a==12||(o>=0x1000?(a==32||(a>=40&&a<=52)):(a>=92&&a<=108)));
      G(o)=v;
      if(inject==Sibling&&o==0x1004&&v)G(0x1000)=0x10100010;
      if(inject==LatePeer&&o==0x1004)G(0x4000)=1;
      if(inject==BadBase&&o==8&&v)G(o)^=64;
      if(inject==BadEvHigh&&o==0x100c)G(o)=1;
      if(inject==BadRxSetup&&o==0xe0&&v)G(o)=0;
      if(inject==EarlyScratch&&o==0x60&&v)G(o)|=0x16000000;
      if(inject==StickyScratch&&o==0xe0&&!v)G(o)|=0x16000000;
  }
}
