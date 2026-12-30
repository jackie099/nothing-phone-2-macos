// SPDX-License-Identifier: BSD-2-Clause-Patent
// The display controller (MDSS / DPU 8.1), its clock controller and the DSI link to the panel, kept over a sleep in which their power rail
// (MMCX) is off. Before the sleep the configuration words are read and all of it is switched off in order; after it the clocks, the PHY and
// its PLL, the DSI host and the DPU get them back. Values are the firmware's and our driver's own, never computed here.
//
// After GuangYiDing/OPPO-Pad-Mini-macOS-Release Opd2515DispCold.cpp and yzddmr6/onepluspad-2pro-macos Sm8750Dpu/DpuCold.h (both
// BSD-2-Clause-Patent), which do this for another chip. Blocks, offsets and the order of PHY and PLL are the SM8475's, from Linux 7.3:
// dispcc-sm8450.c, clk-alpha-pll.c (Lucid OLE), gdsc.c, dsi_phy_7nm.c (4 nm, 8450/8475), dsi_host.c, dpu_8_1_sm8450.h and dpu_hw_*.c; where
// it says "stock" from Nothing's kernel (sde_hw_*.c, cape's device tree).
//
// Every load and store is a plain ldr/str (the hypervisor emulates part of this window and accepts no other form); one that the bus refuses
// comes back as an error.
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <string.h>
#include "PongDispCold.h"

extern "C" {
int pong_touch_ld32(uintptr_t, uint32_t *);   // PongTouchIO.S, not 0: the bus refused it
int pong_touch_st32(uintptr_t, uint32_t);
int pong_panel_get(int);                      // Panel/Panel.h
bool pong_dpu_power(bool on);                 // PongDpu.h
}

