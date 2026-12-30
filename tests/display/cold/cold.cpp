// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sleep/PongDispCold.cpp against a made-up display side with its rail, power domains, clocks and PLLs. A read or write of anything whose
// clock or power is off, or of a word that no published driver touches on this chip, ends the test: on the phone it would end the phone.
#include <cassert>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>
#define NEED(x) do {if (!(x)) {printf("%s:%d: %s\n", __FILE__, __LINE__, #x); show(); abort();} } while (0)
static void show();
using u32 = uint32_t;

// ---- the kernel
static uint64_t ns;
static std::vector<std::string> said;
static void IOLog(const char *f, ...) {char b[300]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); said.push_back(b);}
static void IODelay(unsigned us) {ns += us * 1000ull;}
static void IOSleep(unsigned ms) {ns += ms * 1000000ull;}
static uint64_t mach_absolute_time() {return ns;}
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *out) {*out = t;}
struct IOLock {bool held;};
static IOLock *IOLockAlloc() {return new IOLock{};}
static void IOLockFree(IOLock *p) {delete p;}
static void IOLockLock(IOLock *p) {assert(!p->held); p->held = true;}
static void IOLockUnlock(IOLock *p) {assert(p->held); p->held = false;}
static int scnprintf(char *b, size_t n, const char *f, ...) {va_list a; va_start(a, f); int r = vsnprintf(b, n, f, a); va_end(a); return !n ? 0 : r >= int(n) ? int(n) - 1 : r;}
#define IOMallocZeroData(n) calloc(1, n)
enum {kIODirectionInOut = 3, kIOMapAnywhere = 1, kIOMapInhibitCache = 0x100};
struct IOMemoryMap {uintptr_t va; uintptr_t getVirtualAddress() {return va;}};
struct IOMemoryDescriptor {
    uintptr_t pa;
    static IOMemoryDescriptor *withPhysicalAddress(uint64_t pa, uint64_t bytes, unsigned) {
        assert((pa == 0xae00000 && bytes == 0x110000) || (pa == 0x137000 && bytes == 0x1000));
        return new IOMemoryDescriptor{uintptr_t(pa)};
    }
    IOMemoryMap *map(unsigned) {return new IOMemoryMap{pa};}
    void release() {delete this;}
};

// ---- the display side
// What Linux 7.3 (or the stock driver, where it says so in PongDispCold.cpp) reads or writes on this chip, in the display's window.
struct Span {u32 off, bytes;};
static const Span known[] = {
    {0, 4}, {0x58, 4}, {0x144, 4}, {0x150, 8}, {0x1000, 0x380}, {0x13a8, 0xec}, {0x5000, 0x32c}, {0x5a00, 0xa0}, {0x6a00, 0x100}, {0x16000, 0x204},
    {0x36000, 0x300}, {0x45000, 0x400}, {0x55000, 0x1800}, {0x6a0e0, 0x20}, {0x81000, 4}, {0x81100, 0x9c}, {0x81200, 0x9c}, {0x81f00, 0x10}, {0x81f80, 0x10},
    {0x94000, 0x400}, {0x94400, 0x200}, {0x94600, 0x280}, {0x94900, 0x264}, {0xb0000, 0x1040}};
static const u32 clockWords[] = {
    0x8004, 0x800c, 0x8014, 0x801c, 0x8024, 0x8028, 0x802c, 0x8038, 0x80a4, 0x80bc, 0x80c0, 0x80c4, 0x80c8, 0x80cc, 0x80ec, 0x80f0, 0x8104, 0x8108, 0x811c, 0x8120,
    0x8134, 0x8138, 0x814c, 0x816c, 0x8170, 0x8324, 0x8328, 0x9000, 0xa004, 0xa00c, 0xa014, 0xa01c, 0xa020, 0xb000, 0xc004, 0xc008, 0xc00c, 0xe044, 0xe048, 0xe05c,
    0xe060, 0xe064, 0xe078, 0xf000};
