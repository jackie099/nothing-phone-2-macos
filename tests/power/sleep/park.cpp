// PongUfsPark.h against a model of the controller, its clocks and the link: every way in which a command can fail, at every place.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include "PongUfsPark.h"
using namespace PongUfsPark;
#define CHECK(x) do {if (!(x)) {printf("FAIL line %d: %s (case %s)\n", __LINE__, #x, what); exit(1);}} while (0)
static const char *what = "";

enum Fault {None, Silent, Refused, NoEnd, BadEnd, Faults};
struct Model {
    uint32_t is = 0, ie = 0x1234, ahit = 0xc0a, hcs = 0x10f, cfg1 = 1u << 26 | 0x55, args[3] = {}, entered = 7, left = 7;
    uint32_t gccWord[0x100 / 4] = {}, before[0x100 / 4] = {};
    uint64_t now = 0, slow = 0;   // slow: a clock needs so long to run
    bool sleeps = true;           // automatic hibernate had put the link to sleep
    unsigned commands = 0, faultAt = ~0u, faultFor = 1; Fault fault = None;
    uint64_t since[0x100 / 4] = {};
    Model() {
        for (const Branch &b : kBranches) {gccWord[b.off / 4] = b.mux ? 1 : 3; if (b.mux) gccWord[b.mux / 4] = 0x10;}   // hardware gates the others itself (bit 1)
        memcpy(before, gccWord, sizeof before);
    }
    bool on(uint32_t off) const {return gccWord[off / 4] & 1;}
    bool clocked() const {for (const Branch &b : kBranches) if (!on(b.off) || (b.mux && gccWord[b.mux / 4] & 3)) return false; return cfg1 >> 26 & 1;}
    uint64_t us() {return now += 1;}
    void waitUs(uint32_t n) {now += n;}
    uint32_t hc(uint32_t off) {
        CHECK(on(kAhb));   // an access without the bus clock never ends
        switch (off) {
        case kIs: return is; case kIe: return ie; case kAhit: return ahit; case kHcs: return hcs; case kDbr: return doorbell; case kTaskDbr: return tasks; case kCfg1: return cfg1;
        case kArg2: return args[1]; case kArg3: return args[2]; case kH8Enter: return entered; case kH8Exit: if (!ahit && left < entered) {++left; sleeps = false;} return left;
        }
        CHECK(!"an unknown register"); return 0;
    }
    uint32_t doorbell = 0, tasks = 0;
    void hc(uint32_t off, uint32_t v) {
        CHECK(on(kAhb));
        switch (off) {
        case kIs: is &= ~v; return; case kIe: ie = v; return; case kAhit: ahit = v; return; case kCfg1: CHECK((v ^ cfg1) == kDevRefClk && sleeps); cfg1 = v; return;
        case kArg1: args[0] = v; return; case kArg2: args[1] = v; return; case kArg3: args[2] = v; return;
        case kUicCmd: command(v); return;
        }
        CHECK(!"an unknown register");
    }
    void command(uint32_t c) {
        CHECK(clocked() && !ie && !ahit);   // the link moves only with every clock, and nobody else handles its interrupts
        const unsigned n = commands++;
        const Fault f = n >= faultAt && n < faultAt + faultFor ? fault : None;
        if (f == Silent) return;
        is |= kIsUicDone;
        if (f == Refused) {args[1] = 1; return;}
        if (c == kDmeGet) {CHECK(args[0] == kTxState); args[2] = sleeps ? 1 : 2; return;}
        CHECK(c == kDmeHibernateEnter || c == kDmeHibernateExit);
        const bool enter = c == kDmeHibernateEnter;
        if (enter == sleeps) {args[1] = 1; return;}     // it is there already
        if (f == NoEnd) return;
        hcs = (hcs & ~0x700u) | (f == BadEnd ? 5u : 1u) << 8;
        if (f != BadEnd) sleeps = enter;
        is |= enter ? kIsHibernateEnter : kIsHibernateExit;
    }
    uint32_t gcc(uint32_t off) {
        for (const Branch &b : kBranches) if (off == b.off) return gccWord[off / 4] | (gccWord[off / 4] & 1 && now >= since[off / 4] + slow ? 0 : 1u << 31);
        for (const Branch &b : kBranches) if (b.mux && off == b.mux) return gccWord[off / 4];
        CHECK(!"an unknown clock"); return 0;
    }
    void gcc(uint32_t off, uint32_t v) {
        bool known = false;
        for (const Branch &b : kBranches) {
            if (off == b.off) {
                known = true;
                CHECK(sleeps);   // the link never loses a clock while it is awake
                if (b.mux && !(v & 1)) CHECK((gccWord[b.mux / 4] & 3) == 2);   // from the crystal before it stops
                if (!(gccWord[off / 4] & 1) && v & 1) since[off / 4] = now;
                gccWord[off / 4] = v & 0x7fffffff;
            } else if (b.mux && off == b.mux) {known = true; gccWord[off / 4] = v;}
        }
        CHECK(known);
        if (off == kAhb && !(v & 1)) for (const Branch &b : kBranches) if (b.off != kAhb) CHECK(!on(b.off));   // last off
    }
};
static bool same(const Model &m) {
    for (const Branch &b : kBranches) if (m.gccWord[b.off / 4] != m.before[b.off / 4] || (b.mux && m.gccWord[b.mux / 4] != m.before[b.mux / 4])) return false;
    return m.ie == 0x1234 && m.ahit == 0xc0a && m.cfg1 == (1u << 26 | 0x55);
}