namespace {

constexpr uint32_t kBase = 0x0ae00000u, kSpan = 0x110000u, kGccBase = 0x00137000u;
constexpr uint32_t kTop = 0x1000u, kVig0 = 0x5000u, kCtl0 = 0x16000u, kIntf1 = 0x36000u, kLm0 = 0x45000u, kDspp0 = 0x55000u, kPp0 = 0x6a000u,
                   kDsc = 0x81000u, kDsi = 0x94000u, kPhy = 0x94400u, kPll = 0x94900u, kVbif = 0xb0000u, kCc = 0x100000u;

// Only words a published driver reads or writes on this chip: the gaps between the blocks answer to nobody, and a read of one resets the
// phone. Of the DPU only the path in use, everything else is at rest and starts from its reset state (Linux programs it from there too):
// VIG 0 > mixer 0 > DSPP 0 > ping-pong 0 > DSC 0/1 > INTF 1, run by CTL 0. The DPU's own lengths are what Linux dumps in a crash
// (dpu_kms_mdp_snapshot(), the catalog's .len).
enum Kind : uint8_t {kCc_, kPhy_, kPll_, kDsi_, kMdss_, kTop_, kVbif_, kPipe_, kMixer_, kPlain_, kDsc_, kIntf_, kCtl_};
struct Block {const char *name; uint32_t off; uint16_t words; Kind kind;};
constexpr Block kBlocks[] = {
    // dispcc-sm8450.c: the two PLLs (clk_alpha_pll_regs[LUCID_OLE], 0 to 0x38), the clock sources (command, setting, and M, N, D of the
    // pixel clock), the branches, the power domains.
    {"pll0", kCc, 15, kCc_}, {"pll1", kCc + 0x1000u, 15, kCc_},
    {"pclk0", kCc + 0x8004u, 1, kCc_}, {"mdp", kCc + 0x800cu, 1, kCc_}, {"rot", kCc + 0x8014u, 1, kCc_}, {"lut", kCc + 0x801cu, 1, kCc_},
    {"vsync", kCc + 0x8024u, 1, kCc_}, {"byte0", kCc + 0x8028u, 2, kCc_}, {"esc0", kCc + 0x8038u, 1, kCc_}, {"ahb", kCc + 0x80a4u, 1, kCc_},
    {"pclk0src", kCc + 0x80bcu, 5, kCc_}, {"mdpsrc", kCc + 0x80ecu, 2, kCc_}, {"rotsrc", kCc + 0x8104u, 2, kCc_},
    {"vsyncsrc", kCc + 0x811cu, 2, kCc_}, {"byte0src", kCc + 0x8134u, 2, kCc_}, {"byte0div", kCc + 0x814cu, 1, kCc_},
    {"esc0src", kCc + 0x816cu, 2, kCc_}, {"ahbsrc", kCc + 0x8324u, 2, kCc_}, {"gdsc", kCc + 0x9000u, 1, kCc_}, {"mdp1", kCc + 0xa004u, 1, kCc_},
    {"rot1", kCc + 0xa00cu, 1, kCc_}, {"lut1", kCc + 0xa014u, 1, kCc_}, {"vsync1", kCc + 0xa01cu, 2, kCc_}, {"gdsc2", kCc + 0xb000u, 1, kCc_},
    {"ahbfree", kCc + 0xc004u, 3, kCc_}, {"xosrc", kCc + 0xe044u, 2, kCc_}, {"xo", kCc + 0xe05cu, 3, kCc_}, {"sleep", kCc + 0xe078u, 1, kCc_},
    {"misc", kCc + 0xf000u, 1, kCc_},
    // sm8450.dtsi: 0x200, 0x280, 0x260; dsi_pll_config_hzindep_reg() also writes the PLL's word at 0x260.
    {"phy", kPhy, 0x200 / 4, kPhy_}, {"lanes", kPhy + 0x200u, 0x280 / 4, kPhy_}, {"phypll", kPll, 0x264 / 4, kPll_},
    {"dsi", kDsi, 0x3a0 / 4, kDsi_},   // msm_dsi_host_snapshot() reads 0x400
    // msm_mdss.c: the version, UBWC_DEC_HW_VERSION, UBWC_STATIC, UBWC_CTRL_2, UBWC_PREDICTION_MODE.
    {"mdss", 0u, 1, kMdss_}, {"ubwc", 0x58u, 1, kMdss_}, {"ubwc1", 0x144u, 1, kMdss_}, {"ubwc2", 0x150u, 2, kMdss_},
    {"top", kTop, 0x380 / 4, kTop_}, {"top2", kTop + 0x3a8u, 0xec / 4, kTop_},   // dpu_kms_mdp_snapshot() leaves out what is between (DPU 8 on)
    {"vbif", kVbif, 0x5d0 / 4, kVbif_},   // up to the last word of dpu_hw_set_qos_remap(); Linux reads 0x1040
    {"vig0", kVig0, 0x32c / 4, kPipe_}, {"vig0s", kVig0 + 0xa00u, 0xa0 / 4, kPlain_}, {"vig0c", kVig0 + 0x1a00u, 0x100 / 4, kPlain_},
    {"lm0", kLm0, 0x400 / 4, kMixer_}, {"pcc0", kDspp0 + 0x1700u, 0x90 / 4, kPlain_},   // dpu_hw_dspp.c, and PongColour.h
    {"dither0", kPp0 + 0xe0u, 0x20 / 4, kPlain_},   // dpu_hw_pp_setup_dither(); this chip's ping-pong block has no other registers
    {"dsc", kDsc, 1, kDsc_}, {"dsce0", kDsc + 0x100u, 0x9c / 4, kDsc_}, {"dsce1", kDsc + 0x200u, 0x9c / 4, kDsc_},
    {"dscc0", kDsc + 0xf00u, 0x10 / 4, kDsc_}, {"dscc1", kDsc + 0xf80u, 0x10 / 4, kDsc_},
    {"intf1", kIntf1, 0x300 / 4, kIntf_}, {"ctl0", kCtl0, 0x204 / 4, kCtl_}};
constexpr unsigned kCount = sizeof kBlocks / sizeof kBlocks[0];
constexpr uint32_t totalWords() {uint32_t n = 0; for (const Block &b : kBlocks) n += b.words; return n;}
constexpr uint32_t kTotal = totalWords();

IOLock *gLock;
uintptr_t gVa, gGcc;
uint32_t *gSnap;     // the stored words
uint8_t *gBack;      // whether the rebuild wrote this one back
uint32_t gAxi[2];
enum {Runs, Off, Half};
volatile int gState;
bool gLinkDown;      // the link was under way to off: PHY and DSI host have to start anew
struct Odd {uint32_t count, off, want, got;} gWrong, gLeft;   // after the rebuild: written back but reads differently; not ours to write
uint32_t gHave, gSaves, gRebuilds, gRefused, gFails, gFailedAt;
const char *gStep = "", *gFailed = "", *gFailedStep = "";
uint64_t gSince;
char gTimes[320];
size_t gTimesUsed;

uint64_t micros(void) {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000u;
}
void step(const char *name) {   // the one before ends here
    const uint64_t now = micros();
    if (gStep[0]) gTimesUsed += scnprintf(gTimes + gTimesUsed, sizeof gTimes - gTimesUsed, " %s=%u", gStep, uint32_t(now - gSince));
    gStep = name;
    gSince = now;
}
bool fail(const char *what, uint32_t off) {   // the first one stays
    if (!gFailed[0]) {gFailed = what; gFailedStep = gStep; gFailedAt = off;}
    return false;
}
void begin(void) {gFailed = gFailedStep = gStep = ""; gFailedAt = 0; gTimes[0] = 0; gTimesUsed = 0;}

uint32_t rd(uint32_t off) {
    uint32_t v = 0;
    if (pong_touch_ld32(gVa + off, &v)) fail("the bus refused a read", off);
    return v;
}
void wr(uint32_t off, uint32_t v) {
    if (pong_touch_st32(gVa + off, v)) fail("the bus refused a write", off);
    __asm__ volatile("dsb sy" ::: "memory");
}

uintptr_t mapped(uint32_t pa, uint32_t bytes) {
    IOMemoryDescriptor *mem = IOMemoryDescriptor::withPhysicalAddress(pa, bytes, kIODirectionInOut);
    IOMemoryMap *map = mem ? mem->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (mem) mem->release();
    return map ? map->getVirtualAddress() : 0;   // kept for good
}
bool enter(void) {
    IOLock *lock = __atomic_load_n(&gLock, __ATOMIC_ACQUIRE);
    if (!lock) {
        IOLock *fresh = IOLockAlloc();
        if (!fresh) return false;
        if (__atomic_compare_exchange_n(&gLock, &lock, fresh, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) lock = fresh;
        else IOLockFree(fresh);
    }
    IOLockLock(lock);
    return true;
}
bool ready(void) {   // with the lock held
    if (!gVa) gVa = mapped(kBase, kSpan);
    if (!gGcc) gGcc = mapped(kGccBase, 0x1000u);
    if (!gSnap) {
        gSnap = static_cast<uint32_t *>(IOMallocZeroData(kTotal * 5u));
        gBack = reinterpret_cast<uint8_t *>(gSnap + kTotal);
    }
    return gVa && gGcc && gSnap;
}

uint32_t slot(uint32_t off) {   // where the word of an offset is stored, kTotal: in no block
    uint32_t n = 0;
    for (const Block &b : kBlocks) {
        if (off >= b.off && off < b.off + 4u * b.words) return n + (off - b.off) / 4u;
        n += b.words;
    }
    fail("a word that is not stored", off);
    return kTotal;
}
uint32_t was(uint32_t off) {
    const uint32_t n = slot(off);
    return n < kTotal ? gSnap[n] : 0u;
}
void back(uint32_t off, uint32_t without = 0u) {
    const uint32_t n = slot(off);
    if (n >= kTotal) return;
    gBack[n] = 1u;
    wr(off, gSnap[n] & ~without);
}
template <unsigned N> bool each(bool (*what)(uint32_t), const uint32_t (&list)[N]) {
    for (uint32_t x : list) if (!what(x)) return false;
    return true;
}
bool poll(uint32_t off, uint32_t mask, uint32_t want, uint32_t stepUs, uint32_t limitUs, const char *what) {
    for (uint32_t t = 0;; t += stepUs) {
        const uint32_t v = rd(off);
        if (gFailed[0]) return false;
        if ((v & mask) == want) return true;
        if (t >= limitUs) return fail(what, off);
        IODelay(stepUs);
    }
}

// ---- the clock controller ----------------------------------------------------------------------------------------------------------------
constexpr uint32_t kGccAxi[2] = {0x00cu, 0x014u};   // gcc_disp_hf_axi_clk, gcc_disp_sf_axi_clk (gcc-sm8450.c, BRANCH_HALT_SKIP: no status)
constexpr uint32_t kPllLock = 1u << 31, kPllPcal = 1u << 8, kPllReset = 1u << 2, kPllOut = 1u << 0, kPllVote = 1u << 25;
constexpr uint32_t kRcgPclk0 = 0x80bcu, kRcgMdp = 0x80ecu, kRcgRot = 0x8104u, kRcgVsync = 0x811cu, kRcgByte0 = 0x8134u, kRcgEsc0 = 0x816cu,
                   kRcgAhb = 0x8324u;
constexpr uint32_t kSource = 0x71fu;   // of a clock source's setting: parent and divider
constexpr uint32_t kDomains[2] = {0x9000u, 0xb000u};
constexpr uint32_t kDomainOn = 1u << 31, kDomainHw = 1u << 1, kDomainOff = 1u << 0;
bool voted(uint32_t cbcr) {return cbcr == 0x801cu || cbcr == 0xc004u;}   // BRANCH_HALT_VOTED: others may keep it running

void axi(bool on) {
    for (unsigned i = 0; i < 2u; ++i) {
        uint32_t v = 0;
        if (pong_touch_ld32(gGcc + kGccAxi[i], &v) ||
            pong_touch_st32(gGcc + kGccAxi[i], on ? v | (gAxi[i] & 1u) : v & ~1u)) fail("the bus refused the memory port's clock", kGccAxi[i]);
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
bool pllUsed(unsigned p) {   // by the MDP or the bus clock (disp_cc_parent_map_5 and 6): 0 crystal, 1 PLL0, 4/6 PLL1
    static const uint32_t users[] = {kRcgMdp, kRcgRot, kRcgAhb};
    for (uint32_t rcg : users) {
        const uint32_t from = was(kCc + rcg + 4u) >> 8 & 7u;
        if (p ? from == 4u || from == 6u : from == 1u) return true;
    }
    return false;
}
bool pllRuns(uint32_t b) {
    return (rd(b + 4u) & 1u) && (rd(b) & (kPllLock | kPllOut)) == (kPllLock | kPllOut) && rd(b + 0x18u) == was(b + 0x18u);
}
void pllDown(uint32_t b) {   // alpha_pll_lucid_evo_disable()
    wr(b, rd(b) & ~kPllOut);
    wr(b + 0x18u, rd(b + 0x18u) & ~7u);
    wr(b + 4u, 0u);
}
bool pllEnable(uint32_t b) {   // alpha_pll_lucid_evo_enable()
    wr(b, rd(b) | kPllReset);
    wr(b + 4u, 1u);
    if (!poll(b, kPllLock, kPllLock, 1, 1500, "a display PLL did not lock")) return false;
    back(b + 0x18u);   // with the outputs that were on
    wr(b, rd(b) | kPllOut);
    return true;
}
bool pllOn(unsigned p) {   // clk_lucid_ole_pll_configure(). One that nobody used only gets its setting back.
    static const uint8_t words[] = {0x10, 0x14, 0x20, 0x24, 0x28, 0x18, 0x1c, 0x2c, 0x30, 0x34, 0x38};
    const uint32_t b = kCc + 0x1000u * p;
    if (pllRuns(b) || (!pllUsed(p) && (rd(b + 4u) & 1u))) return true;
    pllDown(b);
    for (uint8_t w : words) back(b + w, w == 0x18u ? 7u : 0u);
    if (!pllUsed(p)) {back(b + 0x18u); return true;}
    wr(b, rd(b) | kPllReset);
    if (rd(b) & kPllPcal) {   // never calibrated since its power came: once up and down
        if (!pllEnable(b)) return false;
        pllDown(b);
    }
    return pllEnable(b);
}
bool branchOn(uint32_t cbcr) {   // only when it was on
    if (!(was(kCc + cbcr) & 1u)) return true;
    back(kCc + cbcr, 1u << 31);
    if (was(kCc + cbcr) >> 31) return true;   // on, but it stood: the firmware leaves the one of the second domain like that, which is off
    return poll(kCc + cbcr, 1u << 31, 0u, 1, 500, "a display clock did not start");
}
bool branchOff(uint32_t cbcr) {
    const uint32_t v = rd(kCc + cbcr);
    if (!(v & 1u)) return true;
    wr(kCc + cbcr, v & ~1u);
    if (voted(cbcr)) {IODelay(10); return true;}
    return poll(kCc + cbcr, 1u << 31, 1u << 31, 1, 500, "a display clock did not stop");
}
bool rcgBack(uint32_t cmd) {
    const uint32_t c = kCc + cmd;
    const bool mnd = cmd == kRcgPclk0;
    bool same = !(rd(c) & 1u);   // or an earlier try is still waiting
    for (uint32_t k = 4u; k <= (mnd ? 0x10u : 4u); k += 4u) same = same && rd(c + k) == was(c + k);
    if (same) return true;
    if (mnd) for (uint32_t k = 8u; k <= 0x10u; k += 4u) back(c + k);
    back(c + 4u);
    wr(c, rd(c) | 1u);
    return poll(c, 1u, 0u, 1, 1000, "a display clock source did not switch");
}
bool rcgPark(uint32_t cmd) {   // on the crystal, clk_rcg2_shared_disable()
    const uint32_t c = kCc + cmd;
    if (!(rd(c + 4u) & kSource)) return true;
    wr(c, rd(c) | 2u);
    bool ok = poll(c, 1u << 31, 0u, 1, 500, "a display clock source did not start");
    if (ok) {
        wr(c + 4u, rd(c + 4u) & ~kSource);
        wr(c, rd(c) | 1u);
        ok = poll(c, 1u, 0u, 1, 1000, "a display clock source did not park");
    }
    wr(c, rd(c) & ~2u);
    return ok;
}
bool domainOn(uint32_t g) {   // gdsc_enable()
    if (rd(kCc + g) == was(kCc + g)) return true;
    if (was(kCc + g) & kDomainOff) {back(kCc + g); return true;}   // it was off
    back(kCc + g, kDomainOff | kDomainHw);
    if (!poll(kCc + g, kDomainOn, kDomainOn, 1, 3000, "the display's power domain did not come up")) return false;
    IODelay(1);
    back(kCc + g);
    IODelay(1);
    return true;
}
bool domainOff(uint32_t g) {   // gdsc_disable()
    if (rd(kCc + g) & kDomainHw) {
        wr(kCc + g, rd(kCc + g) & ~kDomainHw);
        IODelay(1);
        if (!poll(kCc + g, kDomainOn, kDomainOn, 1, 3000, "the display's power domain did not wait")) return false;
    }
    wr(kCc + g, rd(kCc + g) | kDomainOff);
    return poll(kCc + g, kDomainOn, 0u, 1, 3000, "the display's power domain did not go off");
}
bool clocksOn(void) {
    step("clocks");
    if (!each(rcgBack, {0xe044u, 0xe060u})) return false;
    static const uint32_t early[] = {0xe05cu, 0xe078u, 0xc008u, 0xc00cu, 0xf000u};
    for (uint32_t o : early) back(kCc + o, o == 0xf000u ? 0u : 1u << 31);
    axi(true);   // the way to the memory
    if (!pllOn(0) || !pllOn(1)) return false;
    return each(domainOn, kDomains) && rcgBack(kRcgAhb) && each(branchOn, {0x80a4u, 0xa020u, 0xc004u}) &&
           rcgBack(kRcgMdp) && each(branchOn, {0x800cu, 0xa004u, 0x801cu, 0xa014u}) &&
           rcgBack(kRcgRot) && each(branchOn, {0x8014u, 0xa00cu}) && rcgBack(kRcgVsync) && each(branchOn, {0x8024u, 0xa01cu});
}

// ---- the PHY, its PLL and the link's clocks ------------------------------------------------------------------------------------------------
// The words between CTRL_0 = 0x60 and its full value, then the rest, as dsi_7nm_phy_enable() writes them; the ULPS request, exit and clear
// words (0xa4 to 0xac) apart. The PLL as dsi_pll_7nm_vco_set_rate() does it; its output divider (0x154) belongs to the clocks behind it.
constexpr uint16_t kPhyEarly[] = {0x114, 0x034, 0x038, 0x018, 0x020, 0x110, 0x030, 0x10c, 0x0ec, 0x0f0, 0x104, 0x108, 0x0f4, 0x0f8, 0x0fc, 0x100};
constexpr uint16_t kPhyLate[] = {0x0a0, 0x0b0, 0x028, 0x02c, 0x1b0, 0x040, 0x0b4, 0x0b8, 0x0bc, 0x0c0, 0x0c4, 0x0c8, 0x0cc, 0x0d0, 0x0d4, 0x0d8, 0x0dc,
                                 0x0e0, 0x0e4, 0x0e8};
constexpr uint16_t kPllOrder[] = {0x154, 0x0bc, 0x0e0, 0x0e4, 0x0e8, 0x0ec, 0x158, 0x194, 0x250, 0x248, 0x258, 0x240, 0x018, 0x004, 0x010, 0x020, 0x024,
                                  0x044, 0x068, 0x078, 0x0a8, 0x0b8, 0x0c8, 0x160, 0x168, 0x170, 0x178, 0x190, 0x090, 0x094, 0x260, 0x120, 0x124, 0x128,
                                  0x12c, 0x130, 0x134, 0x150};
bool linkClocksOn(void) {
    if (!each(rcgBack, {kRcgByte0, kRcgPclk0, kRcgEsc0})) return false;
    back(kCc + 0x814cu);
    return each(branchOn, {0x8028u, 0x802cu, 0x8004u, 0x8038u});
}
bool phyOn(void) {
    step("PHY");
    wr(kPhy + 0x1acu, 1u);   // GLBL_DIGTOP_SPARE10: the reference for the 4 nm PHY
    IODelay(500);
    if (!poll(kPhy + 0x140u, 1u, 1u, 5, 1000, "the PHY's reference did not come up")) return false;
    wr(kPhy + 0x024u, 0x60u);
    wr(kPhy + 0x03cu, 0u);
    wr(kPhy + 0x01cu, 0u);
    for (uint16_t w : kPhyEarly) back(kPhy + w, w == 0x030u ? ~0u : 0u);   // CTRL_3 is the PLL's, below
    back(kPhy + 0x024u);
    for (uint16_t w : kPhyLate) back(kPhy + w);
    back(kPhy + 0x014u, 0x20u);   // CLK_CFG1: the PLL's clock not yet
    wr(kPhy + 0x0a8u, 0u);
    wr(kPhy + 0x0acu, 0u);
    back(kPhy + 0x0a4u);
    for (uint32_t lane = 0; lane < 5u; ++lane) for (uint32_t w = 0; w < 0x1cu; w += 4u) back(kPhy + 0x200u + 0x80u * lane + w);
    step("PLL");
    wr(kPhy + 0x024u, was(kPhy + 0x024u) | 0x20u);   // its bias
    wr(kPll + 0x028u, 0xc0u);
    IODelay(1);
    for (uint16_t w : kPllOrder) back(kPll + w);
    back(kPhy + 0x010u);   // CLK_CFG0: the dividers behind it
    wr(kPhy + 0x03cu, 1u);
    if (!poll(kPll + 0x1b0u, 1u, 1u, 100, 5000, "the panel link's PLL did not lock")) return false;
    wr(kPhy + 0x128u, 1u);
    wr(kPhy + 0x128u, 0u);
    back(kPhy + 0x030u);
    back(kPhy + 0x014u);
    wr(kPhy + 0x01cu, 1u);
    step("link clocks");
    return linkClocksOn();
}
void phyOff(void) {   // dsi_pll_7nm_vco_unprepare(), dsi_7nm_phy_disable()
    wr(kPhy + 0x014u, rd(kPhy + 0x014u) & ~0x20u);
    wr(kPhy + 0x03cu, 0u);
    wr(kPhy + 0x01cu, 0u);
    wr(kPll + 0x028u, 0u);
    wr(kPhy + 0x024u, rd(kPhy + 0x024u) & ~0x20u);
    IODelay(1);
    wr(kPhy + 0x214u, 0u);   // lane 0 does not listen any more
    wr(kPhy + 0x1acu, 0u);
    IODelay(2);
    wr(kPhy + 0x024u, rd(kPhy + 0x024u) & ~0x1fu);
    wr(kPhy + 0x0a0u, 0u);
    wr(kPhy + 0x024u, 0u);
}

// ---- the DSI host --------------------------------------------------------------------------------------------------------------------------
constexpr uint32_t kDsiCtrl = kDsi + 0x004u, kDsiStatus = kDsi + 0x008u, kDsiIntr = kDsi + 0x110u, kDsiReset = kDsi + 0x118u, kDsiClk = kDsi + 0x11cu;
// OPPO's list without two triggers (0x050, 0x390), an address of the command engine (0x200) and the count of what the panel answered (0x1d4).
constexpr uint16_t kDsiWords[] = {0x010, 0x014, 0x018, 0x01c, 0x020, 0x024, 0x028, 0x02c, 0x030, 0x034, 0x038, 0x03c, 0x040, 0x044, 0x054, 0x058, 0x05c,
                                  0x060, 0x064, 0x084, 0x088, 0x08c, 0x0a0, 0x0a4, 0x0ac, 0x0b0, 0x0b8, 0x0bc, 0x0c4, 0x0c8, 0x0cc, 0x10c, 0x124, 0x130, 0x144,
                                  0x160, 0x164, 0x168, 0x16c, 0x170, 0x174, 0x178, 0x194, 0x19c, 0x1a0, 0x1a4, 0x1a8, 0x1ac, 0x1b0, 0x1b4, 0x1b8, 0x1bc, 0x1c0,
                                  0x1cc, 0x1d0, 0x1e8, 0x1f0, 0x1f8, 0x1fc, 0x2a0, 0x2a4, 0x2a8, 0x2ac, 0x2b0, 0x2b4, 0x2bc, 0x2c0, 0x2c8, 0x2d0,
                                  0x2d4, 0x2d8, 0x310, 0x330};
bool dsiOn(void) {
    step("DSI");
    wr(kDsiCtrl, 0u);
    for (uint16_t w : kDsiWords) back(kDsi + w);
    wr(kDsi + 0x15cu, 0u);   // no test pattern
    wr(kDsiClk, 0x23fu);
    wr(kDsiReset, was(kDsiReset) | 1u);
    IOSleep(1);
    wr(kDsiReset, was(kDsiReset) & ~1u);
    back(kDsiClk);
    wr(kDsiIntr, was(kDsiIntr) & 0xa222aa02u);   // the enables, as in Panel/Dsi.h: the rest acknowledges
    back(kDsiCtrl);
    wr(kPhy + 0x01cu, 0u);   // the retime FIFO starts anew with the host's clock
    wr(kPhy + 0x01cu, 1u);
    return !gFailed[0];
}

// ---- MDSS, VBIF and the DPU ----------------------------------------------------------------------------------------------------------------
constexpr uint32_t kTear = kIntf1 + 0x284u, kTearSync = kIntf1 + 0x288u, kExternalTe = 1u << 20, kAuto = kIntf1 + 0x2b4u;
constexpr uint32_t kHalt = kVbif + 0x200u, kHalted = kVbif + 0x204u, kVig0Client = 1u << 0, kVig0Clock = kTop + 0x2acu;   // XIN_HALT_CTRL0/1, xin 0
template <unsigned N> bool among(const uint16_t (&list)[N], uint32_t o) {
    for (uint16_t x : list) if (x == o) return true;
    return false;
}
// Configuration only. Never a trigger, a flush, a status, a counter or an interrupt word.
bool skip(Kind k, uint32_t off) {
    // dpu_hw_top.c, stock sde_hw_top.c: split display, the clients' clocks, the traffic shaper's and the sources' settings.
    static const uint16_t top[] = {0x028, 0x2ac, 0x2b4, 0x2bc, 0x2c4, 0x2f4, 0x2f8, 0x3a8, 0x3b0, 0x3b8, 0x3d0, 0x3f0, 0x3f4, 0x408, 0x410, 0x414, 0x450, 0x460};
    // On/off and the two that frame() writes last, counters, status, the interrupt words, time stamps.
    static const uint16_t intf[] = {0x000, 0x0ac, 0x0b0, 0x184, 0x1c0, 0x1c4, 0x1c8, 0x214, 0x218, 0x21c, 0x220, 0x268, 0x26c, 0x278, 0x284, 0x298, 0x2ac, 0x2b0, 0x2b4};
    // status, the addresses now read, what was fetched (0xd0, 0xe0: a quarter of the picture's points on the phone), errors
    static const uint16_t pipe[] = {0x070, 0x080, 0x0a4, 0x0a8, 0x0ac, 0x0b0, 0x0d0, 0x0e0, 0x0fc, 0x12c, 0x138, 0x1c4, 0x1c8};
    uint32_t o;
    switch (k) {
    case kMdss_: return off < 0x144u;
    case kTop_: return !among(top, off - kTop);
    case kVbif_: o = off - kVbif; return !((o >= 0x004u && o < 0x190u) || o >= 0x550u);   // not the error and halt words
    case kPipe_: return among(pipe, off - kVig0);
    case kMixer_: o = off - kLm0; return o == 0x310u || o == 0x314u;   // MISR
    case kDsc_: o = (off - kDsc) & 0xffu; return off < kDsc + 0x300u && off >= kDsc + 0x100u && o >= 0x004u && o <= 0x018u;   // interrupts, status
    case kIntf_: return among(intf, off - kIntf1);
    case kCtl_:
        o = off - kCtl0;
        return !(o <= 0x014u || o == 0x024u || (o >= 0x040u && o < 0x0d0u && o != 0x064u && o != 0x09cu && o != 0x0c4u && o != 0x0ccu) || (o >= 0x0e4u && o <= 0x0fcu) ||
                 (o >= 0x12cu && o <= 0x138u));
    default: return false;
    }
}
bool dpuOn(void) {
    step("DPU");
    wr(kHalt, was(kHalt));
    uint32_t n = 0;
    for (const Block &b : kBlocks)
        for (uint32_t i = 0; i < b.words; ++i, ++n) {
            const uint32_t off = b.off + 4u * i;
            if (b.kind < kMdss_ || skip(b.kind, off)) continue;
            gBack[n] = 1u;
            if (rd(off) != gSnap[n]) wr(off, gSnap[n]);
            if (gFailed[0]) return false;
        }
    return true;
}
// Pipe, mixer, controller, interface (dpu_hw_ctl.c); the compression, and the colour matrix of PongColour.h.
uint32_t flushes(void) {
    return 1u << 0 | 1u << 6 | 1u << 17 | 1u << 31 | (was(kCtl0 + 0x0e8u) ? 1u << 22 : 0u) | (was(kDspp0 + 0x1700u) ? 1u << 29 : 0u);
}
// Everything is taken over with the first frame after the panel woke. No start here: the panel sleeps, and with auto refresh its own tearing
// signal starts each frame (stock: sde_encoder_phys_cmd_trigger_start()).
bool frame(void) {
    step("frame");
    back(kTear);
    if (was(kCtl0 + 0x0e8u)) wr(kCtl0 + 0x104u, was(kCtl0 + 0x0e8u));
    if (was(kDspp0 + 0x1700u)) wr(kCtl0 + 0x13cu, 1u << 4);
    wr(kCtl0 + 0x110u, was(kCtl0 + 0x0f4u));
    if (gFailed[0]) return false;
    wr(kCtl0 + 0x018u, flushes());
    back(kAuto);
    return true;
}

// ---- before the rail goes ------------------------------------------------------------------------------------------------------------------
// The order of dpu_runtime_suspend(), msm_mdss_disable() and gdsc_disable(): no more frames, the port to the memory is halted, the link
// and the clocks stop, then both power domains go off, which also parts the display from the bus and its translation unit. OPPO's note: the
// rail taken from under a running display left that side in a state in which the first fetch after the wake restarted the tablet.
bool allOff(void) {
    step("frames off");
    wr(kTearSync, rd(kTearSync) & ~kExternalTe);   // dpu_hw_intf_disable_autorefresh(), and PongDpu.h pauseAuto()
    wr(kAuto, 0u);
    IODelay(100);
    if (!poll(kDsiStatus, 6u, 0u, 100, 50000, "a frame did not end")) return false;
    step("port off");
    wr(kVig0Clock, rd(kVig0Clock) | 1u);   // the client's clock runs while it is halted, dpu_vbif.c
    wr(kHalt, rd(kHalt) | kVig0Client);
    if (!poll(kHalted, kVig0Client, kVig0Client, 100, 16000, "the display's memory port did not halt")) return false;
    step("link off");
    gLinkDown = true;
    wr(kDsiCtrl, 0u);
    wr(kDsiClk, 0u);
    if (!each(branchOff, {0x8004u, 0x802cu, 0x8028u, 0x8038u}) || !each(rcgPark, {kRcgPclk0, kRcgByte0, kRcgEsc0})) return false;
    phyOff();
    step("clocks off");
    if (!each(branchOff, {0xa01cu, 0x8024u, 0xa00cu, 0x8014u, 0xa014u, 0x801cu, 0xa004u, 0x800cu}) ||
        !each(rcgPark, {kRcgVsync, kRcgRot, kRcgMdp})) return false;
    axi(false);
    if (!each(branchOff, {0xa020u, 0x80a4u, 0xc004u}) || !rcgPark(kRcgAhb)) return false;
    step("domains off");
    for (unsigned i = 2; i--;) if (!(was(kCc + kDomains[i]) & kDomainOff) && !domainOff(kDomains[i])) return false;
    for (unsigned p = 0; p < 2u; ++p) if (pllUsed(p)) pllDown(kCc + 0x1000u * p);
    step("");
    return !gFailed[0];
}

// The stored words against what is there now, but for the status bits of the clock controller. In the log: what was written and reads
// differently, and, the first time only, what is left as it came up. Counters and status are among those; a setting there would be missed.
void compare(void) {
    step("compare");
    gWrong = gLeft = {};
    uint32_t n = 0;
    for (const Block &b : kBlocks)
        for (uint32_t i = 0; i < b.words; ++i, ++n) {
            const uint32_t off = b.off + 4u * i, got = rd(off);
            if (!((got ^ gSnap[n]) & (b.kind == kCc_ ? 0x7fffffffu : ~0u))) continue;
            Odd &odd = gBack[n] ? gWrong : gLeft;
            if (!odd.count++) {odd.off = off; odd.want = gSnap[n]; odd.got = got;}
            if (odd.count <= 48u && (gBack[n] || !gRebuilds))
                IOLog("pong-dispcold: %s %s+%x stored %x reads %x\n", gBack[n] ? "WRONG" : "left", b.name, off - b.off, gSnap[n], got);
        }
}
bool rebuild(void) {
    memset(gBack, 0, kTotal);
    bool ok = clocksOn() && (!gLinkDown || (phyOn() && dsiOn())) && dpuOn() && frame();
    if (ok) {compare(); ok = !gFailed[0];}
    step("");
    if (ok) {gLinkDown = false; ++gRebuilds;} else ++gFails;
    return ok;
}

// Everything the rebuild starts must run now, or the stored words are not a working setting. The clocks first: without them the rest does not answer.
bool branchRuns(uint32_t cbcr) {return (rd(kCc + cbcr) & 0x80000001u) == 1u || fail("a display clock is off", kCc + cbcr);}
bool clocksRun(void) {
    if ((rd(kCc + 0x9000u) & (kDomainOn | kDomainOff)) != kDomainOn) return fail("the display's power domain is off", kCc + 0x9000u);
    return each(branchRuns, {0x80a4u, 0x800cu, 0x8028u, 0x802cu, 0x8004u, 0x8038u}) && !gFailed[0];
}
bool store(void) {
    step("read");
    uint32_t n = 0;
    for (const Block &b : kBlocks)
        for (uint32_t i = 0; i < b.words; ++i) {
            gSnap[n++] = rd(b.off + 4u * i);
            if (gFailed[0]) return false;
        }
    for (unsigned i = 0; i < 2u; ++i)
        if (pong_touch_ld32(gGcc + kGccAxi[i], gAxi + i)) return fail("the bus refused the memory port's clock", kGccAxi[i]);
    step("");
    return true;
}
bool known(void) {   // is what was stored the path that frame() starts again?
    if ((was(kDsiCtrl) & 5u) != 5u) return fail("the panel's link is off", kDsiCtrl);
    if (!(was(kPll + 0x1b0u) & 1u) || !(was(kPhy + 0x03cu) & 1u)) return fail("the link's PLL is off", kPll + 0x1b0u);
    uint32_t others = 0;   // what the mixers other than the first show; only that one is in use on this phone (PongDpu.h, "colour matrix ready")
    for (uint32_t o = 0x004u; o <= 0x010u; o += 4u) others |= was(kCtl0 + o);
    if (others || was(kCtl0 + 0x024u) || was(kCtl0 + 0x0fcu) != 1u << 16 || was(kCtl0 + 0x0f4u) != 2u || was(kCtl0 + 0x0e4u) || was(kCtl0 + 0x0e8u) >> 2)
        return fail("another path through the display controller", kCtl0 + 0x0fcu);
    // After a rebuild without light (macOS wakes in the dark, too) these wait for a frame and read as they were written; frame() sets them again.
    if ((was(kCtl0 + 0x018u) & ~flushes()) || (was(kCtl0 + 0x01cu) & 1u)) return fail("a frame waits", kCtl0 + 0x018u);
    for (unsigned p = 0; p < 2u; ++p) {
        const uint32_t b = kCc + 0x1000u * p;
        if (pllUsed(p) && (!(was(b + 4u) & 1u) || !(was(b) & kPllOut) || (was(b + 0x18u) & kPllVote))) return fail("a display PLL that others run", b);
    }
    return !gFailed[0];
}

int down(bool off) {   // with the lock held
    if (!ready()) return -1;
    if (gState == Off) return off ? 0 : -2;
    if (gState == Half) return -4;
    begin();
    bool ok = pong_panel_get(4) == 3;   // Panel::State: asleep. The panel's worker leaves it before it looks at gState, see Panel.h
    if (!ok) fail("the panel does not sleep", 0);
    else if (!(ok = pong_dpu_power(false))) fail("the display driver is busy", 0);
    if (!ok) {++gRefused; return -2;}
    if (!clocksRun() || !store() || !known()) {
        pong_dpu_power(true);
        ++gRefused;
        return -2;
    }
    gHave = 1u;
    ++gSaves;
    if (!off) {pong_dpu_power(true); return 0;}
    gState = Half;
    if (allOff()) {gState = Off; return 0;}
    // Put back at once, no rail loss this time. The reason stays.
    const char *why = gFailed, *where = gFailedStep;
    const uint32_t at = gFailedAt;
    gFailed = "";
    const bool runs = rebuild();
    gFailed = why; gFailedStep = where; gFailedAt = at;
    if (!runs) return -4;
    gState = Runs;
    pong_dpu_power(true);
    return -3;
}
int out(int rc, const char *what) {
    if (rc < 0 && gFailed[0]) IOLog("pong-dispcold: %s %d, %s: %s at %x\n", what, rc, gFailedStep, gFailed, gFailedAt);
    IOLockUnlock(gLock);
    return rc;
}
}

extern "C" int pong_dispcold_save(void) {return enter() ? out(down(true), "off") : -1;}
extern "C" int pong_dispcold_store(void) {return enter() ? out(down(false), "read") : -1;}
extern "C" int pong_dispcold_restore(void) {
    if (!enter()) return -1;
    int rc = 0;
    if (gState != Runs) {
        begin();
        gState = Half;   // from the first write on, and after a failed one, the rail has to stay
        rc = rebuild() ? 1 : -1;
        if (rc > 0) {gState = Runs; pong_dpu_power(true);}
    }
    return out(rc, "rebuild");
}
extern "C" bool pong_dispcold_off(void) {return gState == Off;}
extern "C" int pong_dispcold_line(char *out, size_t cap) {
    static const char *const states[] = {"on", "off", "half off"};
    int n = scnprintf(out, cap, "%s, blocks=%u words=%u stored=%u saves=%u rebuilds=%u refused=%u fails=%u; us:%s", states[gState], kCount, kTotal, gHave,
                      gSaves, gRebuilds, gRefused, gFails, gTimes);
    if (gStep[0]) n += scnprintf(out + n, cap - n, "; now %s", gStep);
    if (gFailed[0]) n += scnprintf(out + n, cap - n, "; FAILED %s: %s at %x", gFailedStep, gFailed, gFailedAt);
    n += scnprintf(out + n, cap - n, "; wrong=%u", gWrong.count);
    if (gWrong.count) n += scnprintf(out + n, cap - n, " first %x stored %x reads %x", gWrong.off, gWrong.want, gWrong.got);
    n += scnprintf(out + n, cap - n, " left=%u", gLeft.count);
    if (gLeft.count) n += scnprintf(out + n, cap - n, " first %x stored %x reads %x", gLeft.off, gLeft.want, gLeft.got);
    return n;
}
// Before the first pong_dispcold_store(): block by block, so that one that resets the phone is known by its number. The panel may be lit.
extern "C" int pong_dispcold_block(unsigned which, char *text, size_t cap) {
    if (which >= kCount) return -1;
    if (!enter()) return -2;
    int rc = -2;
    if (ready() && gState == Runs) {
        begin();
        const Block &b = kBlocks[which];
        uint32_t sum = 0, set = 0, first = 0;
        IOLog("pong-dispcold: block %u %s %x+%x\n", which, b.name, kBase + b.off, 4u * b.words);
        const uint64_t t0 = micros();
        if (clocksRun())
            for (uint32_t i = 0; i < b.words && !gFailed[0]; ++i) {
                const uint32_t v = rd(b.off + 4u * i);
                if (!i) first = v;
                sum = (sum << 1 | sum >> 31) ^ v;
                set += v != 0u;
            }
        const uint32_t us = uint32_t(micros() - t0);
        scnprintf(text, cap, "block %u of %u %s %x+%x: first=%x not zero=%u sum=%x us=%u%s%s", which, kCount, b.name, kBase + b.off, 4u * b.words, first, set, sum, us,
                  gFailed[0] ? " FAILED: " : "", gFailed);
        rc = gFailed[0] ? -2 : 0;
    }
    return out(rc, "block");
}
