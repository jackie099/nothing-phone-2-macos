// Independent simulated SMMU. Extern accessors are the sole entry.
// The test Map stores a nonzero sentinel for its virtual address.
static unsigned chosen=1, pair=111, trapped, denyStore, bankStores, syncs, invalidations, wideReads;
static unsigned admissions, announcements, pausedStores, held, tlbBusy;
static bool waitCancel,live0851,live0934;
static unsigned captured[24];
static unsigned qb, qslot, qStores, qSyncs, qInv, qWrites;
static unsigned qBase(){return 0x80000+qb*4096;}
static unsigned qMatch(){return 0x800+4*qslot;}
static unsigned qRoute(){return 0xc00+4*qslot;}
static unsigned cbBase(){return 0x80000+chosen*4096;}
static unsigned ms(){return 0x800+4*pair;}
static unsigned rt(){return 0xc00+4*pair;}
static void checkOff(unsigned o) {
  assert(o<sizeof mapRegs && o%4==0);
  assert(o!=0x1120&&o!=0x1520&&o!=0x1920&&o/4096!=0xc8);
  if (o>=0x1000) {
    ++banks;
    assert((o>=0x1004&&o<=0x1128)||(o>=0x1804&&o<=0x1928)||
           (o>=0x81000&&o<=0xca058));
  } else assert(o==0||o==0x20||o==0x24||o==0x28||o==0x48||
                (o>=0x800&&o<=0x9c0)||(o>=0xc00&&o<=0xdc0));
}
static unsigned sRead(unsigned o) {
  ++sreads;checkOff(o);
  if(smCut&&sreads==smCut){
    if(pong_touch_state()==204&&(o==0x1008||o==0x1808||o==0x82000||o==0x82058))qb=3;
    if(pong_touch_state()==194&&(o==0x1004||o==0x1804||o==0x81000||o==0x81058))chosen=2;return ~0u;}
  if(inject==LostRoute&&posted&&o==ms()&&!glitch){glitch=true;return 0;}
  if(inject==BankFault&&posted&&o==0xc9058)return damage(2);
  if(inject==GlobalFault&&posted&&o==0x48)return damage(1);
  if(inject==Race&&cmds&&o==ms())return 0x800005b6;
  if(inject==AfterInstall&&swrites==2&&o==ms()&&!glitch){glitch=true;return 0;}
  if(inject==MidReleaseFault&&commands[0]>=5&&o==0x48)return damage(1);
  if(inject==OwnFault&&posted&&o==cbBase()+0x58)return 2;
  if(inject==Stalled&&posted&&o==cbBase()+0x58)return damage(0x40000002);
  if((o==cbBase()+0x7f4||o==qBase()+0x7f4)&&tlbBusy){--tlbBusy;return 1;}
  if(live0934){
    for(unsigned b:{cbBase(),qBase()}){
      if(o==b+0x58 && S(b+0x10))return 0x400;
      if(o==b+0x10 && S(o))return S(o)|0x60;
      if(o==b&&S(o)==0x1027)return 0x27;
    }
  }
  if(live0851&&bankStores&&o==cbBase()+0x58)return 0x400;
  if(inject==QFault&&posted&&o==qBase()+0x58)return 2;
  if(inject==DualFault&&posted&&(o==qBase()+0x58||o==cbBase()+0x58))return 2;
  if((live0851||inject==AsidHint)&&o==cbBase()+0x10&&bankStores)return S(o)|0x60;
  if((live0851||inject==AsidHint)&&o==cbBase()&&S(o)==0x1027)return 0x27;
  return S(o);
}
static uint64_t quad(unsigned off){return S(off)|(uint64_t(S(off+4))<<32);}
static void checkTables(){
  const unsigned c=cbBase();
  assert(S(0x1000+4*chosen)==0x1f300&&S(0x1800+4*chosen)==1&&S(c)==0x1027);
  assert(S(c+0x30)==0x809c351c&&S(c+0x10)==0x38011&&S(c+0x38)==0xff44&&!S(c+0x3c));
  assert(quad(c+0x20)==(0x5b6ull<<48)+physical+16384&&quad(c+0x28)==0x5b6ull<<48);
  // Walk the device's view of the tables. Reject a block or extra
  // valid descriptor anywhere, even in the spare table page.
  uint64_t word;
  for(unsigned i=0;i<2048;++i){
    memcpy(&word,device+16384+i*8,8);
    if(i==0)assert(word==physical+0x5003);
    else if(i==512)assert(word==physical+0x6003);
    else if(i>=1280&&i<1284){
      unsigned j=i-1280;
      assert((word&0xfffffffff000ull)==physical+j*4096);
      assert((word&4095)==(j==1||j==2?0xfc7:0xf47));
      assert((word>>48)==0x60);
    } else assert(!word);
  }
}
static void checkQup(){
  unsigned c=qBase();
  assert(qb&&qb!=chosen&&qb<72&&qslot&&qslot!=pair);
  assert(S(0x1000+4*qb)==0x1f300&&S(0x1800+4*qb)==1&&S(c)==0x1027);
  assert(S(c+0x30)==0x809c351c&&S(c+0x10)==0x38011&&S(c+0x38)==0xff44&&!S(c+0x3c));
  assert(quad(c+32)==(0x5a3ull<<48)+physical+32768&&quad(c+40)==0x5a3ull<<48);
  for(unsigned i=0;i<2048;++i){
    uint64_t word;
    memcpy(&word,device+32768+i*8,8);
    if(i==0)assert(word==physical+0x9003);
    else if(i==512)assert(word==physical+0xa003);
    else if(i==1282)assert(word==(physical+0x2fc7+(0x60ull<<48)));
    else if(i==1283)assert(word==(physical+0x3f47+(0x60ull<<48)));
    else assert(!word);
  }
}
static void qStore(unsigned o,unsigned v){
  ++qWrites;
  assert(qslot<112&&qslot&&qslot!=pair&&qb!=chosen&&S(ms())==0x800005b6&&S(rt())==chosen);
  if(o==qRoute()){
    assert(!S(qMatch()));
    if(v==qb)assert(qWrites==1&&S(o)==0x20000);
    else assert(v==0x20000&&S(o)==qb);
  }else{
    assert(o==qMatch());
    if(v)assert(v==0x800005a3&&qWrites==2&&!S(o)&&S(qRoute())==qb);
    else assert(qWrites==3&&S(o)==0x800005a3&&S(qRoute())==qb);
  }
  if(v==qb||v==0x800005a3){
    assert(qSyncs==1&&qInv==1&&!bells&&!arms&&G(0x1000)==0x10110012);
    checkTables();checkQup();
  }else assert(!arms&&!model[0]&&!model[1]&&!model[2]&&G(0x3088)==0x7f&&delayed>=50);
  S(o)=v;
}
static void qBankStore(unsigned o,uint64_t v,bool wide){
  ++qStores;
  unsigned c=qBase();
  assert(pinned&&qb!=chosen&&qb>0&&qb<72&&!S(qMatch())&&S(qRoute())==0x20000);
  if(o==0x1000+4*qb)assert(v==0x1f300&&!S(c));
  else if(o==0x1800+4*qb)assert(v==1&&!S(c));
  else{
    assert(o>=c&&o<c+4096);
    if(wide){
      assert(!S(c)&&(o==c+32||o==c+40));
      if(v)assert(!qWrites);
      else assert(qSyncs&&!tlbBusy);
      S(o+4)=unsigned(v>>32);
    }else switch(o-c){
      case 0:if(v)assert(v==0x1027&&!S(o)&&qSyncs==1&&!qWrites);
             else if(qWrites)assert(!arms&&!model[2]&&S(c)==0x1027);
             break;
      case 0x10:case 0x30:case 0x38:case 0x3c:assert(!S(c)&&!qWrites);break;
      case 0x610:assert(!S(c)&&v==0x5a3);++qInv;break;
      case 0x7f0:assert(!S(c)&&v==~0u&&qInv==qSyncs+1);++qSyncs;
        if(inject==QSyncFail&&qWrites)tlbBusy=5000;
        break;
      default:assert(false);
    }
  }
  S(o)=unsigned(v);
}
static void sStore(unsigned o,unsigned v){
  checkOff(o);
  if(o==qRoute()||o==qMatch())return qStore(o,v);
  ++swrites;
  assert(pinned&&votes==0x4002c3c0);
  assert(o==rt()||o==ms());
  if(o==rt()?v==chosen:v!=0){
    assert(!G(0x3088)&&G(0x1000)==0x10110012&&syncs==1&&invalidations==1);
    checkTables();
  } else {
    assert(G(0x3088)==0x7f&&!G(0x3090)&&!G(0x3094)&&!G(0x30b0)&&!arms);
    assert(!model[0]&&!model[1]&&!model[2]&&R(0x614)==(live0934?0x33c0007eu:0u)&&R(0x644)==(live0934?0x3001e36u:0u)&&!R(0x810)&&!R(0x814));
    assert(!R(0x40)&&!R(0xe40)&&!(R(0x610)&~0x8000080u)&&!(R(0x640)&~0x8000000u)&&!R(0xc40)&&!R(0xd40));
    assert(S(cbBase())==(inject==Replaced?0u:0x1027u)&&delayed>=50);
  }
  if(o==rt()) {
    assert(!S(ms()));
    if(v==chosen)assert(swrites==1&&S(o)==0x20000);
    else assert(v==0x20000&&S(o)==chosen);
  }else if(v)assert(swrites==2&&v==0x800005b6&&!S(o)&&S(rt())==chosen);
  else assert(swrites==3&&S(o)==0x800005b6&&S(rt())==chosen);
  if((inject==IgnoreRoute&&swrites==1)||(inject==IgnoreMatch&&swrites==2)||
     (inject==IgnoreRemove&&swrites==3)||(inject==IgnoreFault&&swrites==4))return;
  S(o)=v;
  if(o==ms()&&v){
    if(inject==CancelMatch)assert(!pong_touch_request(0));
    if(inject==ChangedRoute)S(o)=0x80000017;
    if(inject==PeerRoute)S(0x888)=0x800105b7;
  }
}
static void bankStore(unsigned o,uint64_t v,bool wide){
  checkOff(o);
  if(qb!=chosen&&(o==0x1000+4*qb||o==0x1800+4*qb||o/4096==128+qb))return qBankStore(o,v,wide);
  ++bankStores;
  const unsigned c=cbBase();
  assert(pinned&&chosen>0&&chosen<72&&!S(ms())&&S(rt())==0x20000);
  if(o==0x1000+4*chosen)assert(v==0x1f300&&!S(c));
  else if(o==0x1800+4*chosen)assert(v==1&&!S(c));
  else{
    assert(o>=c&&o<c+4096);
    if(wide) {
      assert(!S(c)&&(o==c+32||o==c+40));
      if(v)assert(!swrites&&S(c+0x10)==0x38011&&S(c+0x30)==0x809c351c);
      else assert(syncs&&!tlbBusy);
      S(o+4)=unsigned(v>>32);
    }else switch(o-c) {
      case 0:
        if(v)assert(v==0x1027&&!S(o)&&syncs==1&&!swrites);
        else if(swrites)assert(!arms&&!model[2]&&S(c)==0x1027);
        break;
      case 0x10:case 0x30:case 0x38:case 0x3c:assert(!S(c)&&!swrites);break;
      case 0x610:assert(!S(c)&&v==0x5b6);++invalidations;break;
      case 0x7f0:assert(!S(c)&&v==~0u&&invalidations==syncs+1);++syncs;
        if(inject==BusySync||(inject==LateSync&&swrites))tlbBusy=5000;
        if(inject==SlowSync)tlbBusy=3;
        break;
      default:assert(false);
    }
  }
  if(inject==BadTcr&&o==c+0x30)v^=0x100;
  if(inject==BadTTBR&&o==c+32&&v)v^=0x1000;
  if(inject==NoDisable&&o==c&&!v&&swrites)return;
  S(o)=unsigned(v);
}
