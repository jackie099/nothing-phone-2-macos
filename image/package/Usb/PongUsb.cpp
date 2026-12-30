/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Pong (Nothing Phone (2), SM8475) live USB debug console.
 *
 * Adapted from UniXNU-pong 3b0cf3e drivers/PongUsb/PongUsbDevice.h (BSD-2-Clause-Patent, see LICENSE): its DWC3
 * device-mode CDC ACM function, control-request handling and endpoint/TRB programming. Left out: the iOS usbmux and
 * iPhone descriptors, the GPL eUSB2/NXP repeater bring-up (PongUsbPhy.h), RPMh votes, the battery-manager cable
 * session and the UEFI handoff record.
 *
 * What this board does instead:
 *  - Retains the firmware PHY and selects UTMI as PIPE in QSCRATCH (Linux dwc3-qcom.c). Touches the controller only
 *    when GCC shows its power domain and every clock the register interface needs running (an MMIO load on a gated
 *    controller is not bounded).
 *  - DMA: 64 KiB physically contiguous kernel memory with explicit cache maintenance (as the UFS root transport; no
 *    second, non-cacheable alias of managed pages), behind an exact SMMU stream match for SID 0 (dwc3 iommus =
 *    <&apps_smmu 0x0 0x0>) in a bypass context bank, planned and configured with the UFS transport's SmmuTakeover.h
 *    (which refuses masked/conflicting mappings). CPU-written and device-written data never share a cache line.
 *  - VBUS: no PMIC driver; the session-valid override (dwc3-qcom vbus_override) is set once: the phone was booted
 *    with `fastboot boot` over this cable.
 *  - Log source: validated copies of pong-ramlog.patch's Android ramoops copies (0x85200000, "PNG2" ring, XOR-masked bytes).
 *  - Commands: help, status, replay, keepalive, run (only with pong-run=1), "reset now" (PSCI warm reset) and
 *    "reboot fastboot" (PongSpmi below).
 *
 * pong-usb=<mode>: 0/absent off; 1 select UTMI, observe, reset at +300 s; 2 guarded takeover, reset if no attach by +255 s.
 */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <kern/thread.h>
#include <kern/task.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <libkern/libkern.h>
#include <string.h>
#include "Dwc3Registers.h"
#include "PongNet.h"
#include "Ncm16.h"
#include "../Adsp/PongUsbIrq.h"
#include "../Adsp/PongUsbRole.h"
#include <IOKit/IOWorkLoop.h>
#include <arm/machine_routines.h>
#include <arm/pmap_public.h>
#include <mach/vm_param.h>
#include "Host/GeniI2c.h"
#include "Host/PongUsbUcsi.h"

namespace PongTouch {
static void bootWorker();
static void checkDeadline(uint64_t);
static void beforeReset();
}
extern "C" void pong_usb_probe(void);
extern "C" void pong_usb_dump_done(unsigned mode);
extern "C" void pong_run_session(unsigned event);
extern "C" bool pong_usb_active(void);       // true as long as somebody watches, and in a desktop image always
extern "C" void pong_power_install(void);   // Sleep/PongPower.c
extern "C" bool pong_run_offer(uint32_t id, uint32_t seconds, const char *line);
// Same XNU globals used by IOKernelAllocateWithPhysicalRestrict (IOLib.cpp).
extern "C" unsigned long gPhysBase, gPhysSize;

