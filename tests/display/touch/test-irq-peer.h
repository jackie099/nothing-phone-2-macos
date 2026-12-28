// Independent duplex SPI model, including TX chains crossing the ring end.
static unsigned breakAt, clears, heads, tails, remaining, cancelAfter, mLevels, sLevels;
static bool txFirst, splitEot, quietLine, pulseOnly, wantHid, hidMissing, hidTimeout;
static unsigned pulseAt, pulseSeen, firstSubmit;
static unsigned hidStarts, failSubmit, submitted, damageAt;
static std::vector<std::vector<uint8_t>> reports;
static bool traceDisabled();
extern "C" bool pong_hid_start() {
  assert(wantHid&&(pong_touch_state()==207||hardwareStep()==208)&&posted==3&&++hidStarts==1);
  return !hidMissing;
}
extern "C" bool pong_hid_ready(){assert(hidStarts==1);return !hidTimeout;}
extern "C" int pong_hid_submit(const uint8_t *p,unsigned n) {
  assert(wantHid&&hidStarts&&!hidTimeout&&!hidMissing&&p[0]==3&&n==62&&p[61]<=10);
  assert(clears&&posted>=5);
  if (++submitted==failSubmit) return 3;
  unsigned used=0;
  for(unsigned i=0;i<p[61];++i) {
    auto a=p+1+i*6;
    assert((a[0]==2||a[0]==3)&&a[1]>=1&&a[1]<=10&&!(used&(1<<a[1])));
    assert(a[2]+256*a[3]<1080&&a[4]+256*a[5]<2412);
    used|=1<<a[1];
  }
  for(unsigned i=1+6*p[61];i<61;++i)assert(!p[i]);
  if (reports.empty()) firstSubmit=now;
  reports.emplace_back(p,p+n);
  return 0;
}
static void irqPeer(){
  const unsigned base=0x100000;
  assert(arms==2&&(posted<24000||hardwareStep()==208)&&R(0xe18)==15&&!R(0xe1c));
  checkTables();checkQup();
  unsigned i=posted++;
  unsigned x=i<3?256*i:1792+256*((i-3)%8);
  unsigned txBase=4096+48*i%1024,rxBase=5120+16*i%1024;
  uint8_t *p=device+8192+x,*q=device+12288+x;
  unsigned reg=(unsigned(p[1])<<24)|(p[2]<<16)|(p[3]<<8)|p[4];
  unsigned n=0;
  if(p[0]==0xf0){
    assert(i>=4&&reg==Report&&chip[reg]&&heads>clears&&p[5]==0);
    n=6;
  }else{
    assert(p[0]==0xf1&&p[5]==255&&p[6]==255&&p[7]==255);
    if(!i){assert(reg==0x10014);n=36;}
    else if(i<3){assert(reg==0x10070);n=i==1?10:8u+chip[reg]+256*chip[reg+1];}
    else if(reg==Report){++heads;n=34;}
    else {
      assert(reg==Report+26&&(chip[Report+2]&15)>2);
      n=8+8*((chip[Report+2]&15)-2);++tails;
    }
  }
  assert(n<=1031);
  unsigned desc[]={0x3000004,0,5,0x220001,3,0,0,0x200801,base+8192+x,0,n,0x100200};
  unsigned in[]={base+12288+x,0,n,0x100000};
  for(unsigned j=0;j<3;++j)
    assert(!memcmp(device+4096+(txBase+j*16)%1024,desc+4*j,16));
  assert(!memcmp(device+rxBase,in,sizeof in));
  for(unsigned j=0;j<n;++j)assert(q[j]==uint8_t(0x96^j)&&(j<8||!p[j]));
  if(p[0]==0xf0){
    memset(q,255,6);chip[reg]=0;++clears;
    if(remaining){frame(peerDelay?0:(remaining-1)%11);--remaining;}
    if(cancelAfter&&clears==cancelAfter)assert(!pong_touch_request(0));
  }else{
    memset(q,0,8);memcpy(q+8,chip+reg,n-8);
  }
  if(posted==damageAt)q[n]=0;
  for(unsigned j=0;j<2;++j){
    unsigned rxEvent=(j^(i&1)^txFirst)?0:1;
    unsigned ptr=base+(rxEvent?rxBase:4096+(48*i+32)%1024);
    if(posted==breakAt&&j==1)ptr-=16;
    unsigned ev[]={ptr,0,0x2000000|n,0x220003|(rxEvent<<24)};
    memcpy(device+32*i%4096+16*j,ev,16);
  }
  G(0x1010)=base+(32*posted-(splitEot?16:0))%4096;
  G(0x10)=base+4096+48*posted%1024;G(0x90)=base+5120+16*posted%1024;
  G(0x30b0)=1;G(0x3080)=8;
  R(0x610)=mLevels|1;R(0x640)=sLevels;
}
