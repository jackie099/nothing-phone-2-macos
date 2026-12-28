static void afterRead() {
  if (submitted) {
    assert(heads && hidStarts==1 && pong_touch_state()==208 && pong_touch_input_ready());
    assert(!pong_touch_request(0));
  }
}
static void delayedSurvey(unsigned off) {
  if (off!=0x4000 || rawState()!=Survey) return;
  assert(has("GPII1 idle") && gReads==11 && !sreads && !gWrites);
  assert(pong_touch_state()==65 && pong_touch_request(65)==EBUSY && pong_touch_request(1)==EBUSY);
  now+=10001;
  checkDeadline(now);
  checkDeadline(now+100);
  assert(pong_touch_state()==2065 && has("timeout step=65 owner still active"));
  assert(logs.find("timeout step=65")==logs.rfind("timeout step=65"));
  onGpi=nullptr;
}
static void fixTests() {
  for(unsigned m=0;m<16;++m){
    boot();readyDesktop();S(0)|=m<<16;
    onSleep=afterRead;bootWorker();doneContinuous();
    assert(jobs==1 && heads && submitted==2 && !has("retry step="));
  }
  puts("PASS all 16 CR0 reset values reached HID, read and contact + lift");
  boot();readyDesktop();S(0)|=1u<<20;bootWorker();
  assert(!rawState() && pong_touch_state()==1194 && halted && !swrites && !gWrites && !pinWrites);
  assert(!has("retry step=") && has("auto failed step=194") && has("SMMU handoff cr0=300406"));
  reject(1,EIO);
  puts("PASS invalid CR0 stops at 1194 without MMIO retry");
  boot();readyDesktop();onGpi=delayedSurvey;
  onSleep=[]{
    if(now>11000 && rawState()==DesktopWait){
      assert(votes==0x400283c0 && !pinWrites && !gWrites && !swrites && !pinned && stage==Fresh);
      assert(!pong_touch_input_ready());
    }
    if(rawState()==208 && !heads)assert(pong_touch_state()==216 && !pong_touch_input_ready());
    afterRead();
  };
  bootWorker();doneContinuous();
  assert(jobs==1 && has("retry step=65 timeout=1") && submitted==2);
  puts("PASS stalled survey after GPII1, independent deadline, single owner retry, real input gate");
  boot();readyDesktop();inject=MissingMap;bootWorker();
  assert(has("retry step=65") && has("attempt=2") && stage==Fresh && !gWrites && !swrites && !halted);
  assert(pong_touch_state()==1065 && !rawState() && jobs==1 && votes==0x400283c0);
  inject=Good; issue(1); assert(stage==Inspected);
  boot();readyDesktop();inject=NoMemory;
  onSleep=[]{
    if (now>1000 && rawState()==DesktopWait) {
      assert(!pinned && !swrites && !gWrites && !pinWrites && votes==0x400283c0);
      inject=Good;
    }
    afterRead();
  };
  bootWorker();doneContinuous();assert(has("retry step=201") && jobs==1 && submitted==2);
  puts("PASS exhausted AP map retry leaves manual inspect available, transient allocation failure retried cleanly");
  boot();readyDesktop();onGpi=delayedSurvey;
  onSleep=[]{if(now>11000 && rawState()==DesktopWait)assert(!pong_touch_request(0));};
  bootWorker();assert(!rawState() && !pong_touch_state() && jobs==1 && !gWrites && !swrites);
  boot();readyDesktop();onGpi=delayedSurvey;
  onSleep=[]{if(now>11000 && rawState()==DesktopWait)assert(!pong_touch_request(1));};
  bootWorker();assert(stage==Inspected && jobs==1 && !gWrites && !swrites && !pong_touch_state());
  puts("PASS manual hold and manual takeover during retry");
  boot();bootWorker();assert(now==120000 && !accesses && has("desktop timeout") && pong_touch_state()==2210);
  issue(1);assert(stage==Inspected);
  boot();onSleep=[]{ if(now==120000)assert(!pong_touch_request(1)); };bootWorker();
  assert(stage==Inspected && !pong_touch_state() && jobs==1);
  puts("PASS desktop timeout, late manual start and claim at deadline");
  boot();readyDesktop();hidTimeout=true;bootWorker();
  assert(hidStarts==1 && !submitted && !pinned && !halted && !has("retry step="));
  assert(has("HID service timeout") && pong_touch_state()==2217);
  boot();readyDesktop();inject=AfterInstall;bootWorker();
  assert(!has("retry step=") && !posted && !pinned && freed && pong_touch_state()==1201);
  puts("PASS HID timeout and postclaim failure unwind without replay");
  boot();readyDesktop();
  onGpi=[](unsigned) {
    if (!pinned || rawState()!=Prepare || gWrites) return;
    now+=10001;
    checkDeadline(now);
    assert(pong_touch_state()==2201);
    onGpi=nullptr;
  };
  onSleep=[]{
    if (now>11000 && rawState()==DesktopWait) {
      assert(!Spi4::Gpi::dma && !pinned && freed==1 && !gWrites && !swrites && !pinWrites);
    }
    afterRead();
  };
  bootWorker();
  assert(!halted && jobs==1 && freed==2 && submitted==2 && has("retry step=201 timeout=1"));
  puts("PASS pre-claim timeout after allocation releases buffer and retries without stale DMA mode");
  boot();readyDesktop();chip[Report+6]^=1;
  onSleep=[]{
    if (heads==1) {
      assert(!submitted && !pong_touch_input_ready() && pong_touch_state()==216);
      frame(1);
    }
    afterRead();
  };
  bootWorker();doneContinuous();assert(submitted==2 && heads==2);
  boot();readyDesktop();chip[Report+6]^=1;
  onSleep=[]{
    if (heads==1 && !timedOut) {
      assert(pong_touch_state()==216 && !pong_touch_input_ready());
      now+=5001;
      checkDeadline(now);
      assert(pong_touch_state()==2218);
    }
  };
  bootWorker();assert(!submitted && !halted && !pinned && freed==1 && !has("retry step="));
  assert(pong_touch_state()==2218 && has("timeout step=218"));
  boot();readyDesktop();chip[Report+6]^=1;
  onSleep=[]{
    if (heads && rawState()==208) {
      assert(pong_touch_state()==216 && !pong_touch_input_ready());
      frame(1);chip[Report+6]^=1;
    }
  };
  bootWorker();assert(!submitted && !halted && !pinned && freed==1 && heads==16 && has("no valid first report"));
  assert(pong_touch_state()==1218 && !has("retry step="));
  puts("PASS malformed first packet cannot publish 208, good second read, 5s and 16-invalid limits");
}