namespace PongUsb {
#include "../Ufs/SmmuTakeover.h"

// ---- log copy ------------------------------------------------------------------------------------------------
// The RAM console ring keeps only the last ~262 KB, so later console lines overwrite the state dump of the probe before
// a reset can carry it to pstore. Every PongUSB line is also kept here (first 16 KiB) and printed again late in the
// boot (replayDump).
static char dumpLog[16384];
static unsigned dumpLogUsed;
static bool clipped, sealed;
// Keep the outcome separate even if a long list of SID matches filled the snapshot.
static const char *decision = "dump only";
static const char *failureReason;
static void plog(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void plog(const char *format, ...) {
  va_list ap;
  va_start(ap, format);
  IOLogv(format, ap);
  va_end(ap);
  if (sealed || clipped) return;
  va_start(ap, format);
  unsigned left = sizeof dumpLog - dumpLogUsed;
  int n = vsnprintf(dumpLog + dumpLogUsed, left, format, ap);
  va_end(ap);
  if (n <= 0 || unsigned(n) >= left) clipped = true;
  else dumpLogUsed += unsigned(n);
}
static void replayDump(unsigned seconds) {
  (IOLog)("PongUSB: boot dump again at +%u s (%u bytes)\n", seconds, dumpLogUsed);
  unsigned at = 0, line = 0;
  uint32_t sum = 2166136261u;
  while (at < dumpLogUsed) {
    unsigned end = at;
    while (end < dumpLogUsed && dumpLog[end] != '\n') end++;
    if (end == dumpLogUsed) { clipped = true; break; }
    for (unsigned i = at; i <= end; ++i) sum = (sum ^ uint8_t(dumpLog[i])) * 16777619u;
    (IOLog)("P3 +%u.%u %.*s\n", seconds, line++, int(end - at), dumpLog + at);
    at = end + 1;
  }
  (IOLog)("PongUSB: dump +%u lines=%u bytes=%u fnv1a=%08x clipped=%u\n",
          seconds, line, dumpLogUsed, sum, unsigned(clipped));
  (IOLog)("PongUSB: decision=%s\n", decision);
  if (failureReason) (IOLog)("PongUSB: failure=%s\n", failureReason);
}
} // namespace PongUsb
#define IOLog(...) PongUsb::plog(__VA_ARGS__)
namespace PongUsb {

// ---- MMIO windows (16 KiB XNU pages: each map covers whole pages) -------------------------------------------
struct Map {
  IOMemoryMap *map = nullptr;
  volatile uint32_t *p = nullptr;
  bool open(uint64_t pa, uint64_t bytes, IOOptionBits cache = kIOMapInhibitCache) {
    if (p) return true;
    IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(pa, bytes, kIODirectionInOut);
    map = d ? d->map(kIOMapAnywhere | cache) : nullptr;
    if (d) d->release();
    p = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
    return p != nullptr;
  }
  uint32_t r(unsigned o) {
    uint32_t v = p[o / 4];
    __asm__ volatile("dmb oshld" ::: "memory");
    return v;
  }
  // As the UFS transport's write32: Qualcomm's trap emulator (SMMU) does not decode a store from WZR, so the value is
  // always moved into a real register first. Harmless for the other blocks.
  void w(unsigned o, uint32_t v) {
    uint32_t t;
    __asm__ volatile("dsb sy\n\tmov %w0, %w1\n\tstr %w0, [%2]\n\tdsb sy"
                     : "=&r"(t) : "r"(v), "r"(p + o / 4) : "memory");
  }
};

constexpr uint64_t kGccBase = 0x100000, kGccBytes = 0xa0000;
constexpr uint64_t kCoreBase = 0xa600000, kCoreBytes = 0x10000;      // dwc3@a600000, reg 0xd93c
constexpr uint64_t kQscratchBase = 0xa6f8000, kQscratchBytes = 0x4000; // QSCRATCH at 0xa6f8800
constexpr unsigned kQs = 0x800;
constexpr uint64_t kSmmuBase = 0x15000000, kSmmuBytes = 0x100000;
constexpr uint16_t kStream = 0;                                       // apps_smmu SID of usb_1
// gcc-sm8450.c offsets
constexpr unsigned kGccUsbBcr = 0x49000, kGccUsbGdsc = 0x49004, kGccMaster = 0x49018, kGccSleep = 0x49020,
                   kGccUtmi = 0x49024, kGccPhyAux = 0x4905c, kGccCfgNocAxi = 0x49084, kGccAggreAxi = 0x49088,
                   kGccEusb3Ref = 0x9c00c, kGccUsb3Ref = 0x9c010, kGccHsPhyBcr = 0x22000, kGccUsb3PhyBcr = 0x60000,
                   kGccAhb2PhyBcr = 0x7a000;
// dwc3-qcom.c
constexpr unsigned kQsGeneralCfg = kQs + 0x08, kQsHsPhyCtrl = kQs + 0x10, kQsSsPhyCtrl = kQs + 0x30;
constexpr uint32_t kHsSession = (1u << 20) | (1u << 28), kSsSession = 1u << 24;
constexpr uint32_t kSmmuFsrFault = 0xc00001feU;

static Map gcc, core, qscratch, smmu, phy, qup;
static IOBufferMemoryDescriptor *dmaBuffer;
static volatile uint8_t *dmaVirt;
static uint64_t physical;
static unsigned smmuBank = ~0u, smmuPages, smmuSlot = ~0u;

// ---- DMA layout (every CPU-written area and every device-written area on its own 64-byte lines) --------------
// Reserve at least 256 bytes between independently owned objects, including EP0 IN and OUT.
constexpr unsigned kDmaBytes = 0x10000, kEvents = 0, kEventBytes = 0x1000, kEpTrb = 0x1000, kEpData = 0x2000,
                   kEpIn = 0x2100, kEpOut = 0x2200, kTxTrb = 0x3000, kRxTrb = 0x3100, kTxData = 0x4000,
                   kTxMax = 0x1000, kRxData = 0x5000;
constexpr unsigned kNetRxTrb = 0x3200, kNetTxTrb = 0x3300, kNotifyTrb = 0x3400, kNotifyData = 0x3500,
                   kNetRx = 0x8000, kNetTx = 0xc000;
static_assert(kNetRx + Ncm16::kBlock <= kNetTx && kNetTx + Ncm16::kBlock <= kDmaBytes, "NCM DMA");
constexpr unsigned kOut = 6, kIn = 7, kNotify = 9, kEndpoints = 10;
constexpr unsigned kAcm = (1u << 2) | (1u << 3), kData = (1u << kOut) | (1u << kIn),
                   kIntr = 1u << kNotify, kNetwork = kData | kIntr, kFunctions = kAcm | (1u << 5) | kIntr;
constexpr unsigned kTrb[kEndpoints] = {kEpTrb, kEpTrb, kRxTrb, kTxTrb, 0, 0, kNetRxTrb, kNetTxTrb, 0, kNotifyTrb};
enum Ownership { Idle, Active, Ending };
struct Transfer {
  Ownership owner;
  unsigned resource, size;
  uint64_t deadline;
};
static Transfer transfers[kEndpoints];
static bool ncm = true;
static unsigned netAlt, netSeq, notifyStep, inSize = Ncm16::kBlock, inLimit;
static Ncm16::Batch sending;
static void netDown() {
  netAlt = netSeq = notifyStep = inLimit = 0;
  inSize = Ncm16::kBlock;
  __atomic_store_n(&PongNet::net.notified, 0u, __ATOMIC_RELAXED);
  PongNet::change(PongNet::kSpeed, 0);
  pong_usbnet_ring();
}
enum Stage { Setup, Data, WaitStatus, Status, Restart };
static Stage stage;
static unsigned eventOffset, statusDep, controlBytes, packet, address;
static bool failed, configured, dtr, disabling, setupPending, statusReady;
static bool everConfigured;
static bool faultsClear(unsigned bank);
static uint8_t coding[] = {0, 0xc2, 1, 0, 0, 0, 8};
static unsigned netRate() { return packet == 512 ? PongNet::kHighRate : PongNet::kFullRate; }
enum Action { None, SetAddress, SetConfig, SetDtr, SetCoding, SetInterface, ClearHalt, NetInterface, NetControl, NetHalt, SetInputSize };
static Action action;
static unsigned argument;
static char commandLine[512];
static bool runEnabled;
static unsigned commandLength;
static bool commandDiscard, replayRequested;
static uint64_t resetAt;
static bool toFastboot; // "reboot fastboot": set the bootloader reboot reason before the reset
struct Counters { uint64_t events, resets, setups, stalls, txBytes, txTransfers, rxBytes, lost, commands; };
static Counters count;

static uint8_t device[] = {18, 1, 0, 2, 0xef, 2, 1, 64, 0xff, 0xff, 0x28, 0x01, 0, 1, 1, 2, 3, 1};
// IAD composite. Keep the original ACM control/data pair first, including
// interface numbers, union, endpoints, product, VID/PID and serial string.
static uint8_t config[] = {9, 2, 160, 0, 4, 1, 0, 0xc0, 50,
  8, 11, 0, 2, 2, 2, 1, 0,
  9, 4, 0, 0, 1, 2, 2, 1, 0, 5, 0x24, 0, 0x10, 1, 5, 0x24, 1, 0, 1, 4, 0x24, 2, 2, 5, 0x24, 6, 0, 1,
  7, 5, 0x82, 3, 16, 0, 9, 9, 4, 1, 0, 2, 10, 0, 0, 0,
  7, 5, 0x81, 2, 64, 0, 0, 7, 5, 0x01, 2, 64, 0, 0,
  8, 11, 2, 2, 2, 0x0d, 0, 4,              // IAD, CDC-NCM
  9, 4, 2, 0, 1, 2, 0x0d, 0, 4,
  5, 0x24, 0, 0x20, 1, 5, 0x24, 6, 2, 3,   // CDC 1.20 and union
  13, 0x24, 0x0f, Ncm16::kMac, 0,0,0,0, 0xea,5, 0,0, 0, // 1514, no FCS
  6, 0x24, 0x1a, 0, 1, 0x20,               // NCM 1.00, 4/8 byte input size, pass all frames
  7, 5, 0x84, 3, 16, 0, 9,
  9, 4, 3, 0, 0, 10, 0, 1, 4,
  9, 4, 3, 1, 2, 10, 0, 1, 4,
  7, 5, 0x83, 2, 64, 0, 0, 7, 5, 0x03, 2, 64, 0, 0};
static_assert(sizeof(config) == 160 && sizeof(config) <= kEpOut - kEpIn, "composite configuration");

static volatile uint8_t *bytes(unsigned offset) { return dmaVirt + offset; }
// As the UFS transport's cacheCivac / cacheInvalidate. Clean before the device reads; invalidate after it wrote.
static void dmaClean(unsigned offset, unsigned size) {
  uintptr_t end = uintptr_t(dmaVirt + offset) + size;
  for (uintptr_t at = uintptr_t(dmaVirt + offset) & ~uintptr_t(63); at < end; at += 64)
    __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static void dmaInvalidate(unsigned offset, unsigned size) {
  __asm__ volatile("dsb sy" ::: "memory");
  uintptr_t end = uintptr_t(dmaVirt + offset) + size;
  for (uintptr_t at = uintptr_t(dmaVirt + offset) & ~uintptr_t(63); at < end; at += 64)
    __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static uint32_t dmaRead32(unsigned offset) { return *reinterpret_cast<volatile uint32_t *>(dmaVirt + offset); }
static uint64_t nowMs() {
  uint64_t ns = 0;
  absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
  return ns / 1000000;
}

// ---- validated copies of pong-ramlog.patch's ramoops copies -----------------------------------------------------------
// Zone 0 = persistent_ram header (12 B: "DBGC", start, size), then 8 rings of `copy` bytes: a 32-byte header
// (magic "PNG2", index, next, used, then their complements) and `cap` data bytes, each stored as c ^ mask(ring, at).
constexpr uint32_t kPramHdr = 12, kRingHdr = 32;
constexpr uint32_t kRingCopy = ((0x200000u - kPramHdr) / 8u) & ~15u, kRingCap = kRingCopy - kRingHdr;
static uint64_t ringWritten, ringSent;   // bytes the writer produced / we sent, counted from our first sample
static uint32_t ringLastNext, ringUsed;
static uint64_t pendingEnd, pendingLost;
static bool ringStarted;
static inline uint8_t ringMask(uint32_t ring, uint32_t at) {
  uint32_t h = at * 0x9e3779b1u + ring * 0x7f4a7c15u + 0x6a09e667u;
  h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16;
  return uint8_t(h);
}
// Share the producer's permanent 0x85200000 mapping. It verifies DBGC,
// PNG2 identity and two full cursor/complement reads under its IRQ lock.
// Only this worker changes the consumer state. Never delay under the lock.
extern "C" int pong_ramlog_snapshot(uint32_t, uint32_t, volatile const uint8_t **, uint64_t *);
extern "C" uint32_t pong_ramlog_drops(void);
static volatile const uint8_t *ringData;
static uint32_t ringIndex, ringRetries, ringResyncs, ringMisses;
static uint64_t ringOrigin;
static uint8_t ringByte(uint32_t at) {
  return ringData[at] ^ ringMask(ringIndex, at);
}
static bool ringSample() {
  // Prefer ring zero. After eight misses check each remaining console
  // replica by its own index, mask and live producer count. No reset of
  // sent/pending state, even if the producer lapped us during an outage.
  for (unsigned attempt = 0; attempt < 15; ++attempt) {
    unsigned index = attempt < 8 ? 0 : attempt - 7;
    volatile const uint8_t *data = nullptr;
    uint64_t total = 0;
    int rc = pong_ramlog_snapshot(index, kRingCap, &data, &total);
    if (rc < 0) break;
    if (rc == 1 && data && (!ringStarted || total >= ringOrigin + ringWritten)) {
      ringUsed = total < kRingCap ? uint32_t(total) : kRingCap;
      if (!ringStarted) ringOrigin = total - ringUsed;
      ringWritten = total - ringOrigin;
      ringLastNext = uint32_t(total % kRingCap);
      if (index != ringIndex) ++ringResyncs;
      ringData = data;
      ringIndex = index;
      ringStarted = true;
      return true;
    }
    ++ringRetries;
    if (attempt < 14) IODelay(4);
  }
  ++ringMisses;
  return false;
}
// One sample gives up after about 60 us. While the system starts, a writer can hold the log's lock for longer than that, and one unlucky
// moment must not cost this boot its console: ask again for up to two seconds.
static bool ringWait() {
  for (unsigned i = 0; i < 2000; ++i) {
    if (ringSample()) return true;
    IOSleep(1);
  }
  return false;
}
static void ringStats() {
  IOLog("PongUSB: PNG2 copy=%u retries=%u resyncs=%u misses=%u drops=%u\n",
        ringIndex, ringRetries, ringResyncs, ringMisses, pong_ramlog_drops());
}

// ---- controller primitives (as the reference driver) --------------------------------------------------------
static bool wait(unsigned reg, uint32_t mask, uint32_t value, unsigned ms) {
  for (unsigned i = 0; i < ms; i++) {
    if ((core.r(reg) & mask) == value) return true;
    IOSleep(1);
  }
  return (core.r(reg) & mask) == value;
}
static bool fail(const char *reason) {
  if (!failed) {
    failureReason = reason; // Static strings, also available after the boot dump was sealed.
    IOLog("PongUSB: %s\n", reason);
  }
  failed = true;
  resetAt = 0;
  return false;
}
static void issue(unsigned ep, unsigned command, uint32_t p0 = 0, uint32_t p1 = 0) {
  core.w(DWC3_DEPCMDPAR0(ep), p0); core.w(DWC3_DEPCMDPAR1(ep), p1); core.w(DWC3_DEPCMDPAR2(ep), 0);
  core.w(DWC3_DEPCMD(ep), command | DWC3_DEPCMD_CMDACT);
}
static bool cmd(unsigned ep, unsigned command, uint32_t p0 = 0, uint32_t p1 = 0) {
  if (failed) return false;
  issue(ep, command, p0, p1);
  uint32_t v = 0;
  for (unsigned i = 0; i < 1000; i++) {
    v = core.r(DWC3_DEPCMD(ep));
    if (!(v & DWC3_DEPCMD_CMDACT)) {
      if (DWC3_DEPCMD_STATUS(v)) break;
      if (command == DWC3_DEPCMD_STARTTRANSFER) {
        transfers[ep].resource = (v >> 16) & 0x7f;
        if (ep && !transfers[ep].resource) return fail("missing START resource index");
      }
      return true;
    }
    IODelay(1);
  }
  IOLog("PongUSB: ep=%u command=%x %s reg=%x\n", ep, command,
        v & DWC3_DEPCMD_CMDACT ? "timeout" : "rejected", v);
  return fail("endpoint command failure");
}
static bool transfer(unsigned ep, unsigned trb, unsigned buffer, unsigned size, unsigned type) {
  if (failed) return false;
  if (ep >= kEndpoints || !kTrb[ep] || kTrb[ep] != trb || transfers[ep].owner != Idle || (ep < 2 && transfers[ep ^ 1].owner != Idle))
    return fail("TRB still owned");
  transfers[ep] = {Active, 0, size, 0}; // Even a START timeout keeps this storage pinned.
  auto t = reinterpret_cast<volatile uint32_t *>(bytes(trb));
  // DWC3 TRB BPL/BPH and STARTTRANSFER PAR0/PAR1 use opposite word order.
  uint64_t dataAddr = physical + buffer, trbAddr = physical + trb;
  t[0] = uint32_t(dataAddr); t[1] = uint32_t(dataAddr >> 32); t[2] = size;
  t[3] = type | DWC3_TRB_CTRL_LST | DWC3_TRB_CTRL_IOC | DWC3_TRB_CTRL_HWO;
  if (size) dmaClean(buffer, size);
  dmaClean(trb, 16);
  return cmd(ep, DWC3_DEPCMD_STARTTRANSFER, uint32_t(trbAddr >> 32), uint32_t(trbAddr));
}
// Never spin on END. Only EPCmdCmplt for this endpoint and command can return ownership.
static void endTransfer(unsigned ep) {
  Transfer &x = transfers[ep];
  if (failed || x.owner != Active) return;
  x.owner = Ending;
  x.deadline = nowMs() + 250;
  issue(ep, DWC3_DEPCMD_ENDTRANSFER | DWC3_DEPCMD_CMDIOC | DWC3_DEPCMD_PARAM(x.resource) |
            (ep >= 2 ? DWC3_DEPCMD_FORCERM : 0));
}
static bool endpoint(unsigned ep, unsigned type, unsigned maxPacket) {
  unsigned p0 = DWC3_DEPCFG_EP_TYPE(type) | DWC3_DEPCFG_MAX_PACKET_SIZE(maxPacket);
  if (ep & 1) p0 |= DWC3_DEPCFG_FIFO_NUMBER(ep >> 1);
  unsigned p1 = DWC3_DEPCFG_EP_NUMBER(ep) | DWC3_DEPCFG_XFER_COMPLETE_EN;
  if (ep < 2) p1 |= DWC3_DEPCFG_XFER_NOT_READY_EN;
  if (ep == 5 || ep == kNotify) p1 |= DWC3_DEPCFG_BINTERVAL_M1(8); // bInterval = 9
  return cmd(ep, DWC3_DEPCMD_SETEPCONFIG, p0, p1) && cmd(ep, DWC3_DEPCMD_SETTRANSFRESOURCE, 1);
}

static void closeSession() {
  pong_run_session(0);
  dtr = false;
  resetAt = commandLength = 0;
  commandDiscard = replayRequested = false;
}
static void deviceAddress(unsigned value) {
  core.w(DWC3_DCFG, (core.r(DWC3_DCFG) & ~DWC3_DCFG_DEVADDR_MASK) | DWC3_DCFG_DEVADDR(value));
}
static void armSetup() {
  stage = Setup;
  action = None;
  statusReady = setupPending = false;
  transfer(0, kEpTrb, kEpData, 8, DWC3_TRBCTL_CONTROL_SETUP);
}
static void stallControl() {
  count.stalls++;
  if (cmd(0, DWC3_DEPCMD_SETSTALL)) armSetup();
}
static void controlData(unsigned ep, unsigned length) {
  stage = Data;
  transfer(ep, kEpTrb, ep ? kEpIn : kEpOut, ep ? length : 64, DWC3_TRBCTL_CONTROL_DATA);
}
static bool initControl() {
  if (!cmd(0, DWC3_DEPCMD_DEPSTARTCFG) || !endpoint(0, 0, 64) || !endpoint(1, 0, 64)) return false;
  core.w(DWC3_DALEPENA, 3);
  armSetup();
  return !failed;
}
static bool idle(unsigned mask) {
  for (unsigned ep = 2; ep < kEndpoints; ++ep)
    if ((mask & (1u << ep)) && transfers[ep].owner != Idle) return false;
  return true;
}
static void retire(unsigned mask) {
  for (unsigned ep = 2; ep < kEndpoints; ++ep)
    if (mask & (1u << ep)) endTransfer(ep);
}
static void busLost() {
  closeSession();
  netDown();
  configured = false;
  disabling = true;
  address = packet = 0;
  deviceAddress(0);
  // Leave an armed SETUP (resource zero) alone. Otherwise retire the shared
  // TRB before STALL + SETUP, then allow non-control ENDs.
  if (stage != Setup) {
    stage = Restart;
    action = None;
    endTransfer(0);
    endTransfer(1);
  }
}

// Called after each event. Bulk ENDs need a posted SETUP or a delayed
// status handshake. Keep consuming events while waiting for their IOC.
static void progress() {
  if (stage == Restart) {
    if (transfers[0].owner != Idle || transfers[1].owner != Idle) return;
    if (action == SetAddress) deviceAddress(address);
    stallControl();
    if (failed) return;
  }
  // A broken DTR-off handshake can reach SETUP without a status phase.
  if (stage == Setup && !dtr) retire(disabling ? kAcm | kNetwork : kAcm);
  bool stopForStatus = action == SetInterface || action == ClearHalt || (action == SetDtr && !argument);
  unsigned stopNet = action == NetInterface ? kNetwork : action == NetControl ? kIntr :
                     action == NetHalt ? 1u << argument : 0;
  if (stage == WaitStatus && statusReady && !setupPending)
    retire(disabling ? kAcm | kNetwork : stopForStatus ? kAcm : stopNet);
  if (disabling && idle(kAcm | kNetwork)) {
    core.w(DWC3_DALEPENA, core.r(DWC3_DALEPENA) & ~(kFunctions | kData));
    disabling = false;
  }
  if (stage != WaitStatus || !statusReady) return;
  if (setupPending) { stallControl(); return; }
  if (action == SetAddress) {
    deviceAddress(argument);
  } else if (action == SetConfig) {
    if (disabling) return;
    if (argument) {
      if (!cmd(0, DWC3_DEPCMD_DEPSTARTCFG | DWC3_DEPCMD_PARAM(2u)) ||
          !endpoint(2, 2, packet) || !endpoint(3, 2, packet) || !endpoint(5, 3, 16) ||
          (ncm && (!endpoint(kOut, 2, packet) || !endpoint(kIn, 2, packet) || !endpoint(kNotify, 3, 16)))) return;
      core.w(DWC3_DALEPENA, core.r(DWC3_DALEPENA) | (ncm ? kFunctions : (kFunctions & ~kIntr)));
    }
  } else if (stopForStatus) {
    if (!idle(kAcm)) return;
    if (action == ClearHalt && !cmd(argument, DWC3_DEPCMD_CLEARSTALL)) return;
    if (action == SetInterface && !argument && !cmd(5, DWC3_DEPCMD_CLEARSTALL)) return;
    if (action == SetInterface && argument &&
        (!cmd(2, DWC3_DEPCMD_CLEARSTALL) || !cmd(3, DWC3_DEPCMD_CLEARSTALL))) return;
  } else if (stopNet) {
    if (!idle(stopNet)) return;
    if (action == NetHalt && !cmd(argument, DWC3_DEPCMD_CLEARSTALL)) return;
    if (action == NetControl && !cmd(kNotify, DWC3_DEPCMD_CLEARSTALL)) return;
    if (action == NetInterface && netAlt &&
        (!cmd(kOut, DWC3_DEPCMD_CLEARSTALL) || !cmd(kIn, DWC3_DEPCMD_CLEARSTALL))) return;
  }
  stage = Status;
  transfer(statusDep, kEpTrb, kEpData, 0, controlBytes ? DWC3_TRBCTL_CONTROL_STATUS3 : DWC3_TRBCTL_CONTROL_STATUS2);
}

// ---- descriptors and control requests ----------------------------------------------------------------------
static unsigned configuration(volatile uint8_t *out, bool other = false) {
  unsigned length = ncm ? sizeof(config) : 75; // ACM, both interfaces and IAD
  uint8_t copy[sizeof(config)];
  memcpy(copy, config, length);
  if (!ncm) { copy[2] = 75; copy[4] = 2; }
  if (other) copy[1] = 7;
  for (unsigned n = 9; n + 2 <= length && copy[n] >= 2; n += copy[n])
    if (copy[n + 1] == 5 && copy[n] >= 7 && (copy[n + 3] & 3) == 2) {
      unsigned p = other ? (packet == 512 ? 64 : 512) : packet;
      copy[n + 4] = uint8_t(p); copy[n + 5] = uint8_t(p >> 8);
    }
  for (unsigned i = 0; i < length; i++) out[i] = copy[i];
  return length;
}
static unsigned stringDescriptor(unsigned index, volatile uint8_t *out) {
  if (!index) { out[0] = 4; out[1] = 3; out[2] = 9; out[3] = 4; return 4; }
  const char *value = index == 1 ? "UniXNU Pong" : index == 2 ? "Pong XNU console" : index == 3 ? "PONG-SM8475" :
                      index == 4 ? "PONG" : index == Ncm16::kMac ? "02504F4E4731" : "";
  unsigned length = unsigned(strlen(value));
  out[0] = uint8_t(2 + 2 * length); out[1] = 3;
  for (unsigned i = 0; i < length; i++) { out[2 + 2 * i] = uint8_t(value[i]); out[3 + 2 * i] = 0; }
  return out[0];
}
static void copyOut(volatile uint8_t *out, const uint8_t *in, unsigned length) {
  for (unsigned i = 0; i < length; i++) out[i] = in[i];
}
static void setup() {
  count.setups++;
  dmaInvalidate(kEpData, 8);
  auto in = bytes(kEpData);
  unsigned type = in[0], request = in[1], value = unsigned(in[2]) | (unsigned(in[3]) << 8);
  unsigned index = unsigned(in[4]) | (unsigned(in[5]) << 8);
  controlBytes = unsigned(in[6]) | (unsigned(in[7]) << 8);
  statusDep = (type & 0x80) ? 0 : 1;
  stage = WaitStatus;
  if (!packet) { stallControl(); return; }
  bool iface = configured && index < (ncm ? 4u : 2u);
  bool pipe = configured && (index == 1 || index == 0x81 || index == 0x82);
  bool netPipe = ncm && configured && (index == 0x84 || (netAlt && (index == 3 || index == 0x83)));
  unsigned length = 0;
  auto out = bytes(kEpIn);
  if (type == 0x80 && request == 6 && controlBytes) {
    unsigned id = value & 255;
    if ((value >> 8) != 3 && (index || id)) { stallControl(); return; }
    switch (value >> 8) {
      case 1: copyOut(out, device, sizeof(device)); length = sizeof(device); break;
      case 2: length = configuration(out); break;
      case 7: length = configuration(out, true); break;
      case 3:
        if ((!ncm && id > 3) || id > Ncm16::kMac || (index && (!id || index != 0x409))) { stallControl(); return; }
        length = stringDescriptor(id, out); break;
      case 6: {
        const uint8_t q[] = {10, 6, 0, 2, device[4], device[5], device[6], 64, 1, 0};
        copyOut(out, q, sizeof q); length = sizeof q; break;
      }
      default: stallControl(); return;
    }
  } else if (!type && request == 5 && !index && !controlBytes && value < 128 && !configured) {
    action = SetAddress; argument = value;
  } else if (type == 2 && request == 1 && !value && !controlBytes && netPipe) {
    action = NetHalt; argument = ((index & 15) << 1) | (index >> 7);
  } else if (type == 2 && request == 1 && !value && !controlBytes && pipe) {
    action = ClearHalt; argument = ((index & 15) << 1) | (index >> 7);
    commandLength = 0; commandDiscard = true;
  } else if (!type && request == 9 && !index && !controlBytes && value <= 1 && address) {
    // Also reset resources and toggles for configuration 1 -> 1.
    closeSession();
    netDown();
    configured = false;
    disabling = true;
    action = SetConfig; argument = value;
  } else if (type == 0x80 && request == 8 && !value && !index && controlBytes == 1 && address) {
    out[0] = configured; length = 1;
  } else if (!request && !value && controlBytes == 2 && address &&
             ((type == 0x80 && !index) || (type == 0x81 && iface) ||
              (type == 0x82 && (pipe || netPipe || !index || index == 0x80)))) {
    out[0] = type == 0x80 ? 1 : 0; out[1] = 0; length = 2;
  } else if (type == 0xa1 && request == 0x21 && configured && !index && !value && controlBytes == 7) {
    copyOut(out, coding, sizeof coding); length = sizeof coding;
  } else if (type == 0x21 && request == 0x20 && configured && !index && !value && controlBytes == 7) {
    action = SetCoding; controlData(0, 7); return;
  } else if (type == 0x21 && request == 0x22 && configured && !index && !controlBytes && value <= 3) {
    action = SetDtr; argument = value & 1;
    if (!argument) closeSession();
  } else if (type == 0x21 && request == 0x23 && configured && !index && !controlBytes) {
    return; // SEND_BREAK has no effect on this virtual port.
  } else if (ncm && configured && index == 2 && (type == 0xa1 || type == 0x21)) {
    __atomic_fetch_add(&PongNet::net.requests, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&PongNet::net.lastRequest, request, __ATOMIC_RELAXED);
    if (type == 0xa1 && !value && request == 0x80 && controlBytes) {
      copyOut(out, Ncm16::params, sizeof Ncm16::params); length = sizeof Ncm16::params;
    } else if (type == 0xa1 && !value && request == 0x85 && controlBytes) {
      Ncm16::put32(out, inSize); Ncm16::put16(out+4, inLimit); Ncm16::put16(out+6, 0);
      length = 8;
    } else if (type == 0x21 && !value && request == 0x86 && (controlBytes == 4 || controlBytes == 8)) {
      action = SetInputSize; controlData(0, controlBytes); return;
    } else if (type == 0xa1 && !value && controlBytes == 2 &&
               (request == 0x83 || request == 0x87 || request == 0x89)) {
      Ncm16::put16(out, request == 0x87 ? PongNet::kMaxFrame : 0); length = 2;
    } else if (type == 0x21 && !controlBytes &&
               ((request == 0x43 && value <= 31) || ((request == 0x84 || request == 0x8a) && !value))) {
      return; // Pass-all filter, NTB16, CRC off. No optional modes advertised.
    } else { stallControl(); return; }
  } else if (type == 1 && request == 11 && !controlBytes && iface && index >= 2 && value <= index - 2) {
    action = index == 3 ? NetInterface : NetControl; argument = value;
  } else if (type == 1 && request == 11 && !controlBytes && !value && iface) {
    action = SetInterface; argument = index;
    if (commandLength) commandDiscard = true;
    commandLength = 0; resetAt = 0;
  } else if (type == 0x81 && request == 10 && controlBytes == 1 && !value && iface) {
    out[0] = index == 3 ? uint8_t(netAlt) : 0; length = 1;
  } else {
    stallControl(); return;
  }
  if (length) controlData(1, length > controlBytes ? controlBytes : length);
}

// ---- commands ----------------------------------------------------------------------------------------------
static void status() {
  bool ok = ringSample();
  ringStats();
  uint32_t gfsr = smmu.r(0x48), fsr = smmu.r((smmuPages + smmuBank) * 4096 + 0x58);
  IOLog("PongUSB status: up %llu ms speed=%s cfg=%d dtr=%d dsts=%x events=%llu resets=%llu setups=%llu stalls=%llu "
        "tx=%llu/%llu rx=%llu lost=%llu cmds=%llu ring=%s next=%u used=%u backlog=%llu smmu slot=%u bank=%u gfsr=%x fsr=%x\n",
        nowMs(), packet == 512 ? "high" : "full", configured, dtr, core.r(DWC3_DSTS), count.events, count.resets,
        count.setups, count.stalls, count.txBytes, count.txTransfers, count.rxBytes, count.lost, count.commands,
        ok ? "ok" : "unstable", ringLastNext, ringUsed, ringWritten - ringSent, smmuSlot, smmuBank, gfsr, fsr);
}
static void run(const char *line) {
  if (!runEnabled) { IOLog("pong-run: disabled\n"); return; }
  static uint32_t id;
  uint32_t seconds = 60;
  while (*line == ' ') ++line;
  if (!strncmp(line, "-t", 2) && (!line[2] || line[2] == ' ')) {
    line += 2;
    while (*line == ' ') ++line;
    seconds = 0;
    while (*line >= '0' && *line <= '9' && seconds <= 300)
      seconds = 10 * seconds + unsigned(*line++ - '0');
    if (*line != ' ' || !seconds || seconds > 300) { IOLog("pong-run: expected -t 1..300\n"); return; }
    while (*line == ' ') ++line;
  }
  if (!*line) { IOLog("pong-run: usage: run [-t seconds] command\n"); return; }
  uint32_t next = id == ~0u ? 1 : id + 1;
  if (!pong_run_offer(next, seconds, line)) { IOLog("pong-run: busy\n"); return; }
  id = next;
  IOLog("pong-run: queued %u timeout=%u\n", id, seconds);
}
static void command(const char *line) {
  if (!configured || !dtr || disabling) return;
  count.commands++;
  static uint64_t window;
  static unsigned replies;
  uint64_t now = nowMs();
  if (now - window >= 1000) { window = now; replies = 0; }
  if (replies >= 16) return;
  ++replies;
  pong_run_session(2);
  if (!strcmp(line, "help"))
    IOLog("PongUSB commands: help | status | replay | reset now | keepalive | run [-t 1..300] command (pong-run=1)\n");
  else if (!strcmp(line, "keepalive")) IOLog("PongUSB: keepalive 120 s\n");
  else if (!strcmp(line, "run") || !strncmp(line, "run ", 4)) run(line + 3);
  else if (!strcmp(line, "status")) status();
  else if (!strcmp(line, "replay")) { replayRequested = true; IOLog("PongUSB: replaying the RAM log ring\n"); }
  else if (!strcmp(line, "reset now")) { if (!resetAt) resetAt = now + 200; IOLog("PongUSB: reset now requested over USB\n"); }
  else if (!strcmp(line, "reboot fastboot") || !strcmp(line, "reboot bootloader")) {
    if (!resetAt) { resetAt = now + 200; toFastboot = true; }
    IOLog("PongUSB: reboot to fastboot requested over USB (PMIC SDAM2 reboot reason, then PSCI SYSTEM_RESET)\n");
  }
  else if (!strncmp(line, "reboot", 6))
    IOLog("PongUSB: '%s' is not supported; use 'reboot fastboot' or 'reset now'\n", line);
  else IOLog("PongUSB: unknown command '%s' (try help)\n", line);
}
static void input(const volatile uint8_t *data, unsigned size) {
  count.rxBytes += size;
  for (unsigned n = 0; n < size; n++) {
    unsigned c = data[n];
    if (c == '\r' || c == '\n') {
      if (commandLength && !commandDiscard) { commandLine[commandLength] = 0; command(commandLine); }
      commandLength = 0; commandDiscard = false;
    } else if (c < 32 || c > 126 || commandLength >= sizeof(commandLine) - 1) commandDiscard = true;
    else if (!commandDiscard) commandLine[commandLength++] = char(c);
  }
}

// ---- events ------------------------------------------------------------------------------------------------
static bool sessionValid() {
  uint32_t hs = qscratch.r(kQsHsPhyCtrl), ss = qscratch.r(kQsSsPhyCtrl);
  return hs != ~0u && ss != ~0u && (hs & kHsSession) == kHsSession && (ss & kSsSession) == kSsSession;
}
#include "TouchRecord.h"
#include "UsbBank.h"
static_assert(sizeof TouchRecord::record < kTxMax);
static uint64_t touchFastUntil;
static void uncertainTx() {
  TouchRecord::finish(false);
  IOLog("PongUSB: TX delivery uncertain (%u bytes), log cursor unchanged\n", transfers[3].size);
}
static void controlComplete(unsigned ep, unsigned residual, unsigned status) {
  if (stage == Setup && !ep && !status && !residual) {
    setup();
  } else if (stage == Data && ep != statusDep) {
    stage = WaitStatus;
    // Do not consume an aborted OUT. Restart at the status handshake.
    if (status == DWC3_TRBSTS_SETUP_PENDING) { setupPending = true; return; }
    if (status || residual != (ep ? 0 : 64 - controlBytes)) { stallControl(); return; }
    if (!ep) dmaInvalidate(kEpOut, controlBytes);
    if (action == SetInputSize) {
      if (dmaRead32(kEpOut) < 2048 || dmaRead32(kEpOut) > Ncm16::kBlock) { stallControl(); return; }
    }
  } else if (stage == Status && ep == statusDep && !residual) {
    if (status == DWC3_TRBSTS_SETUP_PENDING) {
      if (action == SetAddress) deviceAddress(address);
      if (action == SetConfig) disabling = true;
    } else if (status) {
      fail("invalid EP0 status TRB"); return;
    } else if (action == SetAddress) address = argument;
    else if (action == SetConfig) {
      configured = argument != 0;
      // Latch only a completed SET_CONFIGURATION(1). Opening the tty and
      // DTR are separate host decisions. A later disconnect cannot undo it.
      if (configured && !everConfigured) {
        everConfigured = true;
        decision = "CDC attached";
        IOLog("PongUSB: CDC attached (SET_CONFIGURATION 1 complete)\n");
      }
    } else if (action == SetInputSize) {
      inSize = dmaRead32(kEpOut);
      inLimit = controlBytes == 8 ? Ncm16::get16(bytes(kEpOut + 4)) : 0;
    } else if (action == NetInterface) {
      // No new resource allocation on SET_INTERFACE. Change only NCM
      // endpoints, after all END IOCs and a successful EP0 status.
      if (argument) {
        core.w(DWC3_DALEPENA, core.r(DWC3_DALEPENA) | kData);
        netAlt = 1;
        notifyStep = 1;
        __atomic_store_n(&PongNet::net.notified, 0u, __ATOMIC_RELAXED);
        PongNet::change(PongNet::kSpeed, netRate());
        pong_usbnet_ring();
      } else {
        core.w(DWC3_DALEPENA, core.r(DWC3_DALEPENA) & ~kData);
        netDown();
      }
    } else if (action == SetDtr) {
      dtr = argument != 0;
      if (dtr) pong_run_session(1);
    } else if (action == SetCoding) {
      for (unsigned i = 0; i < sizeof coding; ++i) coding[i] = bytes(kEpOut)[i];
    }
    armSetup();
  } else fail("unexpected EP0 completion");
}
static void notReady(unsigned ep, unsigned phase) {
  if (stage == Restart || stage == Setup) return;
  if (phase == DEPEVT_STATUS_CONTROL_STATUS && ep == statusDep) {
    if (stage == WaitStatus) { statusReady = true; return; }
    if (stage == Status) return;
  }
  if (phase == DEPEVT_STATUS_CONTROL_DATA && stage == Data && ep != statusDep) return;
  // Unexpected direction/phase. Never stall over a live control TRB.
  if (action == SetConfig) disabling = true;
  if (action == SetDtr) closeSession();
  stage = Restart;
  endTransfer(0);
  endTransfer(1);
}
static void epEvent(uint32_t event) {
  unsigned ep = (event >> 1) & 31, kind = (event >> 6) & 15, st = (event >> 12) & 15;
  if (kind == DWC3_DEPEVT_XFERNOTREADY) {
    if (ep < 2) notReady(ep, st & 3);
    return;
  }
  if (ep >= kEndpoints || !kTrb[ep]) { fail("unexpected endpoint"); return; }
  Transfer &x = transfers[ep];
  if (kind == DWC3_DEPEVT_EPCMDCMPLT) {
    uint32_t reg = core.r(DWC3_DEPCMD(ep));
    if (x.owner != Ending || DWC3_DEPEVT_CMD(event) != DWC3_DEPCMD_ENDTRANSFER || st ||
        (reg & DWC3_DEPCMD_CMDACT) || DWC3_DEPCMD_STATUS(reg)) {
      fail("unmatched or failed END completion"); return;
    }
    if (ep == 3) uncertainTx();
    if (ep == kIn) { PongNet::add(PongNet::net.txErrors, sending.frames); sending = {}; }
    x.owner = Idle;
    return;
  }
  if (kind != DWC3_DEPEVT_XFERCOMPLETE || x.owner == Idle || (st & DEPEVT_STATUS_BUSERR)) {
    fail("unexpected endpoint event or DMA bus error"); return;
  }
  if (x.owner == Ending) return; // A racing XferComplete cannot release a pending END.
  unsigned trb = kTrb[ep];
  dmaInvalidate(trb, 16);
  uint32_t size = dmaRead32(trb + 8);
  unsigned residual = size & DWC3_TRB_SIZE_MASK, status = DWC3_TRB_SIZE_TRBSTS(size);
  if ((dmaRead32(trb + 12) & DWC3_TRB_CTRL_HWO) || residual > x.size ||
      (status && !(ep < 2 && status == DWC3_TRBSTS_SETUP_PENDING))) {
    fail("invalid completed TRB"); return;
  }
  if (ep == 3) {
    if (residual || (st & DEPEVT_STATUS_SHORT)) { fail("short TX completion"); return; }
    if (TouchRecord::finish(true)) {
      touchFastUntil = nowMs() + 20;
    } else {
      ringSent = pendingEnd;
      count.lost += pendingLost;
    }
    count.txBytes += x.size;
    ++count.txTransfers;
  }
  x.owner = Idle;
  if (ep == kNotify) {
    if (residual || (st & DEPEVT_STATUS_SHORT)) { PongNet::add(PongNet::net.txErrors); return; }
    if (netAlt) {
      __atomic_store_n(&PongNet::net.notified, notifyStep, __ATOMIC_RELAXED);
      notifyStep = notifyStep == 1 ? 2 : 0;
    }
  } else if (ep == kIn) {
    if (residual || (st & DEPEVT_STATUS_SHORT)) PongNet::add(PongNet::net.txErrors, sending.frames);
    else {
      PongNet::add(PongNet::net.txFrames, sending.frames);
      PongNet::add(PongNet::net.txBytes, sending.bytes);
    }
    sending = {};
  } else if (ep == kOut && netAlt && configured && !disabling && x.size > residual) {
    dmaInvalidate(kNetRx, x.size - residual);
    __atomic_fetch_add(&PongNet::net.receivedBlocks, 1u, __ATOMIC_RELAXED);
    if (!Ncm16::receive(bytes(kNetRx), x.size - residual)) {
      __atomic_fetch_add(&PongNet::net.badBlocks, 1u, __ATOMIC_RELAXED);
      PongNet::add(PongNet::net.rxErrors);
    }
    pong_usbnet_frame();
  } else if (ep < 2) controlComplete(ep, residual, status);
  else if (ep == 2 && configured && dtr && !disabling && action != SetInterface && action != ClearHalt) {
    if (!sessionValid()) { fail("session override lost on RX"); return; }
    dmaInvalidate(kRxData, x.size);
    input(bytes(kRxData), x.size - residual);
  }
}
static void deviceEvent(uint32_t event) {
  if ((event >> 1) & 0x7f) { fail("unknown event format"); return; }
  switch ((event >> 8) & 15) {
    case DWC3_DEV_EVENT_DISCONNECT: busLost(); break;
    case DWC3_DEV_EVENT_RESET: ++count.resets; busLost(); break;
    case DWC3_DEV_EVENT_CONNECT_DONE: {
      unsigned speed = DWC3_DSTS_CONNECTSPD(core.r(DWC3_DSTS));
      if (speed > 1 || configured) { fail("unexpected CONNECT_DONE or unsupported speed"); return; }
      packet = speed ? 64 : 512;
      break;
    }
    case DWC3_DEV_EVENT_LINK_STATUS: break;
    case DWC3_DEV_EVENT_OVERFLOW: fail("event overflow"); break;
    case DWC3_DEV_EVENT_ERRATIC: fail("erratic controller error"); break;
    default: fail("unexpected device event"); break;
  }
}
static bool events() {
  unsigned n = core.r(DWC3_GEVNTCOUNT(0)) & 0xffff;
  if ((n & 3) || n >= kEventBytes) { fail("invalid or full event ring"); return false; }
  if (!n) return false;
  pong_usbirq_event();
  if (!faultsClear(smmuBank)) return true;
  dmaInvalidate(kEvents, kEventBytes);
  for (unsigned done = 0; done < n && !failed; done += 4) {
    uint32_t event = dmaRead32(kEvents + eventOffset);
    eventOffset = (eventOffset + 4) & (kEventBytes - 1);
    ++count.events;
    if (event & 1) deviceEvent(event);
    else epEvent(event);
    if (!failed) progress();
  }
  core.w(DWC3_GEVNTCOUNT(0), n); // Discard the rest of this batch on fatal.
  return true;
}

// One pending cursor, including any overwrite notice or requested rewind.
// Even on replay, only a verified completion changes ringSent.
static bool again; // The log was busy. Nobody rings for that, so look again soon.
static void console() {
  if (failed || !configured || !dtr || disabling || stage != Setup) return;
  if (transfers[2].owner == Idle && !transfer(2, kRxTrb, kRxData, packet, DWC3_TRBCTL_NORMAL)) return;
  if (transfers[3].owner != Idle) return;
  // One priority record, independent of replay and the RAM-ring cursor.
  if (unsigned n = TouchRecord::take(bytes(kTxData),packet)) {
    transfer(3,kTxTrb,kTxData,n,DWC3_TRBCTL_NORMAL);
    return;
  }
  // The next line in the log rings from here on, and this sample sees all before it.
  if (pong_usbirq_sleeps()) pong_ramlog_want();
  if (!ringSample()) { again = true; return; }
  const unsigned copy = ringIndex;
  uint64_t oldest = ringWritten - ringUsed;
  uint64_t first = replayRequested || ringSent < oldest ? oldest : ringSent;
  if (first == ringWritten) return;
  pendingLost = oldest > ringSent ? oldest - ringSent : 0;
  unsigned length = 0;
  auto target = bytes(kTxData);
  if (pendingLost) {
    char note[80];
    snprintf(note, sizeof note, "\n[pong-usb: %llu log bytes lost]\n", pendingLost);
    for (const char *s = note; *s; ++s) target[length++] = uint8_t(*s);
  }
  unsigned at = unsigned((ringLastNext + kRingCap - (ringWritten - first)) % kRingCap);
  uint64_t end = first;
  while (length < kTxMax - 1 && end < ringWritten) {
    target[length++] = ringByte(at);
    at = at + 1 == kRingCap ? 0 : at + 1;
    ++end;
  }
  if (!(length % packet)) { --length; --end; }
  __asm__ volatile("dmb oshld" ::: "memory");
  if (!ringSample() || copy != ringIndex || first < ringWritten - ringUsed) { again = true; return; } // Overwritten while copying. Retry.
  pendingEnd = end;
  replayRequested = false;
  transfer(3, kTxTrb, kTxData, length, DWC3_TRBCTL_NORMAL);
}

// One outstanding transfer per pipe. Always service ACM first. A
// backlogged or unopened network pipe cannot stall either serial pipe.
static void network() {
  if (!ncm || failed || !configured || disabling || !netAlt || stage != Setup || resetAt) return;
  if (transfers[kOut].owner == Idle &&
      !transfer(kOut, kNetRxTrb, kNetRx, Ncm16::kBlock, DWC3_TRBCTL_NORMAL)) return;
  if (notifyStep && transfers[kNotify].owner == Idle) {
    // NCM 1.0 specifies speed first, then NETWORK_CONNECTION(1).
    bool speed = notifyStep == 1;
    auto p = bytes(kNotifyData);
    p[0] = 0xa1; p[1] = speed ? 0x2a : 0;
    Ncm16::put16(p+2, speed ? 0 : 1); Ncm16::put16(p+4, 2);
    Ncm16::put16(p+6, speed ? 8 : 0);
    Ncm16::put32(p+8, netRate()); Ncm16::put32(p+12, netRate());
    if (!transfer(kNotify, kNotifyTrb, kNotifyData, speed ? 16 : 8, DWC3_TRBCTL_NORMAL)) return;
  }
  if (transfers[kIn].owner != Idle) return;
  unsigned length = Ncm16::transmit(bytes(kNetTx), inSize, inLimit, packet, netSeq, sending);
  if (!length && pong_usbirq_want_frames())
    length = Ncm16::transmit(bytes(kNetTx), inSize, inLimit, packet, netSeq, sending);
  if (length && transfer(kIn, kNetTxTrb, kNetTx, length, DWC3_TRBCTL_NORMAL)) ++netSeq;
}

// ---- state dump (read-only) --------------------------------------------------------------------------------
static bool cbcrOn(uint32_t v) { return (v & 1) && !(v & 0x80000000u); }
// Voted/HWCG branches (cfg_noc/aggre axi) may read CLK_OFF while idle when hardware gating is enabled (bit 1).
static bool votedOn(uint32_t v) { return v != ~0u && (v & 1) && (!(v & 0x80000000u) || (v & 2)); }
static bool powered;
static void dumpGcc() {
  uint32_t gdsc = gcc.r(kGccUsbGdsc), master = gcc.r(kGccMaster), sleep = gcc.r(kGccSleep), utmi = gcc.r(kGccUtmi),
           cfg = gcc.r(kGccCfgNocAxi), aggre = gcc.r(kGccAggreAxi),
           eref = gcc.r(kGccEusb3Ref), xoref = gcc.r(kGccUsb3Ref);
  IOLog("PongUSB: GCC usb bcr=%x gdsc=%x master=%x sleep=%x utmi=%x aux=%x cfgnoc=%x aggre=%x eusb3ref=%x usb3ref=%x "
        "hsphy-bcr=%x usb3phy-bcr=%x ahb2phy-bcr=%x\n",
        gcc.r(kGccUsbBcr), gdsc, master, sleep, utmi, gcc.r(kGccPhyAux), cfg, aggre, eref,
        xoref, gcc.r(kGccHsPhyBcr), gcc.r(kGccUsb3PhyBcr), gcc.r(kGccAhb2PhyBcr));
  // Both the stock PHY's and the mainline wrapper's references have to run.
  powered = (gdsc >> 31) && gdsc != ~0u && !(gdsc & 1) && cbcrOn(master) && cbcrOn(utmi) &&
            cbcrOn(sleep) && cbcrOn(eref) && cbcrOn(xoref) && votedOn(cfg) && votedOn(aggre) &&
            !(gcc.r(kGccUsbBcr) & 1) && !(gcc.r(kGccHsPhyBcr) & 1) && !(gcc.r(kGccAhb2PhyBcr) & 1);
}
// sm8475-nothing-pong.dts: HS only, qcom,select-utmi-as-pipe-clk.
// dwc3-qcom.c dwc3_qcom_select_utmi_clk: posted RMW, 100..1000 us, RMW,
// 100..1000 us, release disable. Accept only the state the firmware leaves (4) or the final one.
constexpr uint32_t kPipeDis = 1u << 8, kPipeSel = (1u << 0) | (1u << 3);
static bool selectUtmi() {
  uint32_t general = qscratch.r(kQsGeneralCfg);
  uint32_t hs = qscratch.r(kQsHsPhyCtrl), ss = qscratch.r(kQsSsPhyCtrl);
  IOLog("PongUSB: firmware qscratch general=%x hsphy=%x ssphy=%x\n", general, hs, ss);
  if ((general != 4 && general != (4 | kPipeSel)) || hs == ~0u || ss == ~0u) return false;
  if (general == 4) {
    qscratch.w(kQsGeneralCfg, general | kPipeDis);
    uint32_t gated = qscratch.r(kQsGeneralCfg);
    IODelay(200);
    uint32_t v = qscratch.r(kQsGeneralCfg);
    bool first = gated == (general | kPipeDis) && v == gated;
    if (first) qscratch.w(kQsGeneralCfg, v | kPipeSel);
    uint32_t selected = qscratch.r(kQsGeneralCfg);
    IODelay(200);
    v = qscratch.r(kQsGeneralCfg);
    // Release our disable even on a failed selection. Never replay an absent bus read.
    if (v != ~0u && (v & kPipeDis)) qscratch.w(kQsGeneralCfg, v & ~kPipeDis);
    uint32_t final = qscratch.r(kQsGeneralCfg);
    IOLog("PongUSB: UTMI gated=%x selected=%x released=%x delay-us=200\n", gated, selected, final);
    if (!first || selected != (gated | kPipeSel) || v != selected || final != (general | kPipeSel)) return false;
  } else {
    IOLog("PongUSB: UTMI already selected\n");
  }
  return qscratch.r(kQsGeneralCfg) == (4 | kPipeSel);
}
static bool canDumpCore() {
  if (!selectUtmi()) {
    IOLog("PongUSB: UTMI as PIPE clock unconfirmed, skipping DWC3\n");
    return false;
  }
  uint32_t id = core.r(DWC3_GSNPSID);
  IOLog("PongUSB: firmware GSNPSID=%x\n", id);
  if ((id & 0xffff0000u) != DWC3_GSNPSID_DWC_USB31_3331) return false;
  IOLog("PongUSB: DWC31 version=%x type=%x awidth=%u\n",
        core.r(DWC3_VER_NUMBER), core.r(DWC3_VER_TYPE), core.r(DWC3_GHWPARAMS0) >> 24);
  return true;
}
static void dumpCore(const char *when) {
  IOLog("PongUSB: %s id=%x gctl=%x gsts=%x guctl=%x gusb2phy=%x gusb3pipe=%x dcfg=%x dctl=%x devten=%x dsts=%x "
        "dalepena=%x evadr=%x:%x evsiz=%x evcnt=%x hw0=%x hw1=%x hw3=%x hw6=%x\n",
        when, core.r(DWC3_GSNPSID), core.r(DWC3_GCTL), core.r(DWC3_GSTS), core.r(DWC3_GUCTL),
        core.r(DWC3_GUSB2PHYCFG(0)), core.r(DWC3_GUSB3PIPECTL(0)), core.r(DWC3_DCFG), core.r(DWC3_DCTL),
        core.r(DWC3_DEVTEN), core.r(DWC3_DSTS), core.r(DWC3_DALEPENA), core.r(DWC3_GEVNTADRHI(0)),
        core.r(DWC3_GEVNTADRLO(0)), core.r(DWC3_GEVNTSIZ(0)), core.r(DWC3_GEVNTCOUNT(0)), core.r(DWC3_GHWPARAMS0),
        core.r(DWC3_GHWPARAMS1), core.r(DWC3_GHWPARAMS3), core.r(DWC3_GHWPARAMS6));
  IOLog("PongUSB: %s qscratch general=%x hsphy=%x ssphy=%x\n", when, qscratch.r(kQsGeneralCfg),
        qscratch.r(kQsHsPhyCtrl), qscratch.r(kQsSsPhyCtrl));
}
// xHCI state when the firmware left host mode (capability length in byte 0).
static bool hostHalted(bool log) {
  unsigned op = core.r(0) & 0xff;
  if (op < 0x20 || (op & 3)) return false;
  uint32_t usbcmd = core.r(op), usbsts = core.r(op + 4);
  if (log) IOLog("PongUSB: host mode caplength=%x usbcmd=%x usbsts=%x\n", op, usbcmd, usbsts);
  return !(usbcmd & 1) && (usbsts & 1);
}
// Supplement ring zero with every implemented event buffer and an activity
// bitmap for implemented endpoints. No W1C, queue drain or role change.
static void dumpQueues() {
  unsigned hw3 = core.r(DWC3_GHWPARAMS3), eps = (hw3 >> 12) & 63, ins = (hw3 >> 18) & 31;
  unsigned rings = (core.r(DWC3_GHWPARAMS1) >> 15) & 63;
  if (!rings || rings > 32 || ins > eps || ins > 16 || eps - ins > 16) {
    IOLog("PongUSB: invalid queue geometry rings=%u eps=%u in=%u\n", rings, eps, ins);
    return;
  }
  for (unsigned i = 0; i < rings; ++i)
    IOLog("PongUSB: ring %u hi=%x lo=%x size=%x count=%x\n", i,
          core.r(DWC3_GEVNTADRHI(i)), core.r(DWC3_GEVNTADRLO(i)), core.r(DWC3_GEVNTSIZ(i)), core.r(DWC3_GEVNTCOUNT(i)));
  unsigned active = 0;
  for (unsigned i = 0; i < 32; ++i)
    if (i / 2 < ((i & 1) ? ins : eps - ins) && (core.r(DWC3_DEPCMD(i)) & DWC3_DEPCMD_CMDACT))
      active |= 1u << i;
  IOLog("PongUSB: role prtcap=%x curmod=%x dgcmd=%x epactive=%x\n",
        DWC3_GCTL_PRTCAP(core.r(DWC3_GCTL)), core.r(DWC3_GSTS) & 3, core.r(DWC3_DGCMD), active);
}
static void dumpSmmu() {
  uint32_t id0 = smmu.r(0x20), id1 = smmu.r(0x24), id2 = smmu.r(0x28), cr0 = smmu.r(0);
  unsigned groups = id0 & 255;
  IOLog("PongUSB: SMMU cr0=%x id0=%x id1=%x id2=%x gfsr=%x\n", cr0, id0, id1, id2, smmu.r(0x48));
  if (groups > 120 || !(id0 & (1u << 27)) || (cr0 & 8)) return;
  for (unsigned i = 0; i < groups; i++) {
    uint32_t smr = smmu.r(0x800 + 4 * i);
    if (!(smr & 0x80000000u)) continue;
    uint32_t mask = (smr >> 16) & 0x7fff;
    if (((smr ^ kStream) & 0xffff & ~mask) == 0)
      IOLog("PongUSB: SMMU slot %u matches SID %x: smr=%x s2cr=%x\n", i, kStream, smr, smmu.r(0xc00 + 4 * i));
  }
}

// Linux phy-snps-eusb2.c, sm8475.dtsi: +0x3000 into a 16 KiB page.
// The PHY shares L5B and L10C with the active root UFS. Do not change votes.
extern "C" bool pong_qup5_lock(void);      // Lights/PongLights.c
extern "C" void pong_qup5_unlock(void);
#include "RepeaterProbe.h"
static bool dumpPhy() {
  if ((gcc.r(kGccHsPhyBcr) & 1) || (gcc.r(kGccAhb2PhyBcr) & 1) || !cbcrOn(gcc.r(kGccEusb3Ref)) ||
      !phy.open(0x088e0000, 0x4000)) return false;
  unsigned utmi = phy.r(0x303c), por = phy.r(0x3050), common = phy.r(0x3054), ctrl = phy.r(0x3064);
  unsigned fb = phy.r(0x305c), div = phy.r(0x3060), test = phy.r(0x3098), fsel = phy.r(0x30b8);
  IOLog("PongUSB: eUSB2 utmi=%x por=%x common=%x ctrl=%x fb=%x div=%x cfg=%x test=%x fsel=%x apb=%x\n",
        utmi, por, common, ctrl, fb, div, phy.r(0x3094), test, fsel, phy.r(0x3134));
  return (utmi & 0x19) == 1 && !(por & 2) && (common & 0x7f) == 0xb && !(ctrl & 8) &&
         (fb & 255) == 0x90 && (div & 255) == 1 && !(test & 0x40) && fsel != ~0u && (fsel & 1);
}

// ---- shared read-only preflight, mode 2 takeover -------------------------------------------------------------
static bool refuse(const char *why) {
  IOLog("PongUSB: takeover refused: %s\n", why);
  return false;
}

static bool queuesIdle() {
  unsigned rings = (core.r(DWC3_GHWPARAMS1) >> 15) & 63;
  if (!rings || rings > 32) return refuse("invalid event buffer count");
  for (unsigned i = 0; i < rings; ++i)
    if ((core.r(DWC3_GEVNTSIZ(i)) & 0x7fffffff) || core.r(DWC3_GEVNTCOUNT(i)))
      return refuse("firmware event buffer armed or pending");
  unsigned hw3 = core.r(DWC3_GHWPARAMS3), eps = (hw3 >> 12) & 63, ins = (hw3 >> 18) & 31;
  if (ins < 5 || ins > 16 || eps < ins + 4 || eps - ins > 16 || !(hw3 & 4))
    return refuse("invalid HS UTMI or endpoint capabilities");
  for (unsigned i = 0; i < 32; ++i)
    if ((i / 2 < ((i & 1) ? ins : eps - ins)) && (core.r(DWC3_DEPCMD(i)) & DWC3_DEPCMD_CMDACT))
      return refuse("endpoint command in flight");
  return true;
}
// Firmware handoff policy. No attempt to stop firmware, drain its events or switch roles.
static bool takeoverAllowed() {
  if ((core.r(DWC3_GSNPSID) & 0xffff0000u) != DWC3_GSNPSID_DWC_USB31_3331)
    return refuse("DWC31 family changed");
  uint32_t gctl = core.r(DWC3_GCTL), gsts = core.r(DWC3_GSTS);
  if (DWC3_GCTL_PRTCAP(gctl) != DWC3_GCTL_PRTCAP_DEVICE || (gsts & 3))
    return refuse("requires device role in both GCTL and GSTS");
  if ((gctl & (DWC3_GCTL_CORESOFTRESET | DWC3_GCTL_GBLHIBERNATIONEN)) || (gsts & 0x7f0))
    return refuse("global reset, hibernation, bus error or interrupt pending");
  unsigned hw0 = core.r(DWC3_GHWPARAMS0), mode = hw0 & 3, version = core.r(DWC3_VER_NUMBER);
  if ((hw0 >> 24) != 64) return refuse("requires GHWPARAMS0.AWIDTH=64");
  if ((mode != 0 && mode != 2) || !version || version == ~0u || core.r(DWC3_VER_TYPE) == ~0u)
    return refuse("invalid DWC31 version or device capability");
  if (qscratch.r(kQsGeneralCfg) != (4 | kPipeSel) || qscratch.r(kQsHsPhyCtrl) == ~0u || qscratch.r(kQsSsPhyCtrl) == ~0u ||
      (core.r(DWC3_GUSB2PHYCFG(0)) & (DWC3_GUSB2PHYCFG_PHYSOFTRST | DWC3_GUSB2PHYCFG_ULPI_UTMI)))
    return refuse("invalid QSCRATCH or UTMI state");
  if (core.r(DWC3_DCTL) & (DWC3_DCTL_RUN_STOP | DWC3_DCTL_CSFTRST | DWC3_DCTL_LSFTRST | DWC3_DCTL_TSTCTRL |
                           DWC3_DCTL_CRS_CSS | DWC3_DCTL_KEEP_CONNECT | DWC3_DCTL_ULSTCHNGREQ))
    return refuse("device running, connected, in test or transitioning");
  constexpr unsigned idle = DWC3_DSTS_DEVCTRLHLT | DWC3_DSTS_COREIDLE;
  if ((core.r(DWC3_DSTS) & (idle | DWC3_DSTS_DCNRD | (3u << 24))) != idle)
    return refuse("DSTS not halted, idle and ready");
  if (core.r(DWC3_DEVTEN) || core.r(DWC3_DALEPENA) || (core.r(DWC3_DGCMD) & DWC3_DEPCMD_CMDACT))
    return refuse("device events, endpoints or generic command active");
  return queuesIdle();
}
static bool allocateDma() {
  // Same wired, unremapped buffer as Ufs/PongTransport.inc. planUfsSmmu
  // checks the entire physical span against IDR2 IAS/OAS/UBS before use.
  dmaBuffer = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
      IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone),
      kDmaBytes, 4096);
  if (!dmaBuffer) return refuse("no contiguous DMA allocation");
  IOByteCount contiguous = 0;
  physical = dmaBuffer->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  void *cached = dmaBuffer->getBytesNoCopy();
  IOLog("PongUSB: DMA phys=%llx contiguous=%llu need=%u\n", physical, (unsigned long long)contiguous, kDmaBytes);
  if (!physical || (physical & 4095) || contiguous < kDmaBytes || !cached ||
      physical > UINT64_MAX - kDmaBytes) return refuse("invalid contiguous DMA span");
  dmaVirt = static_cast<volatile uint8_t *>(cached);
  bzero(cached, kDmaBytes);
  dmaClean(0, kDmaBytes);
  return true;
}

static bool faultsClear(unsigned bank) {
  unsigned cb = (smmuPages + bank) * 4096;
  unsigned global = smmu.r(0x48), fsr = smmu.r(cb + 0x58);
  if (!global && !(fsr & kSmmuFsrFault)) return true;
  IOLog("PongUSB: SMMU global gfsr=%x syn=%x/%x/%x bank=%u fsr=%x far=%x:%x syn=%x/%x\n", global,
        smmu.r(0x50), smmu.r(0x54), smmu.r(0x58), bank, fsr, smmu.r(cb + 0x64), smmu.r(cb + 0x60),
        smmu.r(cb + 0x68), smmu.r(cb + 0x6c));
  return fail("SMMU fault (left latched)");
}
// Root UFS has already installed one exact SID e0, VA64 bypass. No other
// mapper runs concurrently on this board. Identify it from live readback.
static bool ufsMapping(unsigned groups, unsigned banks, unsigned &slot, unsigned &bank) {
  unsigned matches = 0;
  for (unsigned i = 0; i < groups; ++i) {
    uint32_t smr = smmu.r(0x800 + 4 * i);
    if (!(smr >> 31) || ((smr ^ 0xe0) & 0xffff & ~((smr >> 16) & 0x7fff))) continue;
    if (smr != 0x800000e0u || ++matches > 1) return false;
    slot = i;
    bank = smmu.r(0xc00 + 4 * i);
  }
  return matches == 1 && bank < banks && smmu.r(0x1000 + 4 * bank) == 0x10000 &&
         smmu.r(0x1800 + 4 * bank) == 1 && smmu.r((smmuPages + bank) * 4096) == 0;
}
static bool takeSmmu(bool install) {
  auto read = [](unsigned o) { return smmu.r(o); };
  unsigned id0 = read(0x20), id1 = read(0x24), groups = id0 & 255, banks = id1 & 255, cr0 = read(0);
  if (id0 != 0x4c017e71 || id1 != 0x6000004b || read(0x28) != 0x5111)
    return refuse("unsupported raw SMMU geometry");
  if (!(id0 & (1u << 27)) || (cr0 & 9)) return refuse("need legacy stream matching with CLIENTPD clear");
  UfsSmmuPlan plan = planUfsSmmu(kStream, physical, kDmaBytes, read, 78, 120);
  IOLog("PongUSB: SMMU plan SID %x slot=%u firmware-bank=%u bank=%u action=%s error=%s\n", kStream, plan.slot,
        plan.previousBank, plan.bank, plan.migrate ? "migrate" : plan.reuse ? "reuse" : "install",
        plan.error ? plan.error : "none");
  if (plan.error) return refuse(plan.error);
  if ((plan.migrate || plan.reuse) && (plan.smr != 0x80000000u || plan.s2cr != plan.previousBank))
    return refuse("unexpected USB stream attributes");
  smmuPages = plan.pages; smmuBank = plan.bank; smmuSlot = plan.slot;
  unsigned slot = 0, bank = 0;
  if (!ufsMapping(groups, banks, slot, bank) || slot == smmuSlot || bank == smmuBank || bank == plan.previousBank)
    return refuse("UFS mapping missing, invalid or shared with USB");
  if (!faultsClear(smmuBank) || (plan.migrate && !faultsClear(plan.previousBank))) return false;
  if (!install) return true; // No stream, context bank or controller writes for the dump.
  if (!takeoverAllowed()) return false; // Recheck after allocation and planning, just before the first write.
  const char *error = configureUfsSmmu(plan, kStream, read, [](unsigned o, uint32_t v) { smmu.w(o, v); });
  bool clean = faultsClear(smmuBank);
  unsigned newSlot = 0, newBank = 0;
  if (!ufsMapping(groups, banks, newSlot, newBank) || slot != newSlot || bank != newBank || read(0) != cr0)
    return fail("UFS mapping or SMMU control changed");
  if (error) return fail(error);
  if (clean) IOLog("PongUSB: SID 0 exact slot=%u bank=%u VA64=1 UFS unchanged\n", smmuSlot, smmuBank);
  return clean;
}

static void clearSuspend() {
  core.w(DWC3_GUSB2PHYCFG(0), core.r(DWC3_GUSB2PHYCFG(0)) & ~(DWC3_GUSB2PHYCFG_SUSPHY | DWC3_GUSB2PHYCFG_ENBLSLPM));
}
static void writeDctl(unsigned bits) {
  core.w(DWC3_DCTL, (core.r(DWC3_DCTL) & ~(DWC3_DCTL_ULSTCHNGREQ | DWC3_DCTL_KEEP_CONNECT |
                                          DWC3_DCTL_RUN_STOP | DWC3_DCTL_CSFTRST)) | bits);
}
static void halt() {
  pong_usbirq_close();
  netDown();
  if (sending.frames) { PongNet::add(PongNet::net.txErrors, sending.frames); sending = {}; }
  closeSession(); // A fatal link error may arrive without a DISCONNECT event.
  if (transfers[3].owner != Idle) uncertainTx();
  clearSuspend();
  writeDctl(0);
  for (unsigned i = 0; i < 250; ++i) {
    unsigned n = core.r(DWC3_GEVNTCOUNT(0)) & 0xfffc;
    if (n) core.w(DWC3_GEVNTCOUNT(0), n); // No TRB access or event dispatch.
    uint32_t dsts = core.r(DWC3_DSTS);
    if (dsts != ~0u && (dsts & DWC3_DSTS_DEVCTRLHLT) && !(core.r(DWC3_GEVNTCOUNT(0)) & 0xffff)) {
      IOLog("PongUSB: halted after failure, DMA and mapping retained\n");
      return;
    }
    IOSleep(1);
  }
  IOLog("PongUSB: halt timeout dsts=%x evcnt=%x, DMA and mapping retained\n",
        core.r(DWC3_DSTS), core.r(DWC3_GEVNTCOUNT(0)));
}
static bool startDevice() {
  core.w(DWC3_GEVNTSIZ(0), kEventBytes | (1u << 31)); // Mask interrupt before any endpoint is armed.
  if (core.r(DWC3_GEVNTSIZ(0)) != (kEventBytes | (1u << 31)) || core.r(DWC3_GEVNTCOUNT(0)))
    return fail("event buffer not masked and empty");
  bool initialized = initControl();
  if (!faultsClear(smmuBank) || !initialized) return false;
  core.w(DWC3_DEVTEN, 0xf | (1u << DWC3_DEV_EVENT_ERRATIC) | (1u << DWC3_DEV_EVENT_OVERFLOW));
  core.w(DWC3_GCTL, core.r(DWC3_GCTL) | DWC3_GCTL_DSBLCLKGTNG);
  qscratch.w(kQsSsPhyCtrl, qscratch.r(kQsSsPhyCtrl) | kSsSession);
  qscratch.w(kQsHsPhyCtrl, qscratch.r(kQsHsPhyCtrl) | kHsSession);
  if (!sessionValid()) return fail("QSCRATCH session overrides did not latch");
  clearSuspend();
  writeDctl(DWC3_DCTL_RUN_STOP);
  if (!wait(DWC3_DSTS, DWC3_DSTS_DEVCTRLHLT, 0, 250) || !(core.r(DWC3_DCTL) & DWC3_DCTL_RUN_STOP))
    return fail("device did not start");
  if (!faultsClear(smmuBank)) return false;
  dumpCore("running");
  return true;
}
static bool setEvents() {
  clearSuspend();
  core.w(DWC3_DCFG, core.r(DWC3_DCFG) & ~0x41f3ffu); // HS, address 0, event buffer 0, no LPM
  uint64_t eventsAddr = physical + kEvents;
  core.w(DWC3_GEVNTADRLO(0), uint32_t(eventsAddr));
  core.w(DWC3_GEVNTADRHI(0), uint32_t(eventsAddr >> 32));
  uint32_t lo = core.r(DWC3_GEVNTADRLO(0)), hi = core.r(DWC3_GEVNTADRHI(0));
  IOLog("PongUSB: event DMA readback=%x:%08x\n", hi, lo);
  return ((uint64_t(hi) << 32) | lo) == eventsAddr || fail("event DMA address readback");
}
static bool takeover() {
  if (!takeoverAllowed()) return false;
  if (!ringWait()) { ringStats(); return refuse("RAM log unmapped or header unstable"); }
  if (!dmaBuffer || !takeSmmu(true)) return false;
  writeDctl(DWC3_DCTL_CSFTRST);
  if (!wait(DWC3_DCTL, DWC3_DCTL_CSFTRST, 0, 250)) return fail("device soft reset timeout");
  IOSleep(50); // Also covers DWC31 through 1.80a. No PHY access until here.
  if (!takeoverAllowed() || !setEvents()) return false;
  if (startDevice()) return true;
  halt();
  return false;
}

// ---- "reboot fastboot": the bootloader reboot reason, as Linux's nvmem-reboot-mode writes it on pong -------------
// SPMI PMIC arbiter v7 (sm8450.dtsi spmi@c400000, EE 0), as drivers/spmi/spmi-pmic-arb.c: APID map core+0x2000+4n
// (PPID = bits 8..19), write owner cnfg+4n (bits 0..2), observer channel obsrvr+0x20*apid for reads, RW channel
// chnls+0x1000*apid for the one write; CMD +0, STATUS +8 (bit 0 done, 1 failed, 2 denied, 3 dropped), WDATA0 +0x10,
// RDATA0 +0x18; command = opcode<<27 | (addr & 0xff)<<4 | (bytes-1), EXT_WRITEL 0, EXT_READL 1. Only PPID 0x071
// (SID 0 PMK8350, peripheral 0x71 = SDAM2 at 0x7100) register 0x48 is written; bit 0 is kept.
namespace PongSpmi {
constexpr uint64_t kCore = 0x0c400000, kObsrvr = 0x0c440000, kChnls = 0x0c500000, kCnfg = 0x0c42d000;
constexpr unsigned kPpid = 0x071, kReason = 0x48;
struct Window {
  Map m; unsigned off = 0;
  bool open(uint64_t pa) { off = unsigned(pa & 0x3fff); return m.open(pa - off, 0x4000); }
  uint32_t r(unsigned o) { return m.r(off + o); }
  void w(unsigned o, uint32_t v) { m.w(off + o, v); }
};
static uint32_t done(Window &c) { // 0 = done and OK; else the error bits, or bit 31 on timeout
  for (unsigned i = 0; i < 1000; ++i) { uint32_t s = c.r(0x08); if (s & 1) return s & 0xe; IODelay(1); }
  return 0x80000000u;
}
static bool read(Window &obs, unsigned addr, uint8_t &v) {
  obs.w(0x00, (1u << 27) | ((addr & 0xff) << 4));
  uint32_t s = done(obs);
  if (s) { IOLog("PongUSB: SPMI read %02x status %x\n", addr, s); return false; }
  v = uint8_t(obs.r(0x18)); return true;
}
static bool lookup(Window &core, Window &cnfg, unsigned ppid, int &apid, unsigned &owner) {
  if (!core.open(kCore) || !cnfg.open(kCnfg)) { IOLog("PongUSB: SPMI map failed\n"); return false; }
  uint32_t ver = core.r(0x0), count = core.r(0x4) & 0x7ff;
  if (ver < 0x70000000u || ver >= 0x80000000u) { IOLog("PongUSB: SPMI arbiter %08x is not v7\n", ver); return false; }
  apid = -1; owner = 8;
  for (unsigned i = 0; i < count && 0x2000 + 4 * i < 0x3000; ++i) {
    uint32_t m = core.r(0x2000 + 4 * i);
    if (!m || ((m >> 8) & 0xfff) != ppid) continue;
    unsigned ee = cnfg.r(4 * i) & 7;
    if (apid < 0 || ee == 0) { apid = int(i); owner = ee; }
  }
  IOLog("PongUSB: SPMI arbiter %08x apids %u, PPID %03x -> apid %d write owner %u\n", ver, count, ppid, apid, owner);
  return apid >= 0;
}
static bool setRebootReason(unsigned mode) {
  Window core, cnfg, obs, rw;
  int apid=-1;
  unsigned owner=8;
  if (!lookup(core,cnfg,kPpid,apid,owner)) return false;
  if (apid < 0 || owner != 0) return false;
  if (!obs.open(kObsrvr + 0x20 * unsigned(apid)) || !rw.open(kChnls + 0x1000 * unsigned(apid))) return false;
  uint8_t type = 0, sub = 0, old = 0, back = 0;
  if (!read(obs, 0x04, type) || !read(obs, 0x05, sub) || !read(obs, kReason, old)) return false;
  const uint8_t value = uint8_t((old & 1) | (mode << 1));
  rw.w(0x10, value);
  rw.w(0x00, (0u << 27) | (kReason << 4));
  uint32_t s = done(rw);
  bool ok = !s && read(obs, kReason, back) && back == value;
  IOLog("PongUSB: SDAM2 type %02x/%02x reboot reason %02x -> %02x, status %x, read back %02x: %s\n",
        type, sub, old, value, s, back, ok ? "set" : "NOT set");
  return ok;
}
} // namespace PongSpmi
#include "Host/PongHostRole.h"
#define PONG_RTC_EPOCH 0ull // not measured: "pong-rtc: network time" prints it anew each boot
#include "Rtc.h"
// PSCI SYSTEM_RESET2 (warm, DRAM kept), then SYSTEM_RESET, as pong-ramlog.patch's pong_warm_reset.
static uint64_t psci(uint64_t fid, uint64_t a1) {
  register uint64_t x0 __asm__("x0") = fid;
  register uint64_t x1 __asm__("x1") = a1;
  register uint64_t x2 __asm__("x2") = 0;
  register uint64_t x3 __asm__("x3") = 0;
  __asm__ volatile("dsb sy\n\tsmc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) :
                   : "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
                     "memory");
  return x0;
}
static void warmReset() {
  PongTouch::beforeReset();
  if (toFastboot) {
    toFastboot = false;
    if (PongSpmi::setRebootReason(2)) {
      IOLog("PongUSB: PSCI SYSTEM_RESET into fastboot\n");
      uint64_t f = psci(0x84000009ULL, 0);
      IOLog("PongUSB: SYSTEM_RESET returned %llx\n", f);
    }
    IOLog("PongUSB: fastboot reason not set, plain reset\n");
  }
  if ((int32_t)psci(0x8400000aULL, 0xc4000012ULL) >= 0) {
    IOLog("PongUSB: PSCI SYSTEM_RESET2 warm\n");
    uint64_t r = psci(0xc4000012ULL, 0);
    IOLog("PongUSB: SYSTEM_RESET2 returned %llx\n", r);
  }
  IOLog("PongUSB: PSCI SYSTEM_RESET\n");
  uint64_t r = psci(0x84000009ULL, 0);
  IOLog("PongUSB: SYSTEM_RESET returned %llx\n", r);
}

// Late copies of the dump at fixed times after the worker starts (pong-wdt resets at 600 s after early boot).
static uint64_t dumpStart;
constexpr unsigned kAttachDeadline = 255;
// Two extra mode-2 copies before +240 s for pstore bit loss on short runs.
constexpr unsigned replayTimes[] = {210, 225, 240, kAttachDeadline, 270, 285, 300, 420, 540};
static unsigned nextReplay;
static bool lateReplay(unsigned through, bool live = false) {
  while (nextReplay < sizeof replayTimes / sizeof replayTimes[0] && replayTimes[nextReplay] <= through) {
    unsigned seconds = replayTimes[nextReplay];
    if (nowMs() - dumpStart < seconds * 1000ull) return false;
    replayDump(seconds);
    if (live) status();
    ++nextReplay;
  }
  return true;
}

// Until then the worker only polls: the start of the system is what this console is for.
constexpr uint64_t kInterruptAfterMs = 20000;
constexpr unsigned kPollMs = 2, kSleepMs = 50; // Our own deadlines are 100 ms and longer.
#include "PongUsbRest.h"
static void pollDevice() {
  IOLog("PongUSB: CDC console up: waiting for the host (VID ffff PID 0128, 'Pong XNU console')\n");
  uint64_t checkAt = 0;
  bool opened = false;
  armHost();
  while (!failed) {
    const unsigned seen = pong_usbirq_seen(); // Before looking at anything: see PongBell.h.
    uint64_t now = nowMs();
    if (hostRole(now)) { // Only with the boot argument pong_usb_host=1, see Adsp/PongUsbRole.c: the port serves a keyboard or a stick.
      if (now >= checkAt) {
        PongTouch::checkDeadline(now);
        checkAt = now + 100;
      }
      IOSleep(5);
      continue;
    }
    if (Rest::round()) {
      if (now >= checkAt) {
        PongTouch::checkDeadline(now);
        checkAt = now + 100;
      }
      IOSleep(250);
      continue;
    }
    if (failed) break;
    if (!opened && !hostArmed && now - dumpStart >= kInterruptAfterMs) {
      opened = true;
      pong_usbirq_open(core.p + DWC3_GEVNTSIZ(0) / 4, kEventBytes);
    }
    for (unsigned ep = 0; ep < kEndpoints; ++ep) {
      if (transfers[ep].owner == Ending && now >= transfers[ep].deadline) {
        IOLog("PongUSB: END timeout ep=%u resource=%u\n", ep, transfers[ep].resource);
        fail("missing EPCmdCmplt");
        break;
      }
    }
    if (failed) break;
    if (!sessionValid()) { fail("session override lost"); break; }
    if (now >= checkAt) {
      PongTouch::checkDeadline(now);
      if (!faultsClear(smmuBank)) break;
      checkAt = now + 100;
    }
    ringSample();
    again = false;
    const bool found = events();
    if (failed) break;
    // Drain pending completions before deciding. RUN_STOP and even a bus
    // reset alone are insufficient evidence of enumeration.
    if (!everConfigured && !pong_usb_active() && nowMs() - dumpStart >= kAttachDeadline * 1000ull) {
      status();
      fail("no SET_CONFIGURATION by +255 s");
      break;
    }
    lateReplay(everConfigured ? 540 : kAttachDeadline - 1, true);
    console();
    network();
    if (failed) break;
    if (resetAt && now >= resetAt && stage == Setup && !(core.r(DWC3_GEVNTCOUNT(0)) & 0xffff)) {
      resetAt = 0;
      if (configured && dtr && sessionValid() && faultsClear(smmuBank) &&
          !(core.r(DWC3_DSTS) & (DWC3_DSTS_DEVCTRLHLT | (15u << 18)))) warmReset();
    }
    if (now < touchFastUntil && !pong_usbirq_sleeps()) IODelay(50);
    else pong_usbirq_rest(seen, found, kPollMs, again ? kPollMs : kSleepMs);
  }
  halt();
}

static void worker(void *, wait_result_t) {
  dumpStart = nowMs();
  unsigned mode = 0;
  PE_parse_boot_argn("pong-usb", &mode, sizeof mode);
  unsigned eth = 0;
  if (PE_parse_boot_argn("pong-eth", &eth, sizeof eth) && eth == 2) {
    ncm = false;
    IOLog("PongUSB: ACM only, no NCM endpoints\n");
  }
  unsigned shell = 0;
  runEnabled = mode == 2 && PE_parse_boot_argn("pong-run", &shell, sizeof shell) && shell == 1;
  if (runEnabled) IOLog("PongUSB: root debug commands enabled on this USB port\n");
  if (mode == 1) nextReplay = 2; // Starts at +240 s.
  if (mode == 2) decision = "read gate refused";
  IOLog("PongUSB: mode %u: state dump%s\n", mode, mode == 2 ? ", then controller takeover if every check passes" : "");
  IOLog("PongUSB: XNU physbase=%lx physsize=%lx\n", gPhysBase, gPhysSize);
  if (!gcc.open(kGccBase, kGccBytes) || !qscratch.open(kQscratchBase, kQscratchBytes) ||
      !smmu.open(kSmmuBase, kSmmuBytes) || !core.open(kCoreBase, kCoreBytes)) {
    IOLog("PongUSB: MMIO mapping failed\n");
  } else {
    dumpSmmu();
    bool root = false;
    if (smmu.r(0x20) == 0x4c017e71 && smmu.r(0x24) == 0x6000004b &&
        smmu.r(0x28) == 0x5111 && !(smmu.r(0) & 9)) {
      unsigned slot = ~0u, bank = ~0u;
      smmuPages = 128;
      root = ufsMapping(113, 75, slot, bank);
      IOLog("PongUSB: UFS exact=%u slot=%u bank=%u\n", unsigned(root), slot, bank);
    }
    dumpGcc();
    if (!powered) {
      IOLog("PongUSB: USB power domain or clocks not running as the firmware left them: no controller access\n");
    } else if (canDumpCore()) {
      dumpCore("firmware");
      if (DWC3_GCTL_PRTCAP(core.r(DWC3_GCTL)) == DWC3_GCTL_PRTCAP_HOST) hostHalted(true);
      dumpQueues();
      bool controller = takeoverAllowed();
      IOLog("PongUSB: read-only handoff=%u (controller only)\n", unsigned(controller));
      bool phyOk = dumpPhy();
      bool nxp = dumpRepeater();
      IOLog("PongUSB: PHY ready=%u repeater-read=%u\n", unsigned(phyOk), unsigned(nxp));
      // An unavailable shared I2C bus is not evidence that firmware lost
      // the repeater. Preserve its power, reset and tuning in either case.
      if (!nxp) IOLog("PongUSB: NXP state unconfirmed, retaining firmware settings\n");
      // In the diagnostic boot reserve memory only. The buffer stays private,
      // pinned until reset. It is never bound to hardware in this mode.
      bool ram = ringWait();
      ringStats();
      bool buffer = controller && root && allocateDma();
      bool plan = buffer && takeSmmu(false);
      IOLog("PongUSB: preflight ramlog=%u dma=%u plan=%u\n", unsigned(ram), unsigned(buffer), unsigned(plan));
      if (mode == 2) {
        if (!root) refuse("root UFS bypass unavailable");
        else if (!phyOk) refuse("eUSB2 PHY not ready");
        else if (!ram) refuse("RAM log unmapped or header unstable");
        if (phyOk && ram && plan && takeover()) {
          decision = "CDC waiting for configuration";
          sealed = true;
          // The permanent GCC and SMMU maps are now available. Desktop
          // discovery runs independently of enumeration and DTR.
          PongTouch::bootWorker();
          pollDevice();
          decision = everConfigured ? "CDC stopped after attach" : "CDC failed before attach";
        } else {
          decision = failed ? "takeover failed" : "takeover refused";
        }
      }
    } else if (mode == 2) {
      refuse("QSCRATCH or GSNPSID check failed");
    }
  }
  sealed = true;
  unsigned through = mode == 1 ? 300 : everConfigured ? 540 : kAttachDeadline;
  while (!lateReplay(through)) IOSleep(1000);
  if (mode == 1 || (mode == 2 && !everConfigured && !pong_usb_active())) {
    IOLog("PongUSB: mode %u requesting warm reset after +%u s replay\n", mode, through);
    pong_usb_dump_done(mode);
  }
  thread_terminate(current_thread());
}
} // namespace PongUsb

extern "C" bool pong_usb_host_dma_mapped(uint64_t address);
extern "C" bool pong_usb_host_dma_mapped(uint64_t address) { return PongUsb::identity.mapsAddress(address); }

extern "C" void pong_usb_probe(void) {
  // Called once from IOKitBSDInit: the root is not mounted and no process runs yet.
  static unsigned dated;
  if (!__atomic_exchange_n(&dated, 1u, __ATOMIC_ACQ_REL)) {PongUsb::PongRtc::start(); pong_power_install();}
  unsigned mode = 0;
  if (!PE_parse_boot_argn("pong-usb", &mode, sizeof mode) || (mode != 1 && mode != 2)) return;
  static unsigned started;
  if (__atomic_exchange_n(&started, 1u, __ATOMIC_ACQ_REL)) return;
  thread_t thread = nullptr;
  if (kernel_thread_start(PongUsb::worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
  else IOLog("PongUSB: worker creation failed\n");
}

// Touch reuses the USB MMIO helper and its permanent GCC mapping. The
// manual controls require a live USB session. Never feed the USB probe's dump.
#undef IOLog
#include <sys/errno.h>
#include "../Touch/PongTouch.h"
#include "../Panel/Panel.h"