constexpr u32 CC = 0x100000, DSI = 0x94000, PHY = 0x94400, PLL = 0x94900, VBIF = 0xb0000, CTL = 0x16000, INTF = 0x36000;
enum Role {Never, Config, Plain};   // Plain: status, counters, triggers and what nobody has set: need not come back
static bool within(u32 o, u32 a, u32 b) {return o >= a && o < b;}
static Role role(u32 off) {
    if (off >= CC) {
        const u32 o = off - CC;
        if (o < 0x3c || within(o, 0x1000, 0x103c)) return (o & 0xfff) < 0x10 ? Plain : Config;
        for (u32 w : clockWords) if (w == o) return w == 0x80bc || w == 0x80ec || w == 0x8104 || w == 0x811c || w == 0x8134 || w == 0x816c || w == 0x8324 ||
                                                    w == 0xe044 || w == 0xe060 ? Plain : Config;
        return Never;
    }
    bool there = false;
    for (const Span &s : known) there = there || within(off, s.off, s.off + s.bytes);
    if (!there) return Never;
    static const std::set<u32> plain = {
        0, 0x58,                                                                                                        // versions
        0x5070, 0x5080, 0x50a4, 0x50a8, 0x50ac, 0x50b0, 0x50d0, 0x50e0, 0x50fc, 0x512c, 0x5138, 0x51c4, 0x51c8, 0x45310, 0x45314,                 // SSPP status, MISR
        CTL + 0x18, CTL + 0x1c, CTL + 0x30, CTL + 0x64, CTL + 0x9c, CTL + 0xd0, CTL + 0x13c,                                           // flush, start, reset, status, prepare
        INTF + 0xac, INTF + 0xb0, INTF + 0x1c0, INTF + 0x1c4, INTF + 0x1c8, INTF + 0x268, INTF + 0x26c, INTF + 0x278, INTF + 0x298, INTF + 0x2ac, INTF + 0x2b0,
        INTF, INTF + 0x184, INTF + 0x214, INTF + 0x218, INTF + 0x21c, INTF + 0x220,
        DSI, DSI + 0x08, DSI + 0x0c, DSI + 0x04c, DSI + 0x90, DSI + 0x110, DSI + 0x118, DSI + 0x15c, DSI + 0x17c, DSI + 0x1ec, DSI + 0x48, DSI + 0x50, DSI + 0x200, DSI + 0x390,
        PHY + 0x1c, PHY + 0x3c, PHY + 0xa8, PHY + 0xac, PHY + 0x128, PHY + 0x140, PHY + 0x148, PHY + 0x14c, PHY + 0x1ac, PHY, PHY + 4, PHY + 8, PHY + 0xc, PLL + 0x28, PLL + 0x1b0};
    if (plain.count(off)) return Plain;
    if (within(off, 0x1000, 0x1494)) {
        static const std::set<u32> top = {0x1028, 0x12ac, 0x12b4, 0x12bc, 0x12c4, 0x12f4, 0x12f8};
        return top.count(off) ? Config : Plain;
    }
    if (within(off, VBIF, VBIF + 0x1040)) return within(off, VBIF + 4, VBIF + 0x190) || within(off, VBIF + 0x550, VBIF + 0x5d0) || off == VBIF + 0x200 ? Config : Plain;
    if (within(off, 0x55000, 0x56700) || within(off, 0x56790, 0x56800)) return Plain;       // the rest of the DSPP: not used, not read
    if (within(off, CTL + 0x100, CTL + 0x12c) || off == CTL + 0x20 || within(off, CTL + 0x28, CTL + 0x40) || within(off, CTL + 0xd0, CTL + 0xe4) || off == CTL + 0xc4 ||
        off == CTL + 0xcc || off >= CTL + 0x13c) if (within(off, CTL, CTL + 0x204)) return Plain;
    if ((within(off, 0x81104, 0x8111c) || within(off, 0x81204, 0x8121c))) return Plain;     // encoder interrupts and status
    if (within(off, DSI, DSI + 0x400)) {                                                    // named in Linux's dsi.xml or the stock dsi_ctrl_reg.h
        static const std::set<u32> named = {0x04, 0x10, 0x14, 0x18, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x3c, 0x40, 0x44, 0x54, 0x5c, 0x60, 0x64, 0x84, 0x88, 0x8c,
            0xac, 0xb0, 0xb8, 0xbc, 0xc4, 0xc8, 0xcc, 0x11c, 0x10c, 0x124, 0x130, 0x144, 0x160, 0x164, 0x168, 0x16c, 0x170, 0x174, 0x178, 0x194, 0x1cc, 0x1d0,
            0x1e8, 0x1f0, 0x1f8, 0x1fc, 0x2a0, 0x2a4, 0x2a8, 0x2ac, 0x2b4, 0x2bc};
        return named.count(off - DSI) ? Config : Plain;
    }
    if (within(off, PLL, PLL + 0x264)) {                                                    // dsi_pll_commit(), _config_hzindep_reg(), _ssc_commit()
        static const std::set<u32> pll = {0x154, 0xbc, 0xe0, 0xe4, 0xe8, 0xec, 0x158, 0x194, 0x250, 0x248, 0x258, 0x240, 0x18, 0x04, 0x10, 0x20, 0x24, 0x44, 0x68, 0x78,
            0xa8, 0xb8, 0xc8, 0x160, 0x168, 0x170, 0x178, 0x190, 0x90, 0x94, 0x260, 0x120, 0x124, 0x128, 0x12c, 0x130, 0x134, 0x150};
        return pll.count(off - PLL) ? Config : Plain;
    }
    if (within(off, PHY, PHY + 0x200)) {                                                    // dsi_7nm_phy_enable()
        const u32 o = off - PHY;
        return o == 0x10 || o == 0x14 || o == 0x18 || within(o, 0x20, 0x44) || within(o, 0xa0, 0xa8) || within(o, 0xb0, 0x118) || o == 0x1b0 ? Config : Plain;
    }
    if (within(off, PHY + 0x200, PHY + 0x480)) return (off - PHY) % 0x80 < 0x1c ? Config : Plain;
    return Config;
}

