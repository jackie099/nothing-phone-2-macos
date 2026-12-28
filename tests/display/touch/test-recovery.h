static void recoveryTests(){
  using namespace Spi4::Gpi;
  using namespace PongUsb::TouchRecord;
  boot();
  uint8_t out[128];
  assert(!take(out,64)&&!sent()&&!finish(true));
  assert(!publish("",~0u)&&!publish("",127)&&!publish("",0));
  std::string temp(63,'a');
  assert(publish(temp.c_str(),63)&&!publish(temp.c_str(),63));
  assert(take(out,64)==65&&out[64]=='\n'&&!sent()&&!take(out,64));
  assert(finish(true)&&sent()&&publish(temp.c_str(),63));
  assert(take(out,64)&&finish(false)&&!sent()&&!publish(temp.c_str(),63));
  puts("PASS priority record, short packet, no reuse during transfer, uncertain END");
  for(auto f:{Live0851,TxErr,WrongState,ChInError,BothInError,EngineFailure,DmaError,GeneralBus,GpiGlobal,
              SeCancel,SeAbort,QFault,CdcTimeout,CdcEventTimeout,CdcEnd,TwoBadEvents,DualFault,SeEdge}){
    planned();inject=f;trackTrace=true;issue(201);trackTrace=false;
    if(halted||!rejected)fprintf(stderr,"f=%u\n%s",f,logs.c_str());
    assert(!halted&&rejected&&!pinned&&!arms&&freed&&qSyncs==2&&syncs==2&&swrites==4&&qWrites==4);
    assert((pinWrites==0||pinWrites==4)&&!has("Berlin ROM=")&&!has("GPI DMA probe OK")&&has("attempt stopped, release complete"));
    assert(!G(0x3100)&&!G(0x3118)&&!G(0x3200)&&!R(0x610)&&!R(0x640)&&!R(0xc40)&&!R(0xd40));
    if(f==CdcTimeout)assert(!posted&&bells==1&&cdc.empty()&&has("CDC delivery unconfirmed"));
    else assert(posted&&has("issue EV0 RESET")&&has("error TX/RX/EV ctx="));
    if(f==CdcEventTimeout||f==CdcEnd)assert(has("RAM EV0[0]")&&!has("event 0 ch=")&&has("CDC delivery unconfirmed"));
    if(f==Live0851){
      assert(cdc.find("CDC EV0[0] raw=00101010/00000800/10000000/00220004")!=std::string::npos);
      assert(has("UNEXP_ERR")&&has("issue TX0 STOP")&&has("issue RX1 STOP")&&bells==3);
      assert(logs.find("RAM EV0[0]")<logs.find("interlock UNEXP_ERR"));
      assert(logs.find("issue RX1 STOP")<logs.find("issue TX0 RESET"));
      assert(logs.find("issue TX0 DEALLOC")<logs.find("issue EV0 RESET"));
      assert(logs.find("issue EV0 RESET")<logs.find("SID 5a3 withdrawn"));
      assert(logs.find("CB2 disabled")<logs.find("SID 5b6 withdrawn"));
    }
    if(f==ChInError||f==TxErr||f==BothInError)
      assert(!has("TX0 STOP")&&has("TX0 ERROR -> RESET")&&has("RX1 STOP")==bool(f!=BothInError));
    if(f==WrongState)assert(has("RX1 ERROR -> RESET")&&has("TX0 STOP")&&!has("RX1 STOP"));
    if(f==QFault)assert(has("S1 fault CB2 FSR=")&&has("S1 FAR="));
    if(f==TwoBadEvents)assert(cdc.find("CDC EV0[1] raw=")!=std::string::npos&&
        logs.find("RAM EV0[1]")<logs.find("interlock UNEXP_ERR")&&!has("event 1 ch="));
    if(f==DualFault)assert(has("S1 fault CB1 FSR=")&&has("S1 fault CB2 FSR=")&&has("UNEXP_ERR"));
    if(f==SeEdge)assert(has("SE recovery W1C off=618 observed=c00040"));
    assert(has("issue SE4 CANCEL")==(f==SeCancel||f==SeAbort));
    assert(has("issue SE4 ABORT")==(f==SeAbort));
    if(f==GeneralBus)assert(has("global=1 general=2 log=00004001"));
  }
  puts("PASS UNEXP_ERR, peer and dual ERROR, grouped STOP, RESET, idle or CANCEL then ABORT, W1C, EV RESET, S1 termination and USB timeout");
  for(auto f:{BadPair,SeStuck,SEStuckDma,SEUnknown,SeControlBusy,NoEVReset,NoErrReset,NoStopBad,ForeignSource,QSyncFail,QMoved,QChanged}){
    planned();inject=f;issue(201);stopped();
    assert(!freed&&pinned&&votes==0x4002c3c0&&S(ms())==0x800005b6&&!has("Berlin ROM="));
    if(f==QSyncFail)assert(has("TLB sync timeout")&&!S(qMatch())&&!S(qBase())&&quad(qBase()+32));
    else if(f!=QChanged)assert(S(qMatch())==0x800005a3);
    if(f==QMoved||f==QChanged)assert(!bells);
    if(f==BadPair||f==ForeignSource)assert(cmds==5&&arms==2);
    if(f==SeControlBusy)assert(!arms&&!has("issue SE4")&&R(0x604)==1);
    if(f==NoStopBad||f==NoErrReset||f==NoEVReset)assert(has("timeout")&&!has("EV0 released"));
  }
  for(auto f:{QCollision,QBadLeaf,SeLoop}){
    planned();inject=f;
    if(f==SeLoop)R(0x22c)=1;
    issue(201);
    assert(!halted&&rejected&&!pinned&&!posted&&freed);
    if(f==QCollision)assert(!qWrites&&S(qMatch())==0x800005a3&&S(qRoute())==18);
    if(f==QBadLeaf)assert(!qWrites&&has("S1 table changed"));
    if(f==SeLoop)assert(!seWrites&&has("loopback enabled"));
  }
  for(unsigned m:{0x800005a3u,0x800105a2u}){
    planned();S(0x888)=m;S(0xc88)=19;issue(201);
    assert(!pinned&&!bells&&has("overlapping SID")&&!qStores&&S(0x888)==m&&S(0xc88)==19);
  }
  for(unsigned o:{0x1008,0x1808,0x82010,0x82030,0x82020,0x82028,0x82038,0x8203c,0x82610,0x827f0,0x82000,0xdb8,0x9b8}){
    planned();denyStore=o;issue(201);stopped();
    assert(pinned&&!freed&&!bells&&has("abort")&&S(ms())==0x800005b6);
  }
  puts("PASS no foreign QUP mutation, denied payload stores, stale IRQ, stuck SE and missing commands retain pages, routes and clock");
}
