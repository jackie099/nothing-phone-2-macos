/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Included in PongUsb. SM8475 Pong: i2c5 @ 994000, NXP eUSB2 at 4f,
 * sharing the bus with the type-C switch. The root2l board has no other
 * QUP5 consumer. Do not use alongside a new consumer without a bus lock.
 * GENI register facts: Linux geni-se.h and i2c-qcom-geni.c, PongPower
 * GeniI2c.h (3b0cf3e). Use an inherited idle polling FIFO only. No clock,
 * pad, packing, IRQ enable, DMA, rail, reset or repeater configuration.
 */
constexpr unsigned kMStatus = 0x610, kMClear = 0x618, kWatermark = 0x80c;
constexpr uint32_t kTxReady = 1u << 30, kDone = 1u, kErrors = 0x33007e3eu;
static bool idleBus() {
  return !(qup.r(0x40) & 0x1003) && !qup.r(0x604) && !qup.r(kMStatus) && !qup.r(0x640) &&
         !qup.r(kWatermark) && !(qup.r(0x800) & 0xfffffff) && !(qup.r(0x804) & 0x1ffffff) &&
         (qup.r(0x908) & 3) == 3 && qup.r(0x908) != ~0u;
}
static bool waitBus(unsigned flag) {
  for (unsigned i = 0; i < 500; ++i) {
    unsigned irq = qup.r(kMStatus);
    if (irq & kErrors) return false;
    if (flag == kTxReady && (irq & kDone)) return false;
    if (irq & flag) return true;
    IODelay(10);
  }
  return false;
}
static bool readNxp(unsigned reg, unsigned &value) {
  if (!idleBus()) return false;
  constexpr unsigned addr = 0x4f << 9;
  // One pointer byte, repeated START, one received byte. Never send a value.
  unsigned tx = qup.r(0x26c), rx = qup.r(0x270);
  qup.w(0x26c, 1);
  if (qup.r(0x26c) != 1) { qup.w(0x26c, tx); return false; }
  qup.w(0x600, (1u << 27) | addr | 4);
  qup.w(kWatermark, 1);
  bool ok = waitBus(kTxReady);
  if (ok) qup.w(0x700, reg);
  qup.w(kWatermark, 0);
  if (ok && waitBus(kDone)) {
    qup.w(kMClear, qup.r(kMStatus));
    qup.w(0x270, 1);
    qup.w(0x600, (2u << 27) | addr);
    ok = waitBus(kDone) && (qup.r(0x804) & 0x1ffffff) == 1;
    if (ok) value = qup.r(0x780) & 255;
  } else ok = false;
  // Never cancel a pre-existing command or reset a shared engine.
  if (!ok && (qup.r(0x40) & 1)) {
    qup.w(0x604, 4);
    for (unsigned i = 0; i < 500 && (qup.r(0x40) & 1); ++i) IODelay(10);
  }
  if (qup.r(0x40) & 0x1003) return false;
  unsigned irq = qup.r(kMStatus);
  qup.w(kMClear, irq);
  qup.w(0x26c, tx);
  qup.w(0x270, rx);
  return ok && !(irq & kErrors) && idleBus();
}
static bool qupBranch(uint32_t v) { return v != ~0u && (!(v >> 31) || (v & 2)); }
static bool dumpRepeater() {
  unsigned votes = gcc.r(0x62008), m = gcc.r(0x27004), s = gcc.r(0x27008), se = gcc.r(0x27610);
  IOLog("PongUSB: QUP5 votes=%x mahb=%x sahb=%x se=%x\n", votes, m, s, se);
  if ((votes & 0x80c0) != 0x80c0 || votes == ~0u || !qupBranch(m) || !qupBranch(s) || (se >> 31) ||
      !qup.open(0x994000, 0x4000)) return false;
  unsigned fw = qup.r(0x68), clk = qup.r(0x48), scl = qup.r(0x278), irq = qup.r(0xe1c);
  IOLog("PongUSB: GENI fw=%x clk=%x scl=%x irq=%x status=%x dma=%x gsi=%x txpack=%x rxpack=%x ios=%x\n",
        fw, clk, scl, irq, qup.r(0x40), qup.r(0x258), qup.r(0xe18), qup.r(0x260), qup.r(0x284), qup.r(0x908));
  if (((fw >> 8) & 255) != 3 || (qup.r(0x64) & 1) || !(clk & 1) || clk == ~0u ||
      !scl || scl == ~0u || (irq & 4) || qup.r(0xe18) || qup.r(0x258) || qup.r(0x254) ||
      qup.r(0x260) != 0x7f8fe || qup.r(0x264) != 0xffefe ||
      qup.r(0x284) != 0x7f8fe || qup.r(0x288) != 0xffefe || !idleBus()) {
    IOLog("PongUSB: NXP probe skipped ifdis=%x gran=%x tx1=%x rx1=%x mctrl=%x mirq=%x sirq=%x wm=%x tx=%x rx=%x\n",
          qup.r(0x64), qup.r(0x254), qup.r(0x264), qup.r(0x288), qup.r(0x604), qup.r(kMStatus),
          qup.r(0x640), qup.r(kWatermark), qup.r(0x800), qup.r(0x804));
    return false;
  }
  const unsigned regs[] = {0x13, 0x14, 0x15, 0x16, 6, 7, 8};
  unsigned values[7] = {};
  for (unsigned i = 0; i < 7; ++i) {
    if (!readNxp(regs[i], values[i])) {
      IOLog("PongUSB: NXP read failed reg=%x irq=%x status=%x\n", regs[i], qup.r(kMStatus), qup.r(0x40));
      return false;
    }
  }
  unsigned id = (values[1] << 16) | (values[2] << 8) | values[3];
  IOLog("PongUSB: NXP rev=%x id=%x r6=%x r7=%x r8=%x\n", values[0], id, values[4], values[5], values[6]);
  return id && id != 0xffffff;
}