struct Access {bool write; u32 off, value;};
static struct Chip {
    std::map<u32, u32> r, gold;
    std::map<u32, u32> active;          // of a clock source: the setting it runs with
    bool rail = true, closed = false, calibrated[2] = {true, true}, steady[2] = {true, true};   // steady: calibrated before it was started
    bool halted = false, refUp = true, linkLock = true, locked[2] = {true, true}, domain[2] = {true, true};
    u32 axi[2] = {3, 1};
    unsigned frameLeft = 0, slow = 0, accesses = 0, refuseAt = 0;
    std::set<u32> stuck;                // whose state does not change any more
    std::vector<Access> writes;
} c;
static std::vector<std::string> trail;
static void show() {for (auto &s : said) printf("  %s", s.c_str()); size_t n = c.writes.size(); for (size_t i = n > 12 ? n - 12 : 0; i < n; i++) printf("  write %x=%x\n", c.writes[i].off, c.writes[i].value);}

static u32 cc(u32 o) {return c.r[CC + o];}
static bool pllOut(unsigned p) {return c.locked[p] && c.steady[p] && (cc(0x1000 * p) & 1) && (cc(0x1000 * p + 0x18) & 7);}
static bool source(u32 rcg, u32 cfg) {      // the clock that this setting asks for
    const u32 from = cfg >> 8 & 7;
    if (!from) return true;                  // the crystal
    if (rcg == 0x80ec || rcg == 0x8104 || rcg == 0x8324) return from == 1 ? rcg != 0x8324 && pllOut(0) : (from == 4 || from == 6) && pllOut(1);
    NEED(rcg == 0x80bc || rcg == 0x8134 || rcg == 0x816c);
    return (from == 1 || from == 2) && c.linkLock && (c.r[PHY + 0x14] & 0x20) && c.domain[0];
}
static const std::map<u32, u32> parent = {{0x8004, 0x80bc}, {0x800c, 0x80ec}, {0xa004, 0x80ec}, {0x801c, 0x80ec}, {0xa014, 0x80ec}, {0x8014, 0x8104}, {0xa00c, 0x8104},
    {0x8024, 0x811c}, {0xa01c, 0x811c}, {0x8028, 0x8134}, {0x802c, 0x8134}, {0x8038, 0x816c}, {0x80a4, 0x8324}, {0xa020, 0x8324}, {0xc004, 0x8324},
    {0xc008, 0}, {0xc00c, 0}, {0xe05c, 0}, {0xe078, 0}};
