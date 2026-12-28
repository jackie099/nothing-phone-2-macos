// Independent DRV2/PM8350C peer. Unrelated slots, GPIO, SMEM writes and
// all state changes before step 206 are forbidden.
constexpr unsigned RSC=0x17a20000, DB=0x80860000, l12=0x42d00, l3=0x40f00;
static unsigned padCfg[4],prevPad,padWrites,ignorePad;
static unsigned rsc[0x1600/4],dbWords[256], rails[2][3],fires,powerStores,ioAt,avAt,skipPower;
static bool stalePower,stuckPower,noEnable,glitchPin;
static unsigned &D(unsigned p) { assert(!(p&3)&&p<sizeof dbWords);return dbWords[p/4]; }
static unsigned &A(unsigned p) { assert(!(p&3)&&p<sizeof rsc);return rsc[p/4]; }
static void powerBoot(){
  memset(rails,0,sizeof rails);memset(rsc,0,sizeof rsc);memset(dbWords,0,sizeof dbWords);
  mLevels=0x8000080;sLevels=0x8000000;hidStarts=failSubmit=submitted=damageAt=0;
  wantHid=hidMissing=hidTimeout=false;reports.clear();
  pulseAt=pulseSeen=firstSubmit=0;
  clears=heads=tails=remaining=cancelAfter=0;
  prevPad=0x4000;ignorePad=padWrites=0;memset(padCfg,0,sizeof padCfg);
  txFirst=splitEot=quietLine=pulseOnly=false;breakAt=0;
  irqFell=stalePower=stuckPower=noEnable=glitchPin=false;
  fires=powerStores=ioAt=avAt=skipPower=0;
  D(0)=1;D(4)=0x0c0330db;D(8)=3;D(12)=1u<<16;
  D(24)=(24<<16)|4;D(28)=3u<<16;
  memcpy(dbWords+42,"ldoc3",5);D(184)=l3;
  memcpy(dbWords+48,"ldoc9",5);D(208)=0x40250;
  memcpy(dbWords+54,"ldoc12",6);D(232)=l12;
  A(0)=0x20700;A(12)=(8<<12)|(16u<<27);
  A(0xd00)=7;A(0xd04)=2;
  for(unsigned j=0;j<3;++j){
    unsigned t=0xd00+672*j;
    A(t+0x18)=1;A(t+0x10)=2;
    for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k)
      A(t+48+20*i+4*k)=0xbeef+k+i;
  }
}
static unsigned powerRead(unsigned off){
  if(!off||off==12||off==0xd04||off==0xd00)return A(off);
  assert(off>=0xd00&&off<0xd00+672*3);
  unsigned x=(off-0xd00)%672;
  assert((x>=16&&x<=28)||(x>=48&&x<=104));
  return A(off);
}
static void powerStore(unsigned off,unsigned value){
  assert((pong_touch_state()==206||pong_touch_state()==207||hardwareStep()==208)||pong_touch_state()==16);
  assert(S(ms())&&S(qMatch())&&model[2]==1&&!arms&&!bells&&pinWrites>=2);
  if(++powerStores==skipPower)return;
  if(off==0xd00){assert(value==7||value==3||value==6);A(off)=value;return;}
  if(off==0xd08){assert(value==1||value==4);A(0xd04)&=~value;return;}
  assert(off>=0xd00&&off<0xd00+3*672);
  unsigned slot=(off-0xd00)/672,t=0xd00+672*slot,x=off-t;
  assert(slot!=1);
  assert(x==16||x==20||x==28||(x>=48&&x<=96&&(x-48)%20<=8));
  if(x!=20)assert(!A(t+20));
  A(off)=value;
  if(x!=20||value!=0x1010000)return;
  assert(!(A(0xd00)&(1u<<slot))&&!(A(0xd04)&(1u<<slot)));
  assert(A(t+16)==A(t+28)&&(A(t+28)==3||A(t+28)==7));
  assert(!gpioPins[1]&&gpioPins[0]==0x2c3);
  ++fires;
  if(stuckPower){A(t+24)=0;return;}
  if(stalePower)return;
  unsigned n=A(t+28)==3?2:3;
  unsigned rail=(A(t+52)&~15u)==l12?0:1;
  if(rail)assert(now-ioAt>=3&&rails[0][1]&&rails[0][2]==7&&gpioPins[2]==0xc3);
  for(unsigned i=0;i<n;++i){
    unsigned at=t+48+20*i,base=rail?l3:l12;
    assert(A(at)==0x108||A(at)==0x10108);
    unsigned j=i==n-1?1:i==n-2?2:0;
    assert(A(at+4)==base+4*j);
    if(A(at)==0x10108){
      unsigned vote=A(at+8);
      if(j==0)assert(!rails[rail][1]&&vote==(rail?2700u:1800u));
      else assert(vote==(j==1?1u:7u));
      if(j==1){if(rail)avAt=now;else ioAt=now;}
      if(j!=1||!noEnable)rails[rail][j]=vote;
    }else A(at+16)=rails[rail][j];
    A(at+12)=0x10100;
  }
  A(0xd04)|=1u<<slot;
}
static void pinStore(unsigned o,unsigned v){
  assert(!posted&&!arms&&!bells&&(pong_touch_state()==206||pong_touch_state()==207||hardwareStep()==208)&&S(ms())&&S(qMatch()));
  if(++pinWrites==1){assert(o==4&&!v);gpioPins[1]=0;}
  else if(pinWrites==2){assert(!o&&v==0x2c3);lowAt=now;if(inject!=BadReset)gpioPins[0]=v;}
  else if(pinWrites==3){assert(o==0x1000&&v==0xc3&&rails[0][1]&&now-ioAt>=3);gpioPins[2]=v;}
  else{
    assert(pinWrites==4&&o==4&&v==2&&now-lowAt>=20&&now-avAt>=15&&rails[1][1]);
    for(auto x:padCfg)assert((x&0x3c)==4);
    gpioPins[1]=glitchPin?2:3;highAt=now;
  }
}
static void readyPower(){
  assert(pinWrites==4&&gpioPins[1]==3&&gpioPins[2]==0xc3&&now-highAt>=104&&fires>=4&&fires<=6);
  assert(rails[0][0]>=1800&&rails[0][0]<=1980&&rails[1][0]>=2700&&rails[1][0]<=3544);
  for(unsigned i=0;i<2;++i)assert(rails[i][1]==1&&rails[i][2]==7);
  assert(A(0xd00)==7&&A(0xd04)==2);
  for(unsigned j=0;j<3;++j){
    unsigned t=0xd00+672*j;
    assert(A(t+16)==2&&!A(t+20)&&(!A(t+28)||(j==2&&A(t+28)==1)));
    for(unsigned i=0;i<3;++i)for(unsigned k=0;k<3;++k)
      assert(A(t+48+20*i+4*k)==0xbeef+k+i);
  }
}
