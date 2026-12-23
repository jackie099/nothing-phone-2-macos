// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in GpiRead.h. Bounded recovery for one owned pair, with
// TYPE delivery masked and the translation contexts still installed.
static bool evidenceSE() {
  unsigned st, m, s, tx, rx, dbg, cmd, fw;
  if (!Spi4::get(Status,st) || !Spi4::get(Irq,m) || !Spi4::get(SecondaryIrq,s) ||
      !Spi4::get(TxDmaIrq,tx) || !Spi4::get(RxDmaIrq,rx) || !Spi4::get(DmaDebug,dbg)) return false;
  note("pong-touch: SE4 error status=%x M=%x S=%x TX=%x RX=%x debug=%x\n",st,m,s,tx,rx,dbg);
  if (!Spi4::get(CmdError,cmd) || !Spi4::get(FwError,fw)) return false;
  note("pong-touch: SE4 error CMD=%x FW=%x\n",cmd,fw);
  return true;
}

// Only a stable STARTED or ERROR state of our exact pair is admissible.
// A preexisting channel notice must never satisfy a subsequent STOP.
// ERROR is not proof of STOPPED. Require a fresh RESET completion for it.
static bool recoverSources() {
  unsigned type, ch, ev, end, glob, gen, log, t, r, e, tx, rx, rp;
  if (!dataPosted || pending || !owner || !exclusive || !gsiOwned ||
      allocated!=7 || running!=3 || !expect(1,Mask,0) || !expect(1,ChMask,3) ||
      !expect(1,EvMask,1) || !expect(1,EndMask,1) || !gsiRoute() ||
      !get(1,Type,type) || !get(1,ChSrc,ch) || !get(1,EvSrc,ev) || !get(1,EndSrc,end) ||
      !get(1,Global,glob) || !get(1,General,gen) || !get(1,ErrorLog,log)) return false;
  note("pong-touch: error IRQ type=%x CH=%x EV=%x IEOB=%x global=%x general=%x log=%08x\n",
       type,ch,ev,end,glob,gen,log);
  if (!get(1,ctx[TxCh],t) || !get(1,ctx[RxCh],r) || !get(1,ctx[EvCh],e) ||
      !get(1,ctx[TxCh]+16,tx) || !get(1,ctx[RxCh]+16,rx) || !get(1,ctx[EvCh]+16,rp)) return false;
  note("pong-touch: error TX/RX/EV ctx=%08x/%08x/%08x rp=%08x/%08x/%08x\n",t,r,e,tx,rx,rp);
  if (!evidenceSE() || (type&~0x4du) || ch>3 || ev || end>1 || glob>1 || (gen&~2u) ||
      (txPosted && e!=mirror[EvCh]) || !ownedState(EvCh,1) || !expect(1,ctx[EvCh],e)) return false;
  unsigned states[2]={t,r}, bad=0;
  for (unsigned i=0; i<2; ++i) {
    if (states[i]==(mirror[i]|0xf00000)) bad |= 1u<<i;
    else if (states[i]!=mirror[i]) return false;
    if (!expect(1,ctx[i],states[i])) return false;
  }
  if (!Stream::ready() || !expect(1,Global,glob) || !expect(1,General,gen) ||
      !expect(1,ErrorLog,log) || !expect(1,ChSrc,ch) || !expect(1,EvSrc,0) ||
      !expect(1,EndSrc,end)) return false;
  if (glob && (!write(GlobalAck,glob) || !expect(1,Global,0))) return false;
  if (gen && (!write(GeneralAck,gen) || !expect(1,General,0))) return false;
  if (log && (!expect(1,ErrorLog,log) || !set(ErrorLog,0))) return false;
  if (ch && (!write(ChAck,ch) || !expect(1,ChSrc,0))) return false;
  if (!controls()) return false;
  errorMask=bad;
  return true;
}

// Linux GPI termination is the primary abort. Only consider a direct
// M_CMD_CTRL after BOTH data channels returned to ALLOCATED and no
// GPI command is pending. Never drive CS, issue a new GO or reset a
// shared DMA FSM. Do not assume an IRQ will survive GSI consumption.
static bool masterInactive(bool &inactive) {
  unsigned st;
  if (!Spi4::get(Status,st) || (st&0x1000)) return false;
  inactive=!(st&1);
  return true;
}
static bool stopMaster() {
  bool idle;
  if (!masterInactive(idle)) return false;
  if (idle) return true;
  for (unsigned ctrl=4; ctrl>=2; ctrl-=2) {
    unsigned prior;
    if (!controls() || !Stream::ready() || !ownedState(TxCh,1) || !ownedState(RxCh,1) ||
        !gsiRoute() || !Spi4::expect(Firmware,0x102) || !Spi4::expect(Slave,0,1) ||
        !Spi4::get(Control,prior) || (prior && !(ctrl==2 && prior==4)) ||
        !masterInactive(idle)) return false;
    if (idle) return true;
    note("pong-touch: issue SE4 %s off=604 value=%08x\n",ctrl==4 ? "CANCEL" : "ABORT",ctrl);
    if (!Spi4::write(Control,ctrl)) return false;
    uint64_t start=nowMs();
    for (unsigned i=0; i<200 && nowMs()-start<10; ++i) {
      if (!masterInactive(idle)) return false;
      if (idle) return true;
      IODelay(5);
    }
  }
  return block("SE4 active after abort");
}

static bool recoverSE() {
  if (!draining || !dataPosted || running || pending || allocated!=7 ||
      (stoppedMask|errorMask)!=3 || !gsiRoute() || !stopMaster()) return false;
  bool idle=false;
  uint64_t start=nowMs();
  for (unsigned i=0; i<400 && nowMs()-start<20; ++i) {
    unsigned st, dbg;
    if (!Spi4::get(Status,st) || !Spi4::get(DmaDebug,dbg)) return false;
    if (!(st&0x1003) && !(dbg&0xff3)) { idle=true; break; }
    IODelay(5);
  }
  if (!idle || !gsiRoute() || !Spi4::expect(Control,0) || !Spi4::expect(SecondaryControl,0))
    return block("SE4 not quiet");
  return acknowledgeSE(true) && quiet();
}