static bool isRcg(u32 o) {for (auto &p : parent) if (p.second == o && o) return true; return o == 0xe044 || o == 0xe060;}
static std::map<u32, bool> runs;             // branches
static void settle() {
    for (auto &p : parent) if (!c.stuck.count(CC + p.first)) {
        const u32 o = p.first;
        const bool second = within(o, 0xa000, 0xb000);
        runs[o] = c.rail && (cc(o) & 1) && (!p.second || source(p.second, c.active[p.second])) && (second ? c.domain[1] : o == 0xc004 || !p.second || c.domain[0]);
    }
}
static void reachable(u32 off) {
    if (!c.rail) {printf("%x with the rail off\n", off); NEED(!"rail");}
    if (off >= CC) return;                    // the GCC's bus clock stays on
    if (!c.domain[0] || !runs[0x80a4] || c.closed == false) {
        if (!c.domain[0] || !runs[0x80a4]) {printf("%x without power or bus clock\n", off); NEED(!"power");}
    }
    if ((off >= 0x1000 && off < DSI) || off >= VBIF) if (!runs[0x800c]) {printf("%x without the MDP clock\n", off); NEED(!"mdp clock");}
}
static bool refused() {return ++c.accesses == c.refuseAt;}
// In which order things are written. After a write that the bus refused the next ones still come, up to the end of the step.
#define ORDER(x) NEED((c.refuseAt && c.accesses >= c.refuseAt) || (x))
static u32 look(u32 off) {
    if (off >= CC) {
        const u32 o = off - CC;
        if (o < 0x2000) {
            const unsigned p = o >> 12;
            if (!(o & 0xfff)) return (c.r[off] & 0x7ffffeffu) | (c.locked[p] ? 1u << 31 : 0) | (c.calibrated[p] ? 0 : 1u << 8);
            return c.r[off];
        }
        if (parent.count(o)) return (c.r[off] & 0x7fffffffu) | (runs[o] ? 0 : 1u << 31);
        if (o == 0x9000 || o == 0xb000) return (c.r[off] & 0x7fffffffu) | (c.domain[o == 0xb000] ? 1u << 31 : 0);
        if (isRcg(o)) {
            bool on = c.r[off] & 2;
            for (auto &p : parent) on = on || (p.second == o && runs[p.first]);
            return (c.r[off] & 0x7fffffffu) | (on ? 0 : 1u << 31);
        }
        return c.r[off];
    }
    if (off == DSI + 8) return c.frameLeft && (c.stuck.count(off) || c.frameLeft--) ? 4 : 0;
    if (off == VBIF + 0x204) {
        if (c.slow) --c.slow;
        else if (!c.stuck.count(off)) c.halted = (c.r[VBIF + 0x200] & 1) && (c.r[0x12ac] & 1);
        return c.halted;
    }
    if (off == PHY + 0x140) return c.refUp;
    if (off == PLL + 0x1b0) return c.linkLock;
    if (off == INTF + 0xac) return unsigned(ns / 1000);   // counts
    return c.r[off];
}
static bool goldenPll(u32 base, bool link) {
    for (auto &g : c.gold) if (within(g.first, base, base + (link ? 0x264 : 0x3c)) && role(g.first) == Config && !(!link && g.first == base + 0x18) && c.r[g.first] != g.second) return false;
    return true;
}
static void lose(bool domain0, bool domain1);
static void store(u32 off, u32 v) {
    c.writes.push_back({true, off, v});
    if (off >= CC) {
        const u32 o = off - CC;
        c.r[off] = v;
        if (o < 0x2000) {
            const unsigned p = o >> 12;
            const u32 b = CC + 0x1000 * p;
            const bool run = (c.r[b + 4] & 1) && (c.r[b] & 4);
            if (c.stuck.count(b)) return;
            if (run && !c.locked[p]) {ORDER(goldenPll(b, false)); c.steady[p] = c.calibrated[p]; c.locked[p] = c.calibrated[p] = true;}
            if (!run && c.locked[p]) {
                ORDER(!(c.r[b] & 1));          // its output is off first
                for (u32 rcg : {0x80ecu, 0x8104u, 0x8324u}) ORDER((c.active[rcg] >> 8 & 7) == 0 || source(rcg, c.active[rcg]) || (rcg != 0x8324 && !c.domain[0]) || p != ((c.active[rcg] >> 8 & 7) != 1));
                c.locked[p] = false;
            }
        }
        if (isRcg(o) && (v & 1)) {
            const bool ok = source(o, c.r[off + 4]) && source(o, c.active[o]);
            if (ok && !c.stuck.count(off)) {c.active[o] = c.r[off + 4]; c.r[off] &= ~1u;}
        }
        if (o == 0x9000 || o == 0xb000) {
            const unsigned d = o == 0xb000;
            const bool want = !(v & 1);
            if (want != c.domain[d] && !c.stuck.count(off)) {
                if (!want) {
                    settle();
                    if (!d) ORDER(c.halted && !(c.r[DSI + 4]) && !(c.r[PHY + 0x3c] & 1) && !runs[0x800c] && !runs[0x80a4] && !runs[0x8028] && !runs[0x8004] && !(c.axi[0] & 1) && !(c.axi[1] & 1) && !c.domain[1]);
                    else ORDER(!runs[0xa004] && !runs[0xa020] && !runs[0xa01c]);
                } else ORDER((c.axi[0] & 1) && (!d || c.domain[0]));
                c.domain[d] = want;
                if (!want) lose(!d, d);
            }
        }
        settle();
        return;
    }
    NEED(off != CTL + 0x1c && off != CTL + 0x30 && off != 0x1014 && off != 0x1018);   // no start, no reset, no interrupt word
    if (off == CTL + 0x18) {
        for (auto &g : c.gold) if (role(g.first) == Config && g.first < DSI && g.first != INTF + 0x2b4 && c.r[g.first] != g.second) {printf("flush before %x\n", g.first); NEED(!"flush");}
        ORDER(v == (1u | 1u << 6 | 1u << 17 | 1u << 22 | 1u << 31 | (c.gold[0x56700] ? 1u << 29 : 0)) && c.r[CTL + 0x104] == c.gold[CTL + 0xe8] && c.r[CTL + 0x110] == 2);
    }
    if (off == INTF + 0x2b4) ORDER(!v || c.r[CTL + 0x18]);          // frames start again last of all
    if (off == DSI + 0x118 && (v & 1)) ORDER(!(c.r[DSI + 4] & 1) && c.r[DSI + 0x11c] == 0x23f);
    if (off == DSI + 4 && (v & 1)) ORDER(c.linkLock && runs[0x8028] && runs[0x8004]);
    c.r[off] = v;
    if (off == PHY + 0x1ac && !c.stuck.count(PHY + 0x140)) c.refUp = v & 1;
    if (off == PHY + 0x3c || off == PLL + 0x28 || off == PHY + 0x24) {
        const bool run = (c.r[PHY + 0x3c] & 1) && c.r[PLL + 0x28] == 0xc0 && (c.r[PHY + 0x24] & 0x20);
        if (run != c.linkLock && !c.stuck.count(PLL + 0x1b0)) {
            if (run) ORDER(c.refUp && goldenPll(PLL, true));
            c.linkLock = run;
        }
    }
    settle();
}
// While the rail may go nothing is touched any more, and before the first touch of the way up it may not go.
extern "C" int pong_touch_ld32(uintptr_t a, u32 *out) {
    NEED(!pong_dispcold_off());
    if (refused()) return 1;
    if (a == 0x13700c || a == 0x137014) {*out = c.axi[a == 0x137014]; return 0;}
    const u32 off = u32(a - 0xae00000);
    if (off & 3 || role(off) == Never) {printf("read of %x\n", off); NEED(!"nobody reads this word");}
    reachable(off);
    ns += 200;
    *out = look(off);
    return 0;
}
extern "C" int pong_touch_st32(uintptr_t a, u32 v) {
    NEED(!pong_dispcold_off());
    if (refused()) return 1;
    if (a == 0x13700c || a == 0x137014) {
        u32 &w = c.axi[a == 0x137014];
        NEED(((w ^ v) & ~1u) == 0);
        if (!(v & 1) && (w & 1)) NEED(c.halted);
        w = v;
        return 0;
    }
    const u32 off = u32(a - 0xae00000);
    if (off & 3 || role(off) == Never) {printf("write of %x\n", off); NEED(!"nobody writes this word");}
    reachable(off);
    ns += 100;
    store(off, v);
    return 0;
}
// What the domain or the rail had is gone. Other values than before, so that every word has to be written again.
static u32 junk(u32 off) {return off * 0x9e3779b1u | 1u;}
static bool retained;                          // the domains keep their registers while the rail stays
static void lose(bool domain0, bool) {
    if (!domain0 || retained) return;
    for (auto &w : c.r) if (w.first < CC && w.first && w.first != 0x58 && w.first != DSI) w.second = role(w.first) == Config && w.first != DSI + 4 && w.first != DSI + 0x11c && w.first != INTF + 0x2b4 ? junk(w.first) : 0;
    c.halted = c.linkLock = false;
    c.refUp = false;
}
static void railOff() {
    NEED(pong_dispcold_off() && c.closed && !c.domain[0] && !c.domain[1] && !c.locked[0] && !c.locked[1] && !(c.axi[0] & 1));
    c.rail = false;
    const bool kept = retained;
    retained = false;
    lose(true, true);
    retained = kept;
    for (auto &w : c.r) if (w.first >= CC) w.second = (w.first & 0xffff) == 0x9000 || (w.first & 0xffff) == 0xb000 ? 1 : 0;
    for (auto &a : c.active) a.second = 0;
    c.calibrated[0] = c.calibrated[1] = false;
    settle();
}
static void railOn() {c.rail = true; settle();}

