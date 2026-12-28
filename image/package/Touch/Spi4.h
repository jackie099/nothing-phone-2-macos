// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside PongTouch. Pong stock DT spi@990000, gcc-sm8450.c,
// geni-se.h and values read on the phone. Only the AP SE4 register window.
// No firmware aperture or TLMM pad inspection. GPI has its own windows.
namespace Spi4 {
enum Reg : unsigned {
  Output = 0x024, Cgc = 0x028, Status = 0x040, Serial = 0x048, IfDisable = 0x064,
  Firmware = 0x068, ClockSel = 0x07c, Phase = 0x224, Loop = 0x22c,
  Polarity = 0x230, Invert = 0x24c, Select = 0x250, Gran = 0x254,
  DmaMode = 0x258, Config = 0x25c, TxPack = 0x260, TxPack1 = 0x264,
  WordLen = 0x268, TxLen = 0x26c, RxLen = 0x270, Delay = 0x278,
  RxPack = 0x284, RxPack1 = 0x288, Slave = 0x2bc,
  Command = 0x600, Control = 0x604, Irq = 0x610, Enable = 0x614,
  CmdError = 0x624, FwError = 0x628, Clear = 0x618, SecondaryControl = 0x634, SecondaryIrq = 0x640, SecondaryEnable = 0x644,
  Tx = 0x700, Rx = 0x780, TxStatus = 0x800, RxStatus = 0x804,
  TxWater = 0x80c, RxWater = 0x810, RxRfr = 0x814,
  SecondaryClear = 0x648, TxDmaIrq = 0xc40, TxDmaClear = 0xc44,
  RxDmaIrq = 0xd40, RxDmaClear = 0xd44, Gsi = 0xe18, IrqOut = 0xe1c,
  DmaIfRO = 0xe20, TxParam = 0xe24, RxParam = 0xe28,
  DmaGeneral = 0xe30, DmaDebug = 0xe40
};
constexpr unsigned Errors = 0x33007e3e, RxCount = 0x1ffffff;
constexpr unsigned Vote = 0x62008, Engine = 0x4000, HandoffVotes = 0x400283c0;
constexpr unsigned PcieVotes = 0x3f; // PongWifi PCIe0 branch votes in the same register: ignored and preserved
static bool raised, admitted, gsiOwned, recoveringSE;
// GPI mode masks SE delivery. RX_FIFO_LAST (M and S) and M_RX_IRQ
// can remain asserted after EOT and channel RESET. Neither sample nor
// acknowledge those as edges. Handoff stays strict until our first post.
static bool postedSE;
constexpr unsigned seLevel[] = {0x08000000,0x08000080,0,0};
constexpr unsigned seDone[] = {1,1,3,3};
// Recovery also permits observed M/S errors, M timestamp and IO edge
// sources enabled below, plus DMA DONE/EOT/SBE/CANCEL/COMMAND_FAILURE.
constexpr unsigned seClearMask[] = {0x03003e3e|seDone[0],Errors|0x00c00040|seDone[1],0xc007,0xc007};
static PongUsb::Map se;

// Accept only the measured clock tree. S-AHB has HWCG enabled so it can
// be halted between transactions. Never bring up the shared wrapper.
static unsigned clockRead(char id, unsigned off) {
  if (tracing && !polling) {
    if (column >= 80) { syncText("\n"); column = 0; }
    console_write_unbuffered(id);
    ++column;
    __builtin_arm_dsb(15);
  }
  return PongUsb::gcc.r(off);
}
static bool wrapper() {
  auto &g = PongUsb::gcc;
  if (halted || !g.p || clockRead('1',0x27004) || (clockRead('2',0x27008) & 0x7fffffff) != 2 ||
      clockRead('3',0x33000) != 0x4220 || clockRead('4',0x3300c) != 0x4220 ||
      clockRead('5',0x274e8) != 0x100000 || clockRead('6',0x274f8) != 0x21)
    return fault("wrapper or DFS changed");
  return true;
}
// While input runs, one proof of the clock tree covers one packet: the engine's vote is ours from acquire() to release(), and only this
// worker takes it back. Proving it anew before each of a packet's 200 register accesses took nine reads each time.
static bool vouched;
static bool powered() {
  if (vouched && !halted) return true;
  return (wrapper() && (clockRead('7',Vote) & ~PcieVotes) == (HandoffVotes | Engine) && clockRead('8',0x274dc) == 0x4220 &&
          clockRead('9',0x27500) == 1) ||
         fault("SE4 clock lost");
}
static bool acquire() {
  if (!wrapper()) return false;
  auto &g = PongUsb::gcc;
  unsigned votes = clockRead('7',Vote), branch = clockRead('8',0x274dc);
  note("pong-touch: SPI4 votes=%x se=%x\n", votes, branch);
  if ((votes & ~(Engine | PcieVotes)) != HandoffVotes || (branch & 0x7fffffff) != 0x4220)
    return block("unexpected clock handoff");
  postedSE = false;
  raised = !(votes & Engine);
  if (raised) {
    before('C',Vote,votes | Engine);
    g.w(Vote, votes | Engine);
  }
  for (unsigned i = 0; i < 200; ++i) {
    if (!wrapper() || (clockRead('7',Vote) & ~PcieVotes) != (HandoffVotes | Engine)) return block("vote refused");
    unsigned v = clockRead('8',0x274dc);
    if (v == 0x4220) {
      if (!powered()) return false;
      if (!se.open(0x00990000, 0x4000)) return unavailable("SE4 map");
      admitted = true;
      return true;
    }
    if (v != 0x80004220) break;
    IODelay(5);
  }
  return block("SE4 clock unavailable");
}
static void release() {
  admitted = false;
  if (halted || !raised || !powered()) return;
  auto &g = PongUsb::gcc;
  unsigned keep = clockRead('7',Vote) & ~Engine;
  before('C',Vote,keep);
  g.w(Vote, keep);
  if ((clockRead('7',Vote) & ~PcieVotes) != HandoffVotes) block("vote restore");
  raised = false;
}

// Every actual SE load/store (including recovery) needs the live vote.
// Only status/identity reads before the independent ownership checks.
static bool get(Reg r, unsigned &v) {
  if (!admitted || !powered() || r == Rx) return block("SE read denied");
  before('s',r);
  v = se.r(r);
  return r == Rx || v != ~0u || fault("SE register unavailable");
}
static bool expect(Reg r, unsigned want, unsigned mask = ~0u) {
  unsigned v;
  if (!get(r,v)) return false;
  if ((v & mask) == want) return true;
  note("pong-touch: SE reg=%x mask=%x want=%x got=%x\n", unsigned(r),mask,want,v);
  if ((r == Irq && (v & Errors)) || (r == SecondaryIrq && (v & 0x03003e3e)) ||
      ((r == TxDmaIrq || r == RxDmaIrq) && (v & ~3u))) return gsiOwned && unwindable ? block("SE error IRQ") : fault("SE error IRQ");
  return block("SE mismatch");
}
static bool write(Reg r, unsigned v) {
  bool gsiSetting = r == RxWater || r == RxRfr || r == Enable || r == SecondaryEnable || r == Config;
  bool done = (r==Clear && v && !(v&~seDone[1])) ||
              (r==SecondaryClear && v && !(v&~seDone[0])) ||
              ((r == TxDmaClear || r == RxDmaClear) && v && !(v & ~3u));
  bool recovery = recoveringSE && v && (
      (r==Control && (v==4 || v==2)) ||
      (r==SecondaryClear && !(v&~seClearMask[0])) ||
      (r==Clear && !(v&~seClearMask[1])) ||
      ((r==TxDmaClear || r==RxDmaClear) && !(v&~seClearMask[2])));
  if (!admitted || !gsiOwned || !(gsiSetting || done || recovery) || !powered())
    return block("SE write denied");
  before('S',r,v);
  se.w(r,v);
  return true;
}
static bool set(Reg r, unsigned v) { return write(r,v) && expect(r,v); }
static bool quiet() {
  return expect(Firmware,0x102) && expect(Slave,0,1) && expect(ClockSel,0) &&
         expect(Status,0,0x1003) && expect(Control,0) && expect(SecondaryControl,0) &&
         expect(IrqOut,0) && expect(Irq,0,postedSE ? ~seLevel[1] : ~0u) &&
         expect(SecondaryIrq,0,postedSE ? ~seLevel[0] : ~0u) &&
         expect(TxStatus,0,0xfffffff) && expect(RxStatus,0,RxCount) &&
         expect(TxDmaIrq,0) && expect(RxDmaIrq,0) && expect(DmaDebug,0,0xff3);
}
enum Mode : unsigned { Unknown, GpiOnly, Fifo, Routable };
static Mode initial;
static Mode inspect() {
  unsigned dis, dma, gsi;
  if (!quiet() || !expect(TxParam,0x20102864) || !expect(RxParam,0x20104800) ||
      !expect(Output,0x7f) || !expect(Cgc,0x7f) || !expect(DmaGeneral,15) ||
      !get(IfDisable,dis)) return Unknown;
  if (dis > 1 || (initial != Unknown && dis != unsigned(initial == GpiOnly))) {
    block("FIFO interface changed");
    return Unknown;
  }
  if (!get(DmaMode,dma)) return Unknown;
  if (dma > 1 || (dis && !dma) || (initial != Unknown && dma != unsigned(initial != Fifo))) {
    block("DMA mode changed");
    return Unknown;
  }
  if (!get(Gsi,gsi)) return Unknown;
  if (!polling) note("pong-touch: GENI fw=102 proto=1 ifdis=%x status=0 dma=%x gsi=%x irq=0\n", dis,dma,gsi);
  if (!dis && !dma && !gsi) return Fifo;
  if (dis <= 1 && dma == 1 && gsi == 15 && expect(DmaIfRO,1)) return dis ? GpiOnly : Routable;
  block("unsupported SE handoff");
  return Unknown;
}
// pmOS geni_se_init + geni_se_select_gpi_mode. Leave the firmware's
// GSI/DMA/IRQ route intact. SPI mode, pack and divide come from CONFIG0.
constexpr Reg gsiRegs[] = {RxWater,RxRfr,Enable,SecondaryEnable,Config};
constexpr unsigned NSettings = sizeof gsiRegs / sizeof gsiRegs[0];
static unsigned savedGsi[NSettings], activeGsi[NSettings], changedGsi;
static bool prepareGsi() {
  if (initial != GpiOnly || inspect() != GpiOnly || !expect(Invert,0)) return block("GSI admission");
  for (unsigned i=0; i<NSettings; ++i)
    if (!get(gsiRegs[i],savedGsi[i])) return false;
  activeGsi[0] = 13;
  activeGsi[1] = 14;
  activeGsi[2] = (savedGsi[2] | 0x33c0007e) & ~0x4c000001u;
  activeGsi[3] = savedGsi[3] | 0x03003e3e;
  activeGsi[4] = savedGsi[4] & ~2u; // no CS_TOGGLE
  unsigned loop, serial, word, tx0, tx1, rx0, rx1, cs, phase, polarity;
  if (!get(Loop,loop) || !get(Serial,serial) || !get(WordLen,word) ||
      !get(TxPack,tx0) || !get(TxPack1,tx1) || !get(RxPack,rx0) || !get(RxPack1,rx1) ||
      !get(Select,cs) || !get(Phase,phase) || !get(Polarity,polarity)) return false;
  note("pong-touch: SE4 inherited serial=%x loop=%x cs=%x phase=%x pol=%x word=%x pack=%x/%x %x/%x\n",
       serial,loop,cs,phase,polarity,word,tx0,tx1,rx0,rx1);
  if (loop&3) return block("SE4 loopback enabled");
  note("pong-touch: SE4 M/S/CFG %x/%x/%x -> %x/%x/%x GSI=f DMA=1 IRQ=0\n",
       savedGsi[2],savedGsi[3],savedGsi[4],activeGsi[2],activeGsi[3],activeGsi[4]);
  gsiOwned = true;
  for (unsigned i=0; i<NSettings; ++i) {
    if (!expect(gsiRegs[i],savedGsi[i])) return false;
    if (savedGsi[i] == activeGsi[i]) continue;
    changedGsi |= 1u<<i;
    if (!set(gsiRegs[i],activeGsi[i])) return false;
  }
  return inspect() == GpiOnly;
}
static bool verifyGsi() {
  // A single untrusted sample must not strand all five settings.
  // A second, complete, read-only inspection must still prove idle.
  return inspect() == GpiOnly || (!halted && inspect() == GpiOnly);
}
static bool restoreGsi() {
  if (!gsiOwned) return true;
  if (!verifyGsi()) return block("GSI restore");
  for (unsigned i=NSettings; i-- && !halted;) {
    if (!(changedGsi & (1u<<i))) continue;
    unsigned v;
    if (!get(gsiRegs[i],v)) return false;
    if (v != activeGsi[i]) {
      if (v != savedGsi[i]) block("GSI ownership changed");
      if (!get(gsiRegs[i],v)) return false;
    }
    if (v != savedGsi[i]) {
      if (v != activeGsi[i]) { block("GSI ownership changed"); continue; }
      if (!write(gsiRegs[i],savedGsi[i])) continue;
      if (!expect(gsiRegs[i],savedGsi[i]) && (halted || !expect(gsiRegs[i],savedGsi[i]))) continue;
    }
    changedGsi &= ~(1u<<i);
  }
  gsiOwned = changedGsi != 0;
  return !gsiOwned && verifyGsi();
}
#include "Gpi.h"

} // namespace Spi4
