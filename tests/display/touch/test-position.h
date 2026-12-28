// Known wire positions, independent of the touch implementation.
static void positionTests(){
  struct Test { unsigned x,y; };
  const Test positions[]={{0,0},{1079,0},{0,2411},{1079,2411},{540,1206},{513,2290},{905,211}};
  for(auto p:positions){
    planned();irqFell=wantHid=wantContinuous=true;
    frame(1);auto t=chip+Report+8;
    t[0]=0x50;t[1]=0xde;
    put16(t+2,p.x);put16(t+4,p.y);put16(t+6,350);
    seal(t,10);remaining=1;
    onSleep=[]{
      if(submitted==2)assert(!pong_touch_request(0));
    };
    issue(201);doneContinuous();
    assert(reports.size()==2&&clears==2);
    for(unsigned i=0;i<2;++i) {
      auto &r=reports[i];
      assert(r[0]==3 && r[61]==1 && r[1]==3-i && r[2]==6);
      unsigned x=r[3]+256*r[4], y=r[5]+256*r[6];
      assert(x==p.x&&y==p.y);
    }
    printf("PASS wire to HID down/up id 6 (%u,%u)\n",p.x,p.y);
  }
  boot();readyDesktop();chip[Report]=0;quietLine=true;pulseAt=1201;
  onSleep=[]{
    if(minuteTimes.size()==1)assert(!pong_touch_request(0));
  };
  bootWorker();doneContinuous();
  assert(pulseSeen>=pulseAt&&pulseSeen-pulseAt<=32&&firstSubmit==pulseSeen);
  assert(reports.size()==2&&reports[0][1]==3&&reports[1][1]==2);
  assert(has("downs=2 lifts=2 active=0 stale=0 errors=0"));
  puts("PASS idle to one-sample low, prompt two-finger report, high-line lifts and aggregate minute counters");
}
