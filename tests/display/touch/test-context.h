static void contextTests(){
  using namespace Spi4::Gpi;
  // Skip both firmware handoffs, disabled CB with foreign attributes,
  // enabled, stalled and trapped banks. Never even read the excluded page.
  for(unsigned off:{0x1004,0x1804,0x81000,0x81058}){
    eligible();trapped=off;chosen=2;issue(194);
    assert(has("SEA read32")&&Stream::rings.bank==chosen&&!swrites&&!bankStores);
    issue(201);
    assert(!halted&&!rejected&&!pinned&&posted==1&&syncs==2&&has("CB2 disabled"));
  }
  eligible();
  S(0x9bc)=0x80002800;S(0xdbc)=1;
  S(0x9b8)=0x80000402;S(0xdb8)=2;
  S(0x9b4)=0x800200a5;S(0xdb4)=3;
  S(0x9b0)=0x402;S(0xdb0)=0x20000;
  S(0x9ac)=0;S(0xdac)=7;S(0xda4)=S(0xda8)=0x20000;pair=106;
  S(0x1010)=0x10000;S(0x1814)=1;S(0x86000)=1;S(0x87058)=2;
  S(0x88058)=0x40000000;S(0x89000)=0x60;
  chosen=10;S(cbBase())=0x10384318;
  issue(194);assert(Stream::rings.bank==chosen&&Stream::rings.slot==pair&&!swrites&&!bankStores);
  issue(201);
  assert(posted==1&&!halted&&!pinned&&has("slot=106 smr=800005b6 s2cr=a -> CB10"));
  assert(S(0x9bc)==0x80002800&&S(0xdbc)==1&&S(0x9b8)==0x80000402&&S(0xdb8)==2);
  assert(S(0x9b0)==0x402&&S(0xdac)==7&&S(0x86000)==1&&S(0x87058)==2);
  eligible();for(unsigned i=1;i<72;++i)S(0x1000+4*i)=0x10000;
  issue(194);stopped();assert(has("no free readable")&&!swrites&&!bankStores&&!gWrites);
  planned();S(0x81000)=1;issue(201);stopped();assert(!swrites&&!bankStores&&!pinned);
  planned();S(0x890)=0x80002800;S(0xc90)=1;issue(201);stopped();assert(!swrites&&!bankStores&&!pinned);
  puts("PASS trapped probe skips, fixed exclusions, masked users and 2800/402 preserved, alternate CB/slot, no bank, intervening owner");
  for(unsigned phase:{211,212,214,215})for(bool cancel:{false,true}){
    planned();held=phase;waitCancel=cancel;
    issue(201);
    assert(!halted&&!pinned&&!posted&&!bells&&!arms&&swrites==4&&syncs==2&&freed==1);
    assert(has("cancel=1")&&has("attempt stopped")&&has("timed out")==!cancel);
    assert(has("READ-ONLY SID")==bool(phase!=211));
    assert(cmds==2&&G(0x3088)==0x7f&&votes==0x400283c0);
    assert(qWrites==(phase==215?4u:0u));
    reject(202);reject(203);reject(201);reject(204);reject(205);reject(206);
  }
  for(auto f:{BadLeaf,BadExtra,AfterCheck,BadTcr,BadTTBR}){
    planned();inject=f;issue(201);
    assert(!halted&&rejected&&!pinned&&!bells&&!posted&&freed==1);
    assert(!S(0x9bc)&&S(0xdbc)==0x20000&&has("attempt stopped")&&!S(cbBase()));
    if(f==BadTcr||f==BadTTBR)assert(!swrites&&!admissions&&!announcements);
    else assert(has("S1 table changed")&&admissions==1&&announcements==unsigned(f==AfterCheck));
  }
  puts("PASS four independent 60s timeouts, cancel at each pause, no bell before final choice, read-only evidence, corrupt table/TTBR/TCR");
  planned();inject=Replaced;issue(201);stopped();
  assert(!bells&&pinned&&!S(cbBase())&&S(cbBase()+32)==0x12340000&&syncs==1&&!S(ms()));
  for(auto f:{BadTreAfter,BadRequestAfter,EarlyWrite}){
    planned();inject=f;issue(201);
    assert(!halted&&rejected&&!bells&&!pinned&&syncs==2&&freed==1&&!S(ms()));
    assert(has(f==EarlyWrite ? "RX changed before post" : f==BadTreAfter ? "TX TRE changed" : "TRE or request changed"));
  }
  puts("PASS no foreign TTBR clear on bank replacement, post-wait TRE/request and early receive changes blocked");
  for(auto f:{DriftCB,DriftPair,SharedCB,NoDisable,Stalled,BusySync,LateSync}){
    planned();inject=f;issue(201);stopped();
    assert(!has("Berlin ROM=")&&pinned&&!freed);
    if(f==BusySync||f==LateSync)assert(has("S1 TLB sync timeout")&&tlbBusy);
    if(f==DriftPair)assert(S(ms())==0x800005b6&&S(rt())==73);
    if(f==DriftCB||f==DriftPair||f==SharedCB){
      assert(!bells&&!posted&&S(cbBase())==0x1027);
    }
    if(f==BusySync)assert(!bells&&!swrites&&!S(cbBase()));
    if(f==NoDisable)assert(S(cbBase())==0x1027&&syncs==1&&!S(ms()));
    if(f==Stalled)assert(has("stalled")&&syncs==1&&S(ms())==0x800005b6);
    if(f==LateSync)assert(!S(ms())&&!S(cbBase())&&quad(cbBase()+32));
  }
  planned();inject=OwnFault;issue(201);
  assert(!halted&&rejected&&has("S1 fault CB1 FSR=00000002")&&has("S1 FAR=")&&!has("Berlin ROM="));
  assert(!pinned&&posted&&syncs==2&&!S(cbBase())&&!S(ms())&&!quad(cbBase()+32));
  printf("SIMULATED nonstall S1 fault with successful STOP and withdrawal\n%s",logs.c_str());
  for(auto f:{SlowSync,AsidHint}){
    planned();inject=f;issue(201);
    assert(!halted&&!pinned&&posted&&syncs==2&&has("Berlin ROM="));
  }
  puts("PASS owner drift, shared CB, optional ASIDPNE/TBI, FSR/FAR reporting and termination, sync timeout, pin on ambiguity");
  for(unsigned off:{0x1004,0x1804,0x81010,0x81030,0x81020,0x81028,0x81038,0x8103c,
                    0x81610,0x817f0,0x81000,0xdbc,0x9bc}){
    planned();denyStore=off;issue(201);stopped();
    assert(!posted&&!bells&&pinned&&!freed&&(has("write abort")||has("write64 abort")));
  }
  for(unsigned off:{0x1004,0x1804,0x81010,0x81030,0x81020,0x81028,0x81038,0x8103c,
                    0x817f4,0x81000,0xdbc,0x9bc}){
    planned();trapped=off;issue(201);stopped();
    assert(!posted&&!bells&&!freed&&(has("read abort")||has("read64 abort")));
  }
  puts("PASS simulated synchronous aborts on guarded SMMU 32/64-bit loads and stores, no MMIO after terminal fault");
}
