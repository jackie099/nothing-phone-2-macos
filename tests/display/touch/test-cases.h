static void planned(){
  eligible();
  assert(!sreads&&!swrites);
  reject(197);reject(198);reject(199);reject(200);issue(194);reject(197);reject(198);reject(199);
  assert(!halted&&stage==Planned&&!pinWrites&&sreads&&!swrites&&!gWrites&&!seWrites);
  reject(193);reject(194);reject(69);reject(77);reject(79);reject(45);
}
static void completionTests(){
  std::vector<unsigned> freePath={200,0,100,1,101,102,109,110,2,9,10,210};
  std::vector<unsigned> stopPath={200,0,100,1,101,2,102,9,109,110,10,209,210};
  for(auto f:{Good,ChNotice,BothNotice,EarlyIrq,NoIeob,PendingDone,TypeOnly,
              LateSecond,LateIrq,Coalesced,LateEvIrq,LateDone,DelayedRx}){
    planned();inject=f;trackTrace=true;issue(201);trackTrace=false;
    if(halted||rejected)fprintf(stderr,"phase %u\n%s",f,logs.c_str());
    assert(!halted&&!rejected&&!pinned&&swrites==4&&posted==(f==LateSecond?13u:1u)&&pinWrites==4);
    assert(has("Berlin ROM=BERLIN")&&has("GPI DMA probe OK")&&order==freePath);
    assert(!G(0x3090)&&!G(0x3094)&&!G(0x30b0)&&!G(0x3080)&&G(0x3088)==127);
    assert(!(R(0x610)&~0x8000080u)&&!(R(0x640)&~0x8000000u)&&!R(0xc40)&&!R(0xd40));
    assert(checked>10000&&fences>checked);
    size_t at=0;
    for(auto part:{"!G2008=00101410","!rx+ ","!G2000=00101030","!tx+ ","TRE posted","!g1010 ","event 0 ch=0 type=22","Berlin version bytes=28 raw=",
                   "release begin","!G3008=02000001","!G3008=09000001","!G3008=0a000001",
                   "!G3008=02000000","!G3008=09000000","!G3008=0a000000","!G3010=0a000000",
                   "!G3088=0000007f","quiescent stopped=3","!M9bc=00000000","!Mdbc=00020000",
                   "SID 5b6 withdrawn","!C62008=400283c0","worker finished cancel=0 blocked=0"}){
      at=transcript.find(part,at);
      if(at==std::string::npos)fprintf(stderr,"phase %u missing %s\n",f,part);
      assert(at!=std::string::npos);++at;
    }
    if(f==Coalesced||f==LateIrq||f==LateEvIrq)assert(has("late IEOB 3080=8 30b0=1"));
    if(f==ChNotice) {
      assert(has("3090=1 3094=0 3098=3 30b0=1"));
      size_t post=transcript.find("TRE posted");
      assert(transcript.find("unverified RX[8..35]",post)<transcript.find("!G30c0=",post));
      assert(transcript.find("!G30a0=00000001",post)<transcript.find("release begin",post));
    }
    if(f==LateSecond)assert(bells==41&&has("EV=2 seen=3"));
    if(f==Good)printf("PASS %u steps 194/201/202/204-206 accesses with fresh RAM markers, %u flushes, %zu trace bytes including notes\n",checked,fences,transcript.size());
  }
  puts("PASS RX then TX STOP RESET DEALLOC, EV DEALLOC, mask and SE restore, SID last then clock drop");
  puts("PASS channel and IEOB sources, early/absent IEOB, late RX event, lagging RX cursor, IEOB during STOP and EV DEALLOC, SE W1C");
  for(auto f:{TempMask,NoTxEvent,StaleEvent,TimeLimit}){
    planned();inject=f;issue(201);
    assert(!halted&&rejected&&!pinned&&swrites==4&&posted==1&&pinWrites==4&&!has("Berlin ROM="));
    if(f==StaleEvent){auto late=freePath;late.insert(late.end()-1,209);assert(order==late&&has("late event"));}
    else assert(order==stopPath&&!has("GPI DMA probe OK")&&has("unverified RX[8..35]"));
    if(f==TempMask)assert(has("3098=1")&&has("channel IRQ mask changed"));
    if(f==TimeLimit)assert(now>=250&&delayed<100);
  }
  for(auto f:{StopFail,StopFailTx,BadMask,StuckIeob,PendingBusy,StuckSe,LostAck,LiveProducer}){
    planned();inject=f;issue(201);
    stopped();
    assert(swrites==2&&S(0x9bc)==0x800005b6&&S(0xdbc)==chosen&&pinned&&!freed&&(pinWrites==0||pinWrites==4));
    assert(!G(0x3088)&&votes==0x4002c3c0&&!has("Berlin ROM="));
    if(f==StopFail||f==StopFailTx||f==LostAck)
      assert(has("Berlin version bytes=28 raw=")&&logs.find("Berlin version")<logs.find("release begin")&&arms);
    if(f==BadMask)assert(has("3098=1")&&cmds==5&&has("unverified RX"));
    if(f==TxErr)assert(has("channel error")&&cmds==5&&!has("GPI DMA probe OK"));
  }
  puts("PASS 3098 drift rejected, 3090 alone cannot complete, terminal faults and failed shutdown retain route, page, vote and mask");
}
static void scratchTests(){
  for(unsigned channel:{0u,1u}){
    for(unsigned bit=0;bit<32;++bit){
      planned();
      startedScratch[channel]^=1u<<bit;
      issue(201);
      bool binding = bit<3 || (bit>=4&&bit<8) || (bit>=16&&bit<=20);
      assert(!halted&&!pinned&&(pinWrites==0||pinWrites==4)&&!arms&&freed==1&&cmds==12&&swrites==4);
      assert(rejected==binding && has("GPI channel binding")==binding);
      assert(has("Berlin version bytes=")==!binding && has("TRE posted")==!binding);
      assert(bells==(binding?1u:4u)&&posted==!binding);
      assert(G(0x3088)==0x7f&&votes==0x400283c0);
      assert(!S(0x9bc)&&S(0xdbc)==0x20000);
      if(channel==1&&bit==16)printf("SIMULATED bad RX peer after START\n%s",logs.c_str());
      reject(200);
    }
  }
  planned();startedScratch[0]=startedScratch[1]=0;issue(201);
  assert(!halted&&posted==1&&has("canary=ok")&&has("raw=00010014")&&has("raw=00000014"));
  for(auto f:{EarlyScratch,BadQos}){
    planned();inject=f;issue(201);
    assert(!halted&&rejected&&!pinned&&!posted&&bells==1&&swrites==4);
    assert(has("interlock GPI mismatch")&&has("attempt stopped, release complete"));
    assert(!has("Berlin version bytes=")&&!has("TRE posted"));
  }

  planned();inject=InaccessibleScratch;issue(201);stopped();
  assert(has("GPI register unavailable")&&swrites==2&&pinned&&arms==2&&!posted&&bells==1);
  puts("PASS 64 independent running SCRATCH_0 bit flips, unmodified words, strict setup, QoS and terminal all-ones");
  for(unsigned bit=0;bit<32;++bit){
    eligible();S(0)^=1u<<bit;issue(194);
    if(bit>16 && bit<=19)assert(!halted && stage==Planned);
    else if(bit==16)assert(!halted&&stage==Planned&&has("cr0=210406"));
    else stopped();
    assert(!swrites&&!gWrites&&!pinWrites);
  }
  eligible();S(0)=0x210406;issue(194);S(0)=0x200406;issue(201);stopped();
  assert(!swrites&&!gWrites&&!pinned);
  puts("PASS all CR0 single-bit changes, MTCFG refused, bits 16-19 accepted on admission only");
}
// The two long loops run beside each other: "soft0".."soft2" and "cuts", or everything.
static void dmaTests(const std::string &part){
  const auto wanted=[&](const char *name){return part=="all"||part==name;};
  planned();recordWrites=true;issue(201);recordWrites=false;
  printf("SIMULATED SID and one-shot path; valid reply supplied by mock\n%s",logs.c_str());
  if(halted||rejected)fprintf(stderr,"%s",logs.c_str());
  assert(!halted&&stage==Finished&&has("Berlin ROM=BERLIN")&&has("canary=ok")&&!has("IC_INFO"));
  assert(has("TX0 SCRATCH_0 off=60 raw=16010014 mask=001f00f7 want=10014"));
  assert(has("RX1 SCRATCH_0 off=e0 raw=17000014 mask=001f00f7 want=14"));
  assert(has("TRE posted RX1=1 TX0=3 Berlin read=10014 bytes=36")&&has("TRE cursors TX=3 RX=1 EV=1 seen=1"));
  assert(logs.find("release begin")>logs.find("Berlin version bytes=28 raw=4245524c"));
  assert(logs.find("Berlin version bytes=28 raw=4245524c")<logs.find("Berlin ROM="));
  assert(!pinned&&posted==1&&freed==1&&swrites==4&&(pinWrites==0||pinWrites==4)&&bells==4&&cmds==12);
  assert(votes==0x400283c0&&G(0x3088)==0x7f&&!G(0x3098)&&!G(0x309c)&&!G(0x30b8));
  assert(!R(0x614)&&!R(0x644)&&!R(0x810)&&!R(0x814)&&R(0xe18)==15&&R(0x258)==1);
  assert(!S(0x9bc)&&S(0xdbc)==0x20000&&S(0xc00)==73&&S(0xdc0)==74);
  for(unsigned step:{1,8,33,37,39,45,65,69,193,194,197,198,199,200})reject(step);
  unsigned gcount=gReads+gWrites,scount=sreads,ecount=seReads+seWrites,samples=softIndex;
  for(unsigned i=0;i<3;++i)assert(highWrites[i]==1&&highPort[i]==bus>>32);
  if(wanted("dma")) {
  completionTests();
  scratchTests();
  for(auto f:{TwoEvents,StopTransition,OldDefault,ClearState,ResetDefault,BlankWire,BadChecksum,StickyState}){
    planned();inject=f;issue(201);
    if(halted)fprintf(stderr,"f=%u\n%s",f,logs.c_str());
    assert(!halted&&!pinned&&swrites==4&&bells==(f==TwoEvents?40u:4u)&&posted==(f==TwoEvents?13u:1u)&&pinWrites==4);
    if(f==BlankWire||f==BadChecksum)assert(has("DMA version invalid")&&!has("Berlin ROM="));
    else assert(has("Berlin ROM="));
    assert(has("Berlin version bytes=28 raw="));
    if(f==BlankWire)assert(has("raw=00000000000000000000000000000000000000000000000000000000\n"));
    if(f==BadChecksum)assert(has("raw=4345524c"));
    if(f==TwoEvents)assert(has("TRE cursors TX=3 RX=1 EV=2 seen=3"));
  }
  eligible();S(0)=0x210406;issue(194);physical=(1ull<<36)-49152;
  issue(201);assert(!halted&&has("canary=ok"));
  planned();physical=0xb1000000;issue(201);
  assert(!halted&&has("canary=ok"));
  puts("PASS one 36-byte transaction, high DMA, blank, checksum, EOT pair and sticky release");
  planned();G(0x3098)=2;G(0x309c)=G(0x30b8)=1;inject=AfterHighPort;issue(201);
  assert(glitch&&!halted&&rejected&&cmds==2&&!bells&&!arms&&!pinned&&freed==1&&(pinWrites==0||pinWrites==4));
  assert(swrites==4&&!S(0x9bc)&&S(0xdbc)==0x20000&&G(0x3088)==0x7f);
  assert(G(0x3098)==2&&G(0x309c)==1&&G(0x30b8)==1&&votes==0x400283c0);
  assert(highWrites[2]==1&&highPort[2]==bus>>32&&!highWrites[0]&&!highWrites[1]);
  assert(has("attempt stopped, release complete")&&has("release begin allocated=4 running=0"));
  printf("SIMULATED first readback after high doorbell store\n%s",logs.c_str());
  puts("PASS one EV-only unwind after high DB, saved nonzero masks and slot restored");
  for(unsigned off:{0,0x20,0x24,0x28,0x48,0x800,0xc00,0x9bc,0xdbc,0x9c0,0xdc0,
                    0x1124,0x1128,0x1924,0x1928,0xc9000,0xca000,0xc9058,0xca058}){
    eligible();S(off)^=2;issue(194);stopped();
    assert(!swrites&&!gWrites&&(!banks||off>=0x1000));
  }
  for(unsigned m:{0x800005b6,0x800105b7,0x80000000,0x800000e0,0xffff2aaa}){
    eligible();S(0x888)=m;issue(194);stopped();assert(!swrites&&!banks);
  }
  for(unsigned b:{73,74,0x30000}){
    eligible();S(0x888)=0x80000001;S(0xc88)=b;issue(194);stopped();assert(!swrites&&!banks);
  }
  eligible();PongUsb::smmuBank=72;issue(194);stopped();assert(!swrites&&!banks);
  planned();S(0xdbc)=0;issue(201);stopped();assert(!swrites&&!gWrites&&!pinned);
  planned();S(0x20)=0;issue(201);stopped();assert(!swrites&&!gWrites&&!pinned);
  planned();S(0)^=0x10000;issue(201);stopped();assert(!swrites&&!gWrites&&!pinned);
  for(auto f:{NoMemory,ShortPage}){
    planned();inject=f;issue(201);stopped();assert(!swrites&&!gWrites&&!pinned);
  }
  for(auto addr:{0ull,0x1000000000ull,0x830000011ull}){
    planned();physical=addr;issue(201);stopped();assert(!swrites&&!gWrites&&!pinned);
  }
  puts("PASS exact SID routing, aliases, bank 72 excluded even with corrupt USB handoff, geometry and buffer limits");
  // Once the port has been a host, USB's bank has a map and no bypass (Usb/UsbBank.h).
  const PongUsb::UsbBank bypass={0x10000,0},host={0x1f300,0x27};
  const auto hosted=[&]{eligible();S(0x1124)=host.bar;S(0xc9000)=host.control;};
  hosted();issue(194);stopped();assert(!swrites&&!gWrites);
  PongUsb::usbBank=host;
  eligible();issue(194);stopped();assert(!swrites&&!gWrites);
  hosted();issue(194);assert(!halted&&stage==Planned);issue(201);assert(!halted&&!rejected&&!pinned&&swrites==4&&posted==1&&freed);
  PongUsb::usbBank=bypass;PongUsb::usbBankMoving=1;
  hosted();onSleep=[]{PongUsb::usbBank={0x1f300,0x27};PongUsb::usbBankMoving=0;};issue(194);onSleep=nullptr;
  assert(!halted&&stage==Planned&&!PongUsb::usbBankMoving);
  PongUsb::usbBankMoving=1;hosted();issue(194);stopped();assert(!swrites&&!gWrites);
  PongUsb::usbBankMoving=0;PongUsb::usbBank=bypass;
  puts("PASS USB's bank: a bypass or the host's map, whichever it has now, and nothing while it changes");
  for(auto f:{BadDefault,IgnoreEv,InvalidEE,InvalidId,BadFields,NoLatch,
              RxStartFailure,BankFault,GlobalFault,MidReleaseFault}){
    planned();inject=f;issue(201);stopped();
    assert(pinned&&!freed&&(pinWrites==0||pinWrites==4)&&posted<=1&&!has("Berlin ROM="));
    if(f<=NoLatch||f==BadDefault||f==IgnoreEv)assert(!swrites);
    if(f==RxStartFailure)assert(!posted&&bells==2);
    if(swrites)assert(swrites==2&&S(0x9bc)==0x800005b6);
    if(f==BankFault)printf("SIMULATED CB73 fault, no subsequent MMIO\n%s",logs.c_str());
  }
  for(auto f:{Race,IgnoreRoute,IgnoreMatch,AfterInstall,Sibling,BadBase,BadEvHigh,BadRxSetup,GpiError,
              BadTxFields,BadEr,HalfStart,BeforeTx,LostRoute,WrongTre,WrongHigh,BadCode,ShortEvent,
              ErrorStatus,WrongType,WrongChannel,NoEvent,StaleRx,Overrun,Underrun,RxOnly,Duplicate,
              BadProducer,BadTxRp,StaleRxRp,IgnoreSetting,BadStopEcho}){
    planned();inject=f;issue(201);
    if(halted||!rejected)fprintf(stderr,"f=%u\n%s",f,logs.c_str());
    assert(!halted&&rejected&&!pinned&&freed&&(pinWrites==0||pinWrites==4)&&!arms&&posted<=1);
    assert(!S(0x9bc)&&S(0xdbc)==0x20000&&S(0xc00)==73&&S(0xdc0)==74);
    assert(has("release begin")&&has("attempt stopped, release complete")&&!has("Berlin ROM="));
    assert(!R(0x614)&&!R(0x644)&&!R(0x810)&&!R(0x814)&&votes==0x400283c0);
    assert(!G(0x309c)&&!G(0x3098)&&!G(0x30b8)&&!G(0x30b0)&&G(0x3088)==0x7f);
    assert(swrites==(f==Race?0u:f==IgnoreRoute?1u:f==IgnoreMatch?3u:4u));
    if(f==AfterInstall||f==BadEvHigh||f==Sibling)assert(!posted&&!bells&&cmds==2);
    if(f==BadBase||f==BadRxSetup||f==BadEr||f==BadTxFields||f==IgnoreSetting)assert(!posted&&bells==1);
    if(f==HalfStart)assert(commands[0]==5&&commands[1]==3&&commands[2]==2&&!posted);
    if(f==BeforeTx)assert(!posted&&bells==2);
    if(f==NoEvent||f==RxOnly||f==StaleRxRp)assert(delayed==20050);
    if(f==BadEvHigh||f==HalfStart||f==WrongTre||f==AfterInstall)
      printf("SIMULATED soft mismatch %d, unwind\n%s",f,logs.c_str());
    reject(200);reject(197);
  }
  puts("PASS partial install, EV-only, TX/RX setup, one START, RX-only post, malformed events, timeout, guards and teardown mismatch all unwind");
  for(auto f:{NoRxLatch,WrongRxID,LatePeer,SleepPeer,StopFail,NoRelease,IgnoreRemove,
              IgnoreFault,BadRestore,ChangedRoute,PeerRoute}){
    planned();inject=f;issue(201);stopped();
    assert(has("release begin")&&!has("Berlin ROM=")&&pinned&&(pinWrites==0||pinWrites==4));
    if(f==NoRxLatch||f==WrongRxID||f==LatePeer||f==ChangedRoute||f==PeerRoute)assert(!posted);
    if(f==IgnoreFault)assert(!S(0x9bc)&&swrites==4&&S(0xdbc)==chosen);
    else if(f!=ChangedRoute&&f!=PeerRoute)assert(S(0x9bc)==0x800005b6&&S(0xdbc)==chosen);
    else if(f==ChangedRoute)assert(S(0x9bc)==0x80000017&&swrites==2);
    else assert(!S(0x9bc)&&S(0xdbc)==0x20000);
    if(f==NoRxLatch||f==StopFail||f==NoRelease)assert(delayed==20000);
    if(f==IgnoreFault||f==IgnoreRemove||f==ChangedRoute||f==PeerRoute)
      assert(G(0x3088)==0x7f&&!G(0x3098)&&!G(0x309c)&&!G(0x30b8));
  }
  for(auto f:{CancelAlloc,CancelMatch,CancelStart,CancelPosted}){
    planned();inject=f;issue(201);
    assert(!halted&&has("cancel=1")&&!has("Berlin ROM=")&&posted==unsigned(f==CancelPosted)&&!pinned&&freed==1);
    assert(!S(0x9bc)&&S(0xdbc)==0x20000&&has("attempt stopped, release complete"));
  }
  puts("PASS no foreign slot overwrite, no unconfirmed free, cancellation and teardown failures");
  unsigned unwound=0;
  for(unsigned w:writesToVerify){
    planned();failWrite=w;issue(201);
    if(!halted&&!rejected)fprintf(stderr,"missed store %u\n%s",w,logs.c_str());
    assert(!has("Berlin ROM=")&&!has("DMA version invalid")&&(pinWrites==0||pinWrites==4));
    if(halted){stopped();assert(pinned&&!freed);}
    else {assert(rejected&&!pinned&&freed&&has("attempt stopped, release complete"));++unwound;}
    if(swrites>=2)assert(has("release begin")||has("no more MMIO"));
  }
  printf("PASS dropped %zu state-changing writes, commands and acknowledgements individually, %u clean aborts, no false success\n",writesToVerify.size(),unwound);
  }
  unsigned detected=0,partial=0;
  for(softPattern=0;softPattern<3;++softPattern)if(wanted(("soft"+std::to_string(softPattern)).c_str()))for(unsigned i=1;i<=samples;++i){
    if(!getenv("FULL")&&i%3!=softPattern)continue;
    planned();softAt=i;issue(201);
    assert(softPa&&has("release begin"));
    if(halted)assert(pinned&&!freed&&votes==0x4002c3c0);
    else assert(!S(0x9bc)&&S(0xdbc)==0x20000);
    if(rejected||halted){
      ++detected;
      assert(!has("Berlin ROM=")&&!has("DMA version invalid"));
    }
    if(halted){
      ++partial;
      fprintf(stderr,"incomplete %u:%u %x/%x\n",softPattern,i,softPa,softAddr);
      stopped();
    }
    else {
      assert(!pinned&&freed==1&&!G(0x3098)&&!G(0x309c)&&!G(0x30b8)&&G(0x3088)==0x7f);
      assert(!R(0x614)&&!R(0x644)&&!R(0x810)&&!R(0x814)&&votes==0x400283c0);
    }
  }
  assert(!partial);
  if(detected)  printf("PASS %u post-store nonfault reads (%u rejections, %u incomplete), slot restored on every run\n",getenv("FULL")?samples:samples/3,detected,partial);
  if(!wanted("cuts"))return;
  for(unsigned i=1;i<=gcount;++i){
    boot();cutAtG=i;
    for(unsigned s:{1,65,194,201}){issue(s);if(halted)break;}
    stopped();assert(gReads+gWrites==i);
  }
  for(unsigned i=1;i<=ecount;++i){
    boot();cutAt=i;
    for(unsigned s:{1,65,194,201}){issue(s);if(halted)break;}
    stopped();assert(seReads+seWrites==i);
  }
  unsigned alternateRing=0, alternatePayload=0;
  for(unsigned i=1;i<=scount;++i){
    boot();smCut=i;
    for(unsigned s:{1,65,194,201}){issue(s);if(halted)break;}
    if(halted){stopped();continue;}
    assert(!pinned&&!arms&&!S(ms())&&!S(qMatch())&&G(0x3088)==0x7f);
    if(rejected){assert(!has("Berlin ROM="));continue;}
    // Only an unselected bank can be skipped without rejecting the run.
    assert(freed==1&&posted==1&&syncs==2&&qSyncs==2&&has("Berlin ROM=BERLIN"));
    assert(Spi4::Gpi::Stream::rings.bank==chosen&&Spi4::Gpi::Stream::payload.bank==qb);
    if(chosen==2&&qb==1)++alternateRing;
    else {assert(chosen==1&&qb==3);++alternatePayload;}
  }
  assert(alternateRing==4&&alternatePayload==4);
  puts("PASS only four unselected probes per domain allow alternate banks and successful release");
  printf("PASS DMA path cuts at %u GPI, %u SE and %u SMMU accesses\n",gcount,ecount,scount);
}

#include "test-context.h"