// ---- as the firmware and our driver leave it
struct Handoff {bool second, busFromPll, colour, hwDomain;};
static void handoff(const Handoff &h) {
    c = {};
    said.clear();
    runs.clear();
    for (const Span &s : known) for (u32 o = s.off; o < s.off + s.bytes; o += 4) c.r[o] = role(o) == Config ? o * 0x01000193u ^ 0x5a5a5a5au : 0;
    for (u32 o = 0; o < 0x3c; o += 4) c.r[CC + o] = c.r[CC + 0x1000 + o] = o < 0x10 ? 0 : 0x20000000u + o;
    for (u32 o : clockWords) c.r[CC + o] = 0;
    for (u32 p : {0u, 0x1000u}) {c.r[CC + p] = 5; c.r[CC + p + 4] = 1; c.r[CC + p + 0x18] = 0x107;}
    if (!h.busFromPll) {c.r[CC + 0x1000] = c.r[CC + 0x1004] = 0; c.r[CC + 0x1018] = 0; c.locked[1] = false;}
    for (auto &p : parent) c.r[CC + p.first] = within(p.first, 0xa000, 0xb000) ? h.second : 1;
    c.r[CC + 0xa020] = 1;                     // on this phone also without its domain; then it stands
    c.r[CC + 0x8014] = 0;                     // the rotator is not used
    c.r[CC + 0xa00c] = 0;
    c.r[CC + 0x80f0] = 0x105; c.r[CC + 0x8108] = 0x105; c.r[CC + 0x8328] = h.busFromPll ? 0x607 : 0;
    c.r[CC + 0x80c0] = 0x2101; c.r[CC + 0x80c4] = 1; c.r[CC + 0x80c8] = 0xfd; c.r[CC + 0x80cc] = 0xfc;
    c.r[CC + 0x8138] = 0x201; c.r[CC + 0x814c] = 1; c.r[CC + 0xf000] = 0x10;
    c.r[CC + 0x9000] = 0x800 | (h.hwDomain ? 2 : 0); c.r[CC + 0xb000] = h.second ? 0x800 : 0x801;
    c.domain[1] = h.second;
    for (u32 o : {0x80bcu, 0x80ecu, 0x8104u, 0x811cu, 0x8134u, 0x816cu, 0x8324u, 0xe044u, 0xe060u}) c.active[o] = c.r[CC + o + 4];
    c.r[DSI + 4] = 0x1f5; c.r[DSI] = 0x20060000; c.r[DSI + 0x110] = 0xa223aa03; c.r[DSI + 0x11c] = 0x23f; c.r[DSI + 0x5c] = 0x096c00b4; c.r[DSI + 0x2a8] = 0x3901;
    c.r[PHY + 0x24] = 0x7f; c.r[PHY + 0x3c] = 1; c.r[PHY + 0x1c] = 1; c.r[PHY + 0x1ac] = 1; c.r[PHY + 0x14] = 0x20 | 1; c.r[PHY + 0x30] = 4; c.r[PLL + 0x28] = 0xc0;
    for (u32 o : {0x4u, 0x8u, 0xcu, 0x10u, 0x24u}) c.r[CTL + o] = 0;
    c.r[CTL + 0xf4] = 2; c.r[CTL + 0xfc] = 1u << 16; c.r[CTL + 0xe4] = 0; c.r[CTL + 0xe8] = 3;
    c.r[INTF + 0x284] = 1; c.r[INTF + 0x288] = 0x180042; c.r[INTF + 0x2b4] = 0x80000001; c.r[VBIF + 0x200] = 0; c.r[0x12ac] = 0;
    c.r[0x1010] = 0x100; c.r[0x1014] = c.r[0x1018] = 0x11;   // interrupts that wait
    for (u32 o = 0x56700; o < 0x56790; o += 4) c.r[o] = h.colour ? 0x100 + o : 0;
    c.gold = c.r;
    c.frameLeft = 3; c.slow = 2;
    settle();
}
static bool same(const char *when) {
    bool ok = true;
    for (auto &g : c.gold) if (role(g.first) == Config && (c.r[g.first] ^ g.second) & (g.first >= CC ? 0x7fffffffu : ~0u)) {printf("%s: %x was %x, is %x\n", when, g.first, g.second, c.r[g.first]); ok = false;}
    for (auto &p : parent) if ((c.gold[CC + p.first] & 1) && !runs[p.first] && (p.first != 0xa020 || c.domain[1])) {printf("%s: clock %x stands\n", when, p.first); ok = false;}
    if (!c.linkLock || c.r[DSI + 4] != 0x1f5 || c.r[PHY + 0x1c] != 1 || c.halted != (c.r[VBIF + 0x200] & 1) || !(c.axi[0] == 3 && c.axi[1] == 1)) {printf("%s: link or port\n", when); ok = false;}
    return ok;
}

