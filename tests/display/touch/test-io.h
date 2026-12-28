static void wideCheck(unsigned off,bool store=false,uint64_t v=0){
  assert(!store || (pong_touch_state()!=202&&pong_touch_state()!=204));
  if(traceDisabled()){assert(!store);return;}
  assert(flushed);
  char b[64];
  if(store)snprintf(b,sizeof b,"!Q%x=%016llx ",off,(unsigned long long)v);
  else snprintf(b,sizeof b,"!q%x ",off);
  assert(stamp==b);
  ++checked;stamp.clear();flushed=false;
}
extern "C" int pong_touch_ld32(uintptr_t a,uint32_t *v) {
  unsigned off=a-1;
  if(trapped&&off==trapped){access();precheck(SMMU,off);checkOff(off);return 1;}
  *v=PongUsb::smmu.r(off);
  return 0;
}
extern "C" int pong_touch_ld64(uintptr_t a,uint64_t *v) {
  unsigned off=a-1;
  access();wideCheck(off);checkOff(off);++wideReads;
  assert(off==cbBase()+32||off==cbBase()+40||off==cbBase()+96||off==qBase()+32||off==qBase()+40||off==qBase()+96);
  if(trapped==off)return 1;
  *v=quad(off);
  return 0;
}
extern "C" int pong_touch_st32(uintptr_t a,uint32_t v) {
  unsigned off=a-1;
  if(off==ms()||off==rt()||off==qMatch()||off==qRoute()){
    if(denyStore==off){access();precheck(SMMU,off,true,v);return 1;}
    PongUsb::smmu.w(off,v);
    return 0;
  }
  access();precheck(SMMU,off,true,v);
  if(denyStore==off)return 1;
  bankStore(off,v,false);
  return 0;
}
extern "C" int pong_touch_st64(uintptr_t a,uint64_t v) {
  unsigned off=a-1;
  access();wideCheck(off,true,v);
  if(denyStore==off)return 1;
  bankStore(off,v,true);
  return 0;
}
static void input(){
  unsigned phase=pong_touch_state();
  assert((phase==211||phase==212||phase==214||phase==215)&&!arms&&!bells&&!posted);
  assert(pong_touch_request(1)==EBUSY);
  assert(pong_touch_request(201)==EBUSY&&pong_touch_request(phase==211?203:202)==EBUSY);
  if(phase==held) {
    if(waitCancel)assert(!pong_touch_request(0));
    return;
  }
  if(phase==211){
    ++admissions;pausedStores=gWrites+bankStores+swrites+seWrites+gccWrites;
    if(inject==BadLeaf)cpu[16384+1281*8+1]^=1;
    if(inject==BadExtra)cpu[16384+512*8+8]=3;
    if(inject==Replaced){S(cbBase())=0;S(cbBase()+32)=0x12340000;}
    if(inject==EarlyWrite)device[12288]^=1;
    if(inject==DriftCB)S(cbBase()+0x30)^=1;
    if(inject==DriftPair)S(rt())=73;
    if(inject==SharedCB){S(0x820)=0x80000200;S(0xc20)=chosen;}
    assert(!pong_touch_request(202));
  }else if(phase==212){
    ++announcements;
    qb=chosen+1;qslot=pair-1;
    if(smCut&&chosen==2)qb=1;
    assert(admissions==1&&pausedStores==gWrites+bankStores+swrites+seWrites+gccWrites);
    assert(logs.find("READ-ONLY SID 5b6")!=std::string::npos);
    if(inject==BadTreAfter)device[4096+36]^=1;
    if(inject==BadRequestAfter)device[8192]^=1;
    if(inject==AfterCheck)cpu[16384]^=4;
    assert(!pong_touch_request(204));
  }else if(phase==214){
    assert(!qWrites&&!qStores&&pausedStores==gWrites+bankStores+swrites+seWrites+gccWrites);
    if(inject==QCollision){S(qMatch())=0x800005a3;S(qRoute())=18;}
    if(inject==QBadLeaf)cpu[32768+1280*8]=1;
    assert(!pong_touch_request(205));
  }else{
    assert(qSyncs==1&&qWrites==2&&S(qMatch())==0x800005a3&&S(qRoute())==qb);
    checkQup();
    if(inject==QMoved)S(qRoute())=73;
    if(inject==QChanged)S(qBase()+0x30)^=1;
    assert(!pong_touch_request(wantContinuous?208:wantHid?207:206));
    assert(pong_touch_request(wantHid?206:207)==EBUSY);
  }
}