int main() {
    unsigned cases = 0;
    for (int stop = 0; stop < 2; ++stop) {
        what = "all well";
        Model m; State s = {}; m.entered = 8;
        CHECK(!park(m, s, stop) && m.sleeps && !m.ie && !m.ahit);
        for (const Branch &b : kBranches) CHECK(m.on(b.off) == !stop);
        CHECK(!!(m.cfg1 >> 26 & 1) == !stop);
        CHECK(park(m, s, stop) == -10);
        CHECK(!unpark(m, s) && !m.sleeps && same(m) && unpark(m, s) == 1);
        CHECK(!park(m, s, stop) && !unpark(m, s) && same(m)); ++cases;   // and again

        what = "refusals";
        for (int k = 0; k < 4; ++k) {
            Model r; State t = {}; r.sleeps = false;
            if (k == 0) r.doorbell = 4; else if (k == 1) r.tasks = 1; else if (k == 2) r.hcs &= ~1u; else r.hcs = 0;
            const int rc = park(r, t, stop);
            CHECK(rc == (k < 2 ? -11 : -12) && !r.commands && same(r) && unpark(r, t) == 1 && same(r)); ++cases;
        }
        // Every fault at every command, once and for good. Whatever happens: no register without its clock, everything as before, and a link that
        // is not awake afterwards is never called one that is.
        for (int f = Silent; f < Faults; ++f) for (unsigned at = 0; at < 8; ++at) for (unsigned times : {1u, 2u, 1000u}) {
            char name[60]; snprintf(name, sizeof name, "stop %d fault %d at %u for %u", stop, f, at, times); what = name;
            Model r; State t = {}; r.sleeps = false; r.fault = Fault(f); r.faultAt = at; r.faultFor = times;
            const int p = park(r, t, stop);
            if (p) CHECK(!t.parked && same(r)); else CHECK(r.sleeps);
            const int back = unpark(r, t);
            CHECK(same(r));
            if (back >= 0) CHECK(!r.sleeps && (r.hcs & kLinkUp) == kLinkUp);
            if (times == 1) CHECK(back >= 0 || f == Silent || f == NoEnd || f == BadEnd);
            ++cases;
        }
    }
    {
        what = "a clock that is slow, and one that never runs";
        Model m; State s = {}; m.sleeps = false; m.slow = 100;
        CHECK(!park(m, s, true) && !unpark(m, s) && same(m));
        Model n; State t = {}; n.sleeps = false;
        CHECK(!park(n, t, true)); n.slow = 1u << 30; CHECK(unpark(n, t) <= -20 && same(n)); cases += 2;
    }
    {
        what = "the link broke while asleep";
        Model m; State s = {}; m.sleeps = false;
        CHECK(!park(m, s, true)); m.hcs &= ~1u; CHECK(unpark(m, s) == -6 && same(m)); ++cases;
    }
    printf("PASS the flash in a deep sleep: %u cases\n", cases);
}