// ---- its neighbours
static int panel = 3;
static bool busy;
extern "C" int pong_panel_get(int i) {assert(i == 4); return panel;}
extern "C" bool pong_dpu_power(bool on) {if (!on && busy) return false; c.closed = !on; return true;}

#include "PongDispCold.inc"

// The sysctls, called as root or not.
struct Req {const void *newptr; size_t newlen; std::string said; int value;};
static bool root = true;
static int withSleep;
extern "C" int pong_sleep_display(int set, int on) {if (set) withSleep = on; return withSleep;}
#define SYSCTL_HANDLER_ARGS (int *oidp, void *arg1, int arg2, Req *req)
#define SYSCTL_PROC(...)
#define LCK_GRP_DECLARE(a, b) int a
#define LCK_MTX_DECLARE(a, b) bool a
static void lck_mtx_lock(bool *l) {assert(!*l); *l = true;}
static void lck_mtx_unlock(bool *l) {assert(*l); *l = false;}
static int kauth_cred_get() {return 0;}
static bool kauth_cred_issuser(int) {return root;}
static int SYSCTL_OUT(Req *q, const char *t, size_t n) {assert(n == strlen(t) + 1); q->said = t; return 0;}
static int SYSCTL_IN(Req *q, void *to, size_t n) {memcpy(to, q->newptr, n); return 0;}
static int sysctl_handle_int(int *, int *v, int, Req *q) {if (q->newptr) *v = q->value; return 0;}
#include "PongDispColdControl.inc"
static int order(const char *text) {Req q{text, strlen(text)}; return cold(nullptr, nullptr, 0, &q);}
static std::string answer() {Req q{}; NEED(!cold(nullptr, nullptr, 0, &q)); return q.said;}

static std::string line() {char b[1100]; int n = pong_dispcold_line(b, sizeof b); NEED(n == int(strlen(b)) && n < 1099); return b;}
static bool says(const char *what) {return line().find(what) != std::string::npos;}
static void good() {
    c.halted = c.r[VBIF + 0x200] & 1;
    NEED(same("after") && !c.closed && says("on, blocks"));
}
static void fresh(const Handoff &h) {   // and the driver as after a boot
    handoff(h);
    gState = Runs; gLinkDown = false; gHave = gRebuilds = 0; panel = 3; busy = false;
}
static const Handoff all[] = {{false, true, false, false}, {true, true, true, true}, {false, false, true, true}, {true, false, false, false}};

