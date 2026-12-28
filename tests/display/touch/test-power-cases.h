static void powerTests(){
  auto released=[]{
    assert(!halted&&!pinned&&freed&&!arms&&syncs==2&&qSyncs==2);
    assert(!S(ms())&&!S(qMatch())&&votes==0x400283c0);
    assert(logs.find("SID 5a3 withdrawn")<logs.find("SID 5b6 withdrawn"));
  };
  planned();issue(201);readyPower();released();
  assert(fires==6&&has("checksum=0421 OK")&&!has("IRQ header"));
  unsigned num=powerStores;
  assert(padWrites==4);
  for(unsigned mask=0;mask<16;++mask) {
    planned();
    for(unsigned i=0;i<4;++i)padCfg[i]=(mask>>i)&1?0x84:0x41;
    issue(201);released();readyPower();
    assert(padWrites==4u-__builtin_popcount(mask));
    for(auto x:padCfg)assert(x==0x84);
  }
  for(unsigned i=0;i<4;++i) {
    for(unsigned cfg:{0x200u,0x1000u,0x8u,~0u}) {
      planned();padCfg[i]=cfg;issue(201);released();
      assert(rejected&&!pinWrites&&!padWrites&&!fires&&!posted&&has("pad ownership"));
    }
    planned();ignorePad=i+1;issue(201);released();
    assert(rejected&&!bells&&!gpioPins[1]&&pinWrites==3&&has("mux readback"));
  }
  puts("PASS QUP4 preserves all 16 native/input combinations, rejects active alternate pins and dropped mux stores before reset release");
  planned();rails[0][0]=1840;rails[0][1]=1;rails[0][2]=7;
  rails[1][0]=3000;rails[1][1]=1;rails[1][2]=5;
  A(0xd00+2*672+28)=1;issue(201);released();readyPower();
  assert(fires==5&&rails[0][0]==1840&&rails[1][0]==3000&&has("TCS=0")&&!has("vote ldoc12"));
  for(unsigned i=0;i<18;++i){
    planned();
    switch(i){
      case 0:D(4)^=1;break;
      case 1:D(28)=~0u;break;
      case 2:D(184)=0x30530;break;
      case 3:D(184)|=1;break;
      case 4:D(232)=l3;break;
      case 5:memcpy(dbWords+48,"ldoc3",5);break;
      case 6:A(0)=0x30000;break;
      case 7:A(0xd18)=0;break;
      case 8:gpioPins[2]=0x200;break;
      case 9:gpioPins[0]=4;break;
      case 10:rails[0][0]=1981;break;
      case 11:rails[1][0]=3545;break;
      case 12:rails[0][0]=1700;rails[0][1]=1;break;
      case 13:inject=BadReset;break;
      case 14:stuckPower=true;break;
      case 15:noEnable=true;break;
      case 16:stalePower=true;for(unsigned j=0;j<3;++j)A(0xd00+672*2+60+j*20)=0x10100;break;
      case 17:glitchPin=true;break;
    }
    issue(201);released();
    assert(!posted&&!bells&&rejected&&!has("Berlin ROM="));
    if(i<10)assert(!powerStores&&!pinWrites);
    if(i==14||i==16)assert(has("DRV2 completion uncertain")&&fires==1);
  }
  planned();cancelPulse=true;issue(201);released();
  assert(has("cancel=1")&&!posted&&!bells);
  unsigned refused=0;
  for(unsigned i=1;i<=num;++i) {
    planned();skipPower=i;issue(201);released();
    if(posted){assert(!rejected);readyPower();}
    else {++refused;assert(rejected&&!bells&&!has("Berlin ROM="));}
  }
  printf("PASS power sequencing, shared panel vote, 18 admission and completion negatives, cancellation and %u TCS store drops (%u refused)\n",num,refused);
  for(bool reverse:{false,true})for(unsigned n=0;n<=10;++n){
    planned();txFirst=reverse;irqFell=true;
    uint8_t *p=chip+0x10070;
    switch(n){
      case 1:p[0]=0;p[1]=4;break;
      case 2:p[32]=0xff;seal(p,190);break;
      case 3:p[83]=1;p[84]=0;seal(p,190);break;
      case 4:p[10]^=8;break;
      case 5:chip[Report+6]^=1;break;
      case 6:memset(chip+Report,0,8);break;
      case 7:put16(p,1023);seal(p,1023);put16(p+83,0x150);seal(p,1023);break;
      case 8:chip[0x10014]^=1;break;
      case 9:frame(0);break;
      case 10:chip[Report]=64;seal(chip+Report,8);break;
    }
    issue(201);released();
    bool infoError=(n>=1&&n<=4)||n==7;
    assert(rejected==infoError&&!hidStarts);
    bool event=!infoError&&n!=8;
    assert(has("IRQ header")==event);
    assert(clears==unsigned(event&&n!=6));
    if(n==8||infoError)assert(!has("Berlin ROM="));else assert(has("Berlin ROM=BERLIN"));
    if(n==0||n==9)assert(has("checksum=OK kind=touch")&&has("IRQ GPIO21=0 falls=1"));
    if(n==5)assert(has("checksum=invalid kind=invalid")&&!tails);
    if(n==6)assert(has("kind=empty"));
    if(n==10)assert(has("kind=other"));
    if(!n&&!reverse)printf("SIMULATED IRQ, IC_INFO and header\n%s",logs.c_str());
  }
  for(bool reverse:{false,true}){
    planned();irqFell=splitEot=pulseOnly=true;txFirst=reverse;
    issue(201);released();
    assert(!rejected&&bells==53&&posted==13&&has("IRQ GPIO21=1 falls=1")&&has("kind=touch"));
    planned();irqFell=splitEot=quietLine=true;txFirst=reverse;chip[Report]=0;
    issue(201);released();
    assert(!rejected&&posted==11&&has("IRQ GPIO21=1 falls=0")&&has("kind=empty")&&!clears);
    planned();irqFell=true;txFirst=reverse;gpioPins[3]=0;
    issue(201);released();
    assert(!rejected&&posted==245&&has("IRQ GPIO21=0 falls=0")&&has("kind=touch"));
  }
  puts("PASS split RX-first and TX-first completion batches, sampled pulse, quiet and already-low IRQ");
  for(unsigned i=1;i<=6;++i)for(bool guard:{false,true}){
    planned();irqFell=true;
    if(guard)damageAt=i;else breakAt=i;
    issue(201);released();
    assert(posted==i&&rejected&&has(guard?"RX guard":"invalid transfer event")&&has("SE recovery W1C"));
    assert(R(0x610)==0x8000080&&R(0x640)==0x8000000);
  }
  puts("PASS both EOT orders, IC_INFO size, counts, bounds, checksum, bad pointers and canaries on version, length, data, header, tail and ACK");
  for(unsigned m:{0u,128u,0x8000000u,0x8000080u})for(unsigned s:{0u,0x8000000u})for(bool error:{false,true}) {
    planned();irqFell=true;mLevels=m;sLevels=s;breakAt=error?1:0;issue(201);released();
    assert(rejected==error&&R(0x610)==m&&R(0x640)==s);
  }
  puts("PASS sticky M_RX_IRQ and M/S RX_FIFO_LAST in all combinations on normal and error teardown, W1C excludes levels");
}
