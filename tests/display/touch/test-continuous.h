// Exercise the actual wait thread with the USB session unresponsive.
static void readyDesktop(){
  native_legacy_stage=10;pong_display_copies=1;pong_display_transfers=1;pong_metal_pid=127;
  S(0xdb8)=0x20000;
  wantHid=wantContinuous=irqFell=true;
  inject=CdcTimeout;
}
static void doneContinuous(){
  if(halted||rejected||pinned||!freed)fprintf(stderr,"%s",logs.c_str());
  assert(!halted&&!rejected&&!pinned&&freed==1&&!arms&&swrites==4&&qWrites==4&&syncs==2&&qSyncs==2);
  assert(!pong_touch_state()&&has("IRQ final")&&has("attempt stopped, release complete")&&has("cancel=1 blocked=0"));
  assert(logs.find("SID 5a3 withdrawn")<logs.find("SID 5b6 withdrawn"));
  assert(!has("IRQ sample")&&!has("HID report=")&&!has("IRQ header")&&!has("IRQ status clear"));
  assert(!has("GPIO21 1->0 ms=")||logs.rfind("GPIO21 1->0 ms=")<logs.find("IRQ continuous"));
  assert(cdc.empty()&&PongUsb::TouchRecord::state==0&&votes==0x400283c0);
}
static void continuousTests(){
  boot();failLaunch=true;bootWorker();assert(pong_touch_state()==1210&&!accesses&&has("manual only"));
  failLaunch=false;issue(1);
  boot();defer=true;bootWorker();assert(pong_touch_state()==210);
  reject(208,EBUSY);reject(210);assert(!pong_touch_request(0)); // deferred cancellation is drained below
  worker(nullptr,0);assert(!accesses&&stage==Fresh&&!pong_touch_state());
  defer=false;issue(1);
  boot();onSleep=[]{
    assert(!accesses&&pong_touch_state()==210);
    if(now==500)assert(pong_touch_request(1)==0);
  };
  bootWorker();assert(stage==Inspected&&!pong_touch_state()&&jobs==1&&!gWrites&&!sreads);
  onSleep=nullptr;irqFell=true;issue(65);issue(194);issue(201);assert(!halted&&has("duration=2000ms HID=0"));
  boot();beforeReset();bootWorker();assert(!jobs);reject(1,EBUSY);
  puts("PASS boot launch failure, early hold, manual takeover with 206, reset interlock");
  boot();readyDesktop();native_legacy_stage=9;chip[Report]=0;
  onSleep=[]{
    if(now<=5000)assert(!accesses&&pong_touch_state()==210);
    if(now==500) { native_legacy_stage=10;pong_display_copies=0; }
    if(now==1000) { pong_display_copies=1;pong_display_transfers=0; }
    if(now==1500) { pong_display_transfers=1;pong_metal_pid=0; }
    if(now==2000)pong_metal_pid=128;
    if(now==2750)pong_metal_pid=0;
    if(now==3250)pong_metal_pid=129;
    if(now==4000)pong_metal_pid=130;
    if(now>=126000) {assert(pong_touch_state()==208);assert(!pong_touch_request(0));}
  };
  bootWorker();doneContinuous();
  assert(has("auto start WindowServer=130")&&!has("paused state=")&&jobs==1);
  assert(has("auto check=211 next=202")&&has("auto check=212 next=204")&&has("auto check=214 next=205")&&has("auto check=215 next=208"));
  // 8 ms steps for the first 3 s, then 32.
  assert(minuteTimes.size()==2&&heads>=470&&heads<480&&!clears&&!submitted);
  assert(has("IRQ minute ms=60024 ticks=2158 GPIO21=1")&&has("IRQ minute ms=120024 ticks=4033 GPIO21=1"));
  reject(1);
  printf("PASS automatic single worker after display and stable WS, no CDC, 32ms high line, two minute lines, %u reads then stop\n",heads);
  // Sustained idle also crosses the old packet ceiling. Ensure the only
  // output during the 120 idle minutes is the periodic status, then tap.
  boot();readyDesktop();chip[Report]=0;timeLimit=7300000;
  onSleep=[]{
    if(minuteTimes.size()==120){
      if(!submitted){frame(1);remaining=1;}
      else if(submitted==2)assert(!pong_touch_request(0));
    }
  };
  bootWorker();doneContinuous();
  assert(minuteTimes.size()==120&&heads==28128&&clears==2&&submitted==2);
  assert(has("IRQ minute ms=7200024 ticks=225283 GPIO21=1")&&has("reads=28126 empty=28126 touch=0"));
  assert(reports[0][1]==3&&reports[1][1]==2&&firstSubmit-minuteTimes.back()<=32);
  size_t from=logs.find('\n',logs.find("IRQ continuous"))+1;
  for(unsigned i=0;i<120;++i){
    assert(!logs.compare(from,23,"pong-touch: IRQ minute "));
    from=logs.find('\n',from)+1;
    if(i)assert(minuteTimes[i]-minuteTimes[i-1]==60000);
  }
  assert(!logs.compare(from,21,"pong-touch: IRQ final"));
  puts("PASS two simulated idle hours, 225283 GPIO samples, 28126 probes, exactly 120 lines and a working tap after index reduction");
  // This synchronous host stub stalls the worker during the entire reset
  // drain. It must bound the wait even if the worker cannot run at all.
  boot();readyDesktop();frame(1);remaining=3;
  onSleep=[]{
    if(submitted==1){
      onSleep=nullptr;
      unsigned start=now;
      beforeReset();assert(now-start==1500&&resetting);
    }
  };
  bootWorker();doneContinuous();
  assert(submitted==2&&reports[1][1]==2&&resetting);
  puts("PASS USB reset bounds a stalled worker wait at 1500ms, worker lifts and retires on resumption");
  boot();readyDesktop();frame(1);remaining=25999;splitEot=true;
  onSleep=[]{
    if(submitted>=25500)bsdShutdown=true;
  };
  bootWorker();doneContinuous();
  assert(clears==25500&&posted>66000&&reports.size()>=25500&&minuteTimes.size()==3);
  assert(has("IRQ minute ms=60000 ticks=7201 GPIO21=0"));
  printf("PASS auto 120Hz, %u packets, %u reports, three minute lines, two window reductions, BSD shutdown\n",posted,submitted);
  boot();readyDesktop();frame(1);remaining=5;
  onSleep=[]{
    if(submitted==1)bsdShutdown=true;
  };
  bootWorker();doneContinuous();
  assert(submitted==2&&reports[1][1]==2&&reports[0][2]==reports[1][2]);
  puts("PASS BSD shutdown while down lifts last accepted contact");
  planned();reject(208);wantHid=irqFell=wantContinuous=true;frame(1);cancelAfter=2;remaining=3;
  issue(201);doneContinuous();assert(submitted==2&&reports.back()[1]==2&&has("paused state=215 next=206"));
  puts("PASS manual 208, cancellation during ACK, exit lift");
  boot();readyDesktop();hidMissing=true;bootWorker();
  assert(rejected&&!halted&&!pinned&&!submitted&&has("HID unavailable")&&has("duration=2000ms HID=0"));
  boot();readyDesktop();inject=AfterInstall;bootWorker();
  assert(!posted&&!pinWrites&&!pinned&&freed&&!halted&&!has("auto check=211")&&has("attempt stopped"));
  boot();readyDesktop();frame(10);remaining=12000;breakAt=24001;
  bootWorker();assert(!halted&&rejected&&posted==24001&&!pinned&&freed&&has("invalid transfer event"));
  puts("PASS HID missing bounded fallback, bad mapping stops automatic setup, bad EOT after rebase rejected");
}