int main() {
    unsigned cases = 0;
    // The normal way, with the rail off, with only the domains off, and with domains that keep their registers. Twice without light in between:
    // then what the rebuild wrote still waits for a frame.
    for (const Handoff &h : all) for (int loss = 0; loss < 3; ++loss) {
        fresh(h);
        retained = loss == 2;
        for (int round = 0; round < 5; ++round) {
            c.writes.clear();
            NEED(!pong_dispcold_store() && c.writes.empty()); good();
            NEED(!pong_dispcold_save() && c.closed && says("off, blocks"));
            if (!loss) {railOff(); ns += 3600000000000ull; NEED(!pong_dispcold_save()); railOn();}
            NEED(pong_dispcold_store() == -2);
            NEED(pong_dispcold_restore() == 1); good();
            NEED(says("wrong=0") && !says("FAILED"));
            NEED(!pong_dispcold_restore());
            if (round != 1 && round != 2) c.r[CTL + 0x18] = c.r[CTL + 0x104] = c.r[CTL + 0x110] = c.r[CTL + 0x13c] = 0;   // the next frame takes it all over
            c.frameLeft = 2; c.slow = 1;
            ++cases;
        }
        if (&h == all && !loss) printf("     %s\n", line().c_str());
    }
    retained = false;
    printf("PASS %u sleeps: every configuration word, clock and PLL is back\n", cases);

    // A word that the firmware set and the rebuild leaves alone is named.
    fresh(all[0]);
    c.r[0x1010] = c.gold[0x1010] = 0x1234;
    NEED(!pong_dispcold_save()); railOff(); railOn(); NEED(pong_dispcold_restore() == 1); good();
    bool named = false;
    for (auto &s : said) named = named || s == "pong-dispcold: left top+10 stored 1234 reads 0\n";
    NEED(named && says("wrong=0 left="));
    puts("PASS a word that only the firmware sets shows up in the log");

    // Refused, and nothing was written.
    struct {const char *what; std::function<void()> spoil;} refusals[] = {
        {"the panel does not sleep", [] {panel = 2;}}, {"the display driver is busy", [] {busy = true;}},
        {"a display clock is off", [] {c.r[CC + 0x8028] = 0; settle();}},
        {"power domain is off", [] {c.domain[0] = false; c.r[CC + 0x9000] = 1; settle();}},
        {"the panel's link is off", [] {c.r[DSI + 4] = 0x1f0;}}, {"the link's PLL is off", [] {c.r[PHY + 0x3c] = 0;}},
        {"another path", [] {c.r[CTL + 0x4] = 1;}}, {"another path", [] {c.r[CTL + 0x24] = 1;}}, {"another path", [] {c.r[CTL + 0xfc] = 3u << 16;}}, {"another path", [] {c.r[CTL + 0xe4] = 1;}},
        {"another path", [] {c.r[CTL + 0xe8] = 7;}}, {"another path", [] {c.r[CTL + 0xf4] = 4;}},
        {"a frame waits", [] {c.r[CTL + 0x18] = 1u << 7;}}, {"a frame waits", [] {c.r[CTL + 0x18] = 1u << 29; c.r[0x56700] = 0;}}, {"a frame waits", [] {c.r[CTL + 0x1c] = 1;}},
        {"a display PLL that others run", [] {c.r[CC + 0x18] |= 1u << 25;}}};
    for (auto &x : refusals) {
        fresh(all[1]); x.spoil();
        NEED(pong_dispcold_save() == -2 && c.writes.empty() && !c.closed && says(x.what) && !pong_dispcold_restore() && c.writes.empty());
    }
    puts("PASS refused without a write: panel lit, driver busy, clocks, link, other paths");

    // A status that does not change, on the way down and on the way up.
    std::vector<u32> bits = {DSI + 8, VBIF + 0x204, PHY + 0x140, PLL + 0x1b0, CC, CC + 0x1000, CC + 0x9000, CC + 0xb000};
    for (auto &p : parent) bits.push_back(CC + p.first);
    for (u32 o : {0x80bcu, 0x80ecu, 0x8104u, 0x811cu, 0x8134u, 0x816cu, 0x8324u}) bits.push_back(CC + o);
    unsigned undone = 0, half = 0, unnoticed = 0, late = 0;
    for (const Handoff &h : all) for (u32 bit : bits) {
        fresh(h);
        c.stuck = {bit};
        int rc = pong_dispcold_save();
        NEED(!rc || rc == -3 || rc == -4);
        if (rc == -3) {
            ++undone;
            NEED(says("FAILED") && !c.closed);
            if (bit == DSI + 8 || bit == VBIF + 0x204) for (auto &w : c.writes) NEED(w.off < DSI || w.off >= VBIF);   // the link was left alone
            c.stuck.clear(); settle(); good();
            c.r[CTL + 0x18] = 0; c.frameLeft = 1;
            rc = pong_dispcold_save(); NEED(!rc);
            NEED(pong_dispcold_restore() == 1); good();
            continue;
        }
        if (rc == -4) {++half; NEED(c.closed && says("half off") && pong_dispcold_save() == -4);} else ++unnoticed;
        c.stuck.clear(); settle();
        NEED(pong_dispcold_restore() == 1); good();
        // up
        c.r[CTL + 0x18] = 0; c.frameLeft = 0;
        NEED(!pong_dispcold_save()); railOff(); railOn();
        c.stuck = {bit};
        rc = pong_dispcold_restore();
        if (rc < 0) {++late; NEED(c.closed && says("FAILED") && pong_dispcold_save() == -4 && pong_dispcold_restore() == -1 && !pong_dispcold_off());}
        c.stuck.clear(); settle();
        NEED(pong_dispcold_restore() == (rc < 0)); good();
    }
    // The way up alone, for those the way down already stops at.
    for (const Handoff &h : all) for (u32 bit : bits) {
        fresh(h);
        NEED(!pong_dispcold_save()); railOff(); railOn();
        c.stuck = {bit};
        const int rc = pong_dispcold_restore();
        if (rc < 0) {++late; NEED(c.closed && says("FAILED"));}
        c.stuck.clear(); settle();
        if (rc < 0) NEED(pong_dispcold_restore() == 1);
        good();
    }
    NEED(undone > 30 && late > 60);
    printf("PASS a status that does not change: %u put back at once, %u half off, %u passed, %u on the way up, all right after the next try\n", undone, half, unnoticed, late);

    // Each access refused once by the bus.
    unsigned total = 0, tried = 0;
    fresh(all[1]); NEED(!pong_dispcold_save()); NEED(pong_dispcold_restore() == 1); total = c.accesses;
    for (unsigned n = 1; n <= total; n += n > 40 && n < kTotal ? 97 : n > total - kTotal ? 61 : 1) {
        fresh(all[1]); c.refuseAt = n; ++tried;
        const int rc = pong_dispcold_save();
        if (n < kTotal) NEED(rc == -2 && !c.closed && c.writes.empty() && !pong_dispcold_restore());
        if (rc == -2 || rc == -3) {good(); continue;}
        NEED(rc == 0 || rc == -4);
        const int up = pong_dispcold_restore();
        if (up < 0) {NEED(c.closed); NEED(pong_dispcold_restore() == 1);}
        good();
    }
    printf("PASS %u of %u accesses refused by the bus, one at a time\n", tried, total);

    // Block by block, also with a lit panel. The numbers end where the list ends.
    fresh(all[0]); panel = 2;
    char text[240];
    unsigned n = 0;
    for (; !pong_dispcold_block(n, text, sizeof text); ++n) if (!n) printf("     %s\n", text);
    NEED(n == kCount && c.writes.empty() && pong_dispcold_block(n, text, sizeof text) == -1 && !c.closed);
    panel = 3; NEED(!pong_dispcold_save() && pong_dispcold_block(0, text, sizeof text) == -2 && pong_dispcold_restore() == 1);
    printf("PASS %u blocks one at a time\n", n);

    // kern.pong_dispcold and kern.pong_sleep_display.
    fresh(all[0]);
    root = false; NEED(order("1") == EPERM && order("3") == EPERM); root = true;
    for (const char *bad : {"", "4", "-1", "12", "b", "bx", "b1x", "x", "12345678"}) NEED(order(bad) == EINVAL);
    NEED(order("b53") == ERANGE && order("b999") == ERANGE && !order("b52") && answer().find("block 52 of 53 ctl0 ae16000+204") != std::string::npos);
    NEED(c.writes.empty() && !order("1") && c.writes.empty() && !order("0") && c.writes.empty());
    NEED(!order("2") && !c.closed); good(); c.r[CTL + 0x18] = 0;
    NEED(!order("3") && c.closed && answer().find("off, ") == 0 && order("1") == EBUSY && order("b1") == EBUSY && !order("3") && !order("0")); good();
    c.r[CTL + 0x18] = 0; panel = 2; NEED(order("2") == EBUSY && order("1") == EBUSY); panel = 3;
    c.stuck = {VBIF + 0x204}; c.halted = false; NEED(order("3") == EIO && !c.closed && answer().find("did not halt at b0204") != std::string::npos); c.stuck.clear();
    Req q{}; q.newptr = &q; q.value = 2; NEED(with_sleep(nullptr, nullptr, 0, &q) == EINVAL); q.value = 1; NEED(!with_sleep(nullptr, nullptr, 0, &q) && withSleep == 1);
    puts("PASS the switches");
    puts("ALL PASS");
}
