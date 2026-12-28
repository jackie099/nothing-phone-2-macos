static void hidTests(){
  auto setup=[]{
    planned();irqFell=wantHid=true;reject(207);
  };
  auto done=[]{
    issue(201);
    if(halted||pinned)fprintf(stderr,"%s",logs.c_str());
    assert(!halted&&!pinned&&!arms&&freed&&swrites==4&&qWrites==4&&syncs==2&&qSyncs==2);
    assert(logs.find("SID 5a3 withdrawn")<logs.find("SID 5b6 withdrawn"));
    assert(has("blocked=0")&&has("IRQ final")&&R(0x610)==0x8000080&&R(0x640)==0x8000000);
  };
  setup();quietLine=true;chip[Report]=0;done();
  assert(!rejected&&has("ticks=7200 ms=60000")&&has("HID=1 reports=0 errors=0"));
  assert(!clears&&hidStarts==1&&heads==240&&!submitted);
  printf("SIMULATED HID idle\n%s",logs.c_str());
  setup();quietLine=true;chip[Report]=0;pulseAt=now+220;done();
  assert(pulseSeen>=pulseAt && pulseSeen-pulseAt<10 && firstSubmit==pulseSeen);
  assert(has("GPIO21=1 falls=1") && clears==2 && reports.size()==2);
  assert(reports[0][61]==2 && reports[1][61]==2 && reports[1][1]==2 && reports[1][7]==2);
  puts("PASS GPIO21 low for one sample after idle, submit before fallback and follow up on high line for lifts");
  setup();frame(0);done();
  assert(!rejected&&clears==1&&reports.size()==1&&reports[0][61]==0&&has("HID report=1 contacts=0 entries=0"));
  puts("PASS 207 enables timed HID, high line with no event stays silent, real zero-contact report delivered and cleared");
  for(bool split:{false,true}) {
    setup();splitEot=split;txFirst=true;remaining=200;done();
    assert(!rejected&&clears==201&&reports.size()==201&&posted>700&&posted<900&&tails>140);
    assert(reports[0][61]==10&&reports[0][1]==3&&reports[0][2]==1);
    assert(reports[0][3]==55&&reports[0][4]==4&&reports[0][5]==107&&reports[0][6]==9);
    for(unsigned i=0;i<201;++i) {
      unsigned n=i==0?10:(200-i)%11,old=i==0?0:i==1?10:(201-i)%11;
      const auto &r=reports[i];
      assert(r[61]==std::max(n,old));
      unsigned touching=0,up=0;
      for(unsigned j=0;j<r[61];++j){
        auto a=r.data()+1+6*j;
        unsigned id=a[1]-1;
        assert(a[2]+256u*a[3]==1079-id&&a[4]+256u*a[5]==2411-id);
        if(a[0]==3){assert(id<n);++touching;}
        else{assert(id>=n&&id<old);++up;}
      }
      assert(touching==n&&up+touching==r[61]);
      std::string entry="HID report="+std::to_string(i+1)+" contacts="+std::to_string(n)+" entries="+std::to_string(r[61])+"\n";
      assert(has(entry.c_str()));
    }
    assert(has("reports=201 errors=0")&&has("ticks=7200"));
  }
  puts("PASS 201 frames with 0..10 contacts, per-report logs, exact axes, lifts, TX/RX/EV wraps, combined and split EOT");
  // Prevent accidental dependence on the short fixture's 0x10300, or
  // reading fields at constant offsets despite variable frequency tables.
  for(unsigned address:{0x1085cu,0x1ffa6u}) {
    setup();Report=address;frame(10);remaining=1;
    auto info=chip+0x10070;
    memset(info,0,1023);put16(info,1023);
    put16(info+6,0x1234);put16(info+8,0xabcd);info[10]=9;
    info[28]=24;info[29]=42;info[30]=2;info[31]=3;
    unsigned pos=32;
    for(unsigned n:{4u,5u,6u,7u,8u}){
      info[pos++]=n;
      for(unsigned j=0;j<n;++j){put16(info+pos,100+j);pos+=2;}
    }
    auto field=[&](unsigned off,unsigned value,unsigned length){
      put16(info+pos+off,value);put16(info+pos+off+2,value>>16);put16(info+pos+off+4,length);
    };
    for(unsigned i=0;i<5;++i)field(6*i,0x10500+0x80*i,0x80);
    field(44,address,8);put16(info+pos+50,8);seal(info,1023);
    done();
    assert(!rejected&&clears==2&&reports.size()==2&&reports[0][61]==10&&reports[1][1]==2);
    assert(has("size=1023 checksum OK")&&has("head=8 point=8 cfg=abcd1234 rev=9"));
    assert(has("panel drv=24 sen=42 buttons=2 force=3 cmd=10500 reply=10580 state=10600 buffer=10680 frame=10700 logical=1080x2412"));
    assert(has(address==0x1085c?"IRQ status clear addr=1085c":"IRQ status clear addr=1ffa6"));
  }
  puts("PASS 1023-byte IC_INFO, five variable lists, nonzero configuration, panel and controls, relocated report, last legal window and ACK");
  setup();remaining=7199;splitEot=true;done();
  assert(!rejected&&clears==7200&&heads==7200&&reports.size()==7200&&posted>19000&&has("reports=7200 errors=0"));
  puts("PASS simulated full minute with 7200 changing frames and split EOTs, over 19000 packets, no stale cursor or missed lift");
  setup();frame(1);done();
  assert(reports.size()==2&&has("HID stale contacts")&&reports[1][1]==2);
  setup();frame(2);remaining=4;cancelAfter=2;done();
  assert(reports.size()==2&&reports[1][1]==2&&reports[1][7]==2&&has("cancel=1 blocked=0"));
  setup();frame(2);remaining=10;failSubmit=2;done();
  assert(reports.size()==2&&reports[1][61]==2&&reports[1][1]==2&&rejected&&has("HID submit error="));
  setup();frame(1);failSubmit=2;done();
  assert(reports.size()==2&&submitted==3&&reports[1][1]==2);
  for(bool missing:{true,false}){
    setup();hidMissing=missing;hidTimeout=!missing;done();
    assert(rejected&&hidStarts&&!submitted&&has("HID unavailable")&&clears==1);
  }
  puts("PASS cancel during clear, stale lift, failed delivery preserves history, retry, unavailable family and event service timeout");
  for(unsigned i=0;i<8;++i) {
    setup();
    auto p=chip+Report;
    switch(i){
      case 0:p[6]^=1;break;
      case 1:p[88]^=1;break;
      case 2:p[2]=11;seal(p,8);break;
      case 3:p[16]=0;seal(p+8,82);break;
      case 4:p[8]=0xf0;seal(p+8,82);break;
      case 5:put16(p+10,1080);seal(p+8,82);break;
      case 6:put16(p+12,2412);seal(p+8,82);break;
      case 7:p[0]=0x40;seal(p,8);break;
    }
    done();assert(clears==1&&!submitted&&!rejected&&has(i==7?"kind=other":"kind=invalid"));
  }
  setup();frame(2);chip[Report+8]=1;seal(chip+Report+8,18);done();
  assert(reports[0][61]==1&&reports[0][2]==2);
  for(unsigned i=0;i<5;++i) {
    setup();auto p=chip+0x10070;
    if(i==0)put16(p+39+50,7);
    if(i==1){put16(p+39+44,65500);put16(p+39+46,1);}
    if(i==2){put16(p+39,Report);put16(p+39+2,1);}
    if(i==3){chip[0x10014]^=1;seal(chip+0x10014,28);}
    if(i==4)put16(p+39+44,0x80);
    seal(p,190);issue(201);
    assert(!halted&&rejected&&!pinned&&posted==3&&!clears&&!hidStarts&&has("identity or report window"));
  }
  puts("PASS invalid headers, reports, counts, IDs, bounds and requests cleared without HID, stylus filtered, bad address or identity blocks clear and publish");
  for(unsigned i:{22u,43u,64u,128u,129u,256u}){
    setup();remaining=180;breakAt=i;splitEot=true;
    issue(201);assert(rejected&&!halted&&posted==i&&!pinned&&!arms&&has("invalid transfer event"));
    assert(syncs==2&&qSyncs==2&&has("worker finished cancel=0 blocked=0"));
  }
  puts("PASS invalid event at TX chain split, RX and EV wraps releases contacts and both routes");
}
