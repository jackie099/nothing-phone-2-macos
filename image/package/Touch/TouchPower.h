// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in PongTouch. SM8475 Pong PM8350C and APSS DRV2 only.
// See Linux cmd-db.c, rpmh-rsc.c, qcom-rpmh-regulator.c, goodix_berlin_core.c
// and the active TCS layout tested by PongActiveVote.inc. No sleep/wake writes.
namespace TouchPower {
static PongUsb::Map db, rsc, pins, pads;
constexpr unsigned DbSize=0x20000, Irq=0xd00, None=3;
constexpr unsigned ctl=0x14, status=0x18, enable=0x1c, waitMask=0x10;
constexpr unsigned arm=1u<<16, trigger=1u<<24;
struct Rail { const char *name; unsigned minMV, maxMV, base; };
// Use the stock init-voltage vote, not the approximate regulator label.
static Rail io={"ldoc12",1800,1980,0}, av={"ldoc3",2700,3544,0};
static unsigned word(unsigned off) {
  before('d',off);
  return db.r(off);
}
static bool resolve(unsigned &l12, unsigned &l3) {
  // Headers start at byte 8, offsets are relative to the data at byte 144.
  unsigned ver=word(0);
  if (!ver || ver==~0u || word(4)!=0x0c0330db) return false;
  l12=l3=0;
  for (unsigned h=8; h<136; h+=16) {
    unsigned header=word(h);
    if (!(header&65535)) break;
    if ((header&65535)!=4) continue; // CMD_DB_HW_VRM
    unsigned p=144+(header>>16), count=word(h+4)>>16;
    if ((p&3) || !count || count>512 || count>(DbSize-p)/24) return false;
    for (unsigned i=0; i<count; ++i,p+=24) {
      if (word(p)!=0x636f646c) continue; // "ldoc"
      unsigned id=word(p+4);
      if (id!=0x3231 && id!=0x33) continue; // "12" or "3", zero padded
      unsigned &address=id==0x33 ? l3 : l12;
      if (address) return false;
      address=word(p+16);
      if ((address&0xffff000f)!=0x40000) return false;
    }
  }
  return l12 && l3 && l12!=l3;
}
static unsigned rd(unsigned off) {
  before('r',off);
  return rsc.r(off);
}
static void wr(unsigned off, unsigned v) {
  before('R',off,v);
  rsc.w(off,v);
}
static bool set(unsigned off, unsigned v) {
  wr(off,v);
  for (unsigned n=0;n<50;n++) {
    if (rd(off)==v) return true;
    IODelay(2);
  }
  note("pong-touch: DRV2 mismatch off=%x want=%x\n",off,v);
  return false;
}
constexpr unsigned slotBase(unsigned i) { return Irq+0x2a0*i; }
static unsigned selectSlot() {
  unsigned ver=rd(0), caps=rd(12), pending=rd(Irq+4), slot=None;
  if (ver!=0x20700 || caps==~0u || ((caps>>12)&63)<8 || (caps>>27)<3) return None;
  for (unsigned i=0;i<None;++i) {
    unsigned t=slotBase(i), st=rd(t+status), c=rd(t+ctl);
    if (!st || st==~0u || (c&trigger)) return None;
    if (!(pending&(1u<<i)) && !c && !rd(t+enable)) slot=i;
  }
  return slot;
}
struct State { unsigned mv, mode, on; };
static bool transaction(const Rail &rail, bool writing, State &v) {
  unsigned slot=selectSlot();
  if (slot==None) return block("DRV2 active TCS busy");
  unsigned t=slotBase(slot), bit=1u<<slot;
  // An already enabled display supply must never receive a lower vote.
  // In that case only mode and enable may need to be requested.
  unsigned first=writing && v.on ? 1 : 0;
  const unsigned offsets[]={0,8,4}, values[]={rail.minMV,7,1};
  unsigned n=3-first, mask=(1u<<n)-1, saved[3][3];
  unsigned irq=rd(Irq), wait=rd(t+waitMask);
  if (irq==~0u || wait==~0u) return false;
  for (unsigned i=0;i<n;++i)
    for (unsigned j=0;j<3;++j) saved[i][j]=rd(t+0x30+20*i+4*j);
  note("pong-touch: DRV2 active TCS=%u %s %s base=%x commands=%u\n",
       slot,writing?"vote":"read",rail.name,rail.base,n);
  if (cancelled() || selectSlot()!=slot || rd(Irq)!=irq || rd(t+waitMask)!=wait) return false;
  bool staged=set(Irq,irq&~bit);
  for (unsigned i=0;staged && i<n;++i) {
    unsigned at=t+0x30+20*i;
    staged=set(at,writing?0x10108:0x108) && set(at+4,rail.base+offsets[first+i]) &&
           (!writing || set(at+8,values[first+i]));
  }
  // Validate the complete list a second time before enabling it, including
  // the exact address and mV data. No cached trigger across cancellation.
  for (unsigned i=0;staged && i<n;++i) {
    unsigned at=t+0x30+20*i;
    staged=rd(at)==(writing?0x10108u:0x108u) && rd(at+4)==rail.base+offsets[first+i] &&
           (!writing || rd(at+8)==values[first+i]);
  }
  staged=staged && selectSlot()==slot && rd(Irq)==(irq&~bit) &&
         set(t+waitMask,mask) && set(t+enable,mask) && !(rd(Irq+4)&bit) &&
         !rd(t+ctl) && rd(t+status) && set(t+ctl,arm);
  bool fired=staged && !cancelled();
  if (fired) {
    // Keep trigger -> first status sample short. A previously completed
    // command is not sufficient. Require new progress or a fresh IRQ.
    bool progress=false, done=false;
    for (unsigned i=0;i<n;++i)
      if ((rd(t+0x3c+20*i)&0x10100)!=0x10100) progress=true;
    wr(t+ctl,arm|trigger);
    for (unsigned k=0;k<10000;++k) {
      unsigned idle=rsc.r(t+status);
      bool all=true;
      for (unsigned i=0;i<n;++i) {
        unsigned s=rsc.r(t+0x3c+20*i);
        if (s==~0u || idle==~0u) return block("DRV2 status unavailable, slot retained");
        if ((s&0x10100)!=0x10100) all=false;
      }
      if (!idle || !all) progress=true;
      else if (progress || (rsc.r(Irq+4)&bit)) { done=true; break; }
      IODelay(10);
    }
    unsigned control=rd(t+ctl);
    if (!done || rd(t+enable)!=mask || rd(t+waitMask)!=mask || (control&~trigger)!=arm) {
      note("pong-touch: DRV2 TCS=%u ctl=%x status=%x cmd0=%x irq=%x\n",
           slot,control,rd(t+status),rd(t+0x3c),rd(Irq+4));
      return block("DRV2 completion uncertain, slot retained");
    }
    if (!writing) v={rd(t+0x40),rd(t+0x54),rd(t+0x68)};
    if (!set(t+ctl,arm)) return block("DRV2 trigger clear");
  }
  // Only a known idle slot is reusable. Quiesce before restoring any
  // descriptor words. Never clear a peer's pending completion.
  unsigned c=rd(t+ctl);
  if ((c && c!=arm) || !rd(t+status) || !set(t+ctl,0) || !set(t+enable,0))
    return block("DRV2 disarm");
  if (fired) wr(Irq+8,bit);
  if (rd(Irq+4)&bit) return block("DRV2 pending");
  for (unsigned i=0;i<n;++i)
    for (unsigned j=0;j<3;++j)
      if (!set(t+0x30+20*i+4*j,saved[i][j])) return block("DRV2 command restore");
  if (!set(t+waitMask,wait) || (rd(Irq)&~bit)!=(irq&~bit) || !set(Irq,irq))
    return block("DRV2 mask restore");
  return fired;
}
static bool sense(const Rail &rail, State &v) {
  if (!transaction(rail,false,v)) return false;
  if (v.mv==~0u || v.mode==~0u || v.on==~0u) return false;
  // qcom-rpmh-regulator.c masks for the three VRM response registers.
  v.mv &= 0x1fff;
  v.mode &= 7;
  v.on &= 1;
  note("pong-touch: VRM %s mV=%u mode=%u enabled=%u\n",rail.name,v.mv,v.mode,v.on);
  return v.mv<=rail.maxMV && (!v.on || v.mv>=rail.minMV);
}
static bool vote(const Rail &rail, unsigned delay) {
  State v={};
  if (cancelled() || !sense(rail,v)) return false;
  unsigned floor=v.on ? v.mv : rail.minMV;
  if ((!v.on || v.mode!=7) && !transaction(rail,true,v)) return false;
  uint64_t begin=nowMs();
  IOSleep(delay);
  if (nowMs()-begin<=delay) IOSleep(2);
  if (nowMs()-begin<=delay) return block("rail settle time");
  if (cancelled() || !sense(rail,v) || !v.on || v.mode!=7 || v.mv<floor) return false;
  note("pong-touch: VRM %s ready mV=%u HPM settle>=%ums\n",rail.name,v.mv,delay);
  return true;
}

// One 16 KiB mapping. Only GPIO20 CFG/IO and GPIO21 CFG/input.
// Never drive the active-low interrupt or program TLMM interrupt delivery.
enum Pin : unsigned { ResetCfg=0, ResetIo=4, IntCfg=0x1000, IntIo=0x1004 };
static unsigned sample(Pin p) {
  before('p',p);
  return pins.r(p);
}
static bool drive(Pin p,unsigned v) {
  if (cancelled() || !((p==ResetCfg && v==0x2c3) || (p==ResetIo && (v==0 || v==2)) ||
                       (p==IntCfg && v==0xc3))) return false;
  before('P',p,v);
  pins.w(p,v);
  unsigned actual=sample(p);
  return p==ResetIo ? (actual&~1u)==v : actual==v;
}
static unsigned level, falls;
static bool irqSample() {
  unsigned next=sample(IntIo);
  if (next>1) return block("GPIO21 input");
  if (level && !next) ++falls;
  if (next!=level && falls<6 && !(polling && continuous())) note("pong-touch: GPIO21 %u->%u ms=%llu\n",level,next,(unsigned long long)nowMs());
  level=next;
  return true;
}
// Linux sm8450 PINGROUP(16..19, qup4, ...). Both compiled Pong SPI4
// states specify 6 mA and bias-disable. Only claim plain GPIO inputs,
// while the controller is in reset. Leave an inherited QUP4 mux intact.
constexpr unsigned padOffset[]={0,0x1000,0x2000,0x3000};
static unsigned inherited[4];
static unsigned pad(unsigned i) {
  before('t',padOffset[i]);
  return pads.r(padOffset[i]);
}
static bool previewPads(bool confirm) {
  unsigned mask=0;
  for (unsigned i=0;i<4;++i) {
    unsigned cfg=pad(i);
    if (confirm && inherited[i]!=cfg) return block("SPI4 pad changed");
    inherited[i]=cfg;
    if ((cfg&0x3c)==4 && !(cfg&~0x3ffu)) continue;
    if (cfg&~0x1c3u) {
      note("pong-touch: SPI4 refused GPIO%u cfg=%x\n",16+i,cfg);
      return block("SPI4 pad ownership");
    }
    mask|=1u<<i;
  }
  note("pong-touch: SPI4 GPIO16..19 cfg=%x/%x/%x/%x mux-needed=%x\n",
       inherited[0],inherited[1],inherited[2],inherited[3],mask);
  return true;
}
static bool checkPads(bool configure) {
  for (unsigned i=4;i--;) { // CS0 first, then SCLK and data
    bool native=(inherited[i]&0x3c)==4;
    unsigned want=native ? inherited[i] : 0x84;
    if (configure && !native) {
      if (cancelled() || sample(ResetCfg)!=0x2c3 || sample(ResetIo)!=0 ||
          pad(i)!=inherited[i]) return block("SPI4 mux precondition");
      before('T',padOffset[i],want);
      pads.w(padOffset[i],want);
    }
    if (pad(i)!=want) return block("SPI4 mux readback");
  }
  return true;
}
static bool plan(bool confirm) {
  if (!db.open(0x80860000,DbSize) || !rsc.open(0x17a20000,0x10000) ||
      !pins.open(0x0f114000,0x4000) || !pads.open(0x0f110000,0x4000)) return block("power maps");
  unsigned l12,l3;
  if (!resolve(l12,l3) || (confirm && (l12!=io.base || l3!=av.base)))
    return block("cmd-db VRM identity");
  io.base=l12;
  av.base=l3;
  unsigned slot=selectSlot(), cfg=sample(ResetCfg), reset=sample(ResetIo), in=sample(IntCfg), irq=sample(IntIo);
  note("pong-touch: cmd-db ldoc12=%x ldoc3=%x DRV2 slot=%u GPIO20 cfg=%x io=%x GPIO21 cfg=%x io=%x\n",
       l12,l3,slot,cfg,reset,in,irq);
  return (slot<None && cfg==1 && !reset && !in && irq<=1 && previewPads(confirm)) || block("power handoff");
}
static bool start() {
  if (!plan(true) || !drive(ResetIo,0) || !drive(ResetCfg,0x2c3) || sample(ResetIo)!=0)
    return block("GPIO20 assert");
  note("pong-touch: GPIO20 reset low, voting VDDIO then AVDD\n");
  if (!vote(io,3) || !drive(IntCfg,0xc3) || !vote(av,15)) return block("rail setup");
  IOSleep(2);
  if (sample(ResetCfg)!=0x2c3 || sample(ResetIo) || sample(IntCfg)!=0xc3) return block("reset low check");
  if (!checkPads(true)) return false;
  note("pong-touch: SPI4 QUP4 mux verified, CS0 native\n");
  level=sample(IntIo);
  falls=0;
  if (level>1 || !drive(ResetIo,2)) return block("GPIO20 release");
  note("pong-touch: GPIO20 reset released, GPIO21=%u, VRM votes held until reboot\n",level);
  // Berlin-D startup without the Linux 0xaa boot-option write.
  uint64_t startMs=nowMs();
  IOSleep(4);
  for (unsigned i=0;i<100;++i) {
    if (cancelled() || !irqSample()) return false;
    IOSleep(1);
  }
  unsigned state=sample(ResetIo);
  if (nowMs()-startMs<104) return block("startup time");
  note("pong-touch: GPIO20 io=%x after 104ms GPIO21=%u falls=%u\n",state,level,falls);
  return (state==3 && sample(ResetCfg)==0x2c3 && sample(IntCfg)==0xc3) || block("reset high check");
}
} // namespace TouchPower
