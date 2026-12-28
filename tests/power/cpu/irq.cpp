// An interrupt that never ends: the loop of ArmCpu::interrupt on a made-up interrupt controller (irq.py cuts it out). What would be the
// watchdog's silent reset on the phone is an exception here.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <map>
#include <string>
#include <vector>

struct Reset {};
struct Panic {std::string text;};
static struct Gic {
    struct Line {bool level, stuck, off;unsigned left, seen;};
    std::map<uint32_t, Line> line;        // the lowest number first, as the hardware does at equal priority
    std::vector<uint32_t> order;          // or in this order, over and over
    unsigned taken, open;
    uint64_t take() {
        if (++taken > 3000000) throw Reset();
        for (unsigned i = 0; i < order.size(); i++) {
            const uint32_t id = order[(taken + i) % order.size()];
            if (up(id)) return start(id);
        }
        for (auto &l : line)
            if (up(l.first)) return start(l.first);
        return 1023;
    }
    bool up(uint32_t id) {const Line &l = line[id];return !l.off && (l.stuck || l.left);}
    uint64_t start(uint32_t id) {Line &l = line[id];l.seen++;if (!l.stuck && !l.level) l.left--;open++;return id;}
    void end(uint64_t) {open--;}
    void clear(uint32_t id) {Line &l = line[id];if (l.left) l.left--;}  // what a handler does to its device
} gic;
static uint64_t gDist = 1;
static void write32(uint64_t, unsigned at, uint32_t bits) {
    assert(at >= 0x180 && at < 0x200 && bits && !(bits & (bits - 1)));
    gic.line[(at - 0x180) / 4 * 32 + unsigned(__builtin_ctz(bits))].off = true;
}
__attribute__((noreturn, format(printf, 1, 2))) static void panic(const char *format, ...) {
    char text[256];va_list args;va_start(args, format);vsnprintf(text, sizeof text, format, args);va_end(args);
    throw Panic{text};
}

enum {ARMCPU_SMP_SLOTS = 16, ARMCPU_SMP_SLOT_MASK = 15, kIpiSpiBase = 1004};
static uint32_t armcpu_irq_phase, armcpu_irq_id, armcpu_irq_drain_most, armcpu_spi_unhandled_id;
static uint64_t armcpu_irq_long_drains, armcpu_timer_interrupts, armcpu_ipi_interrupts, armcpu_spi_unhandled, armcpu_ipi_sent;
static unsigned pong_ramlog_drops() {return 0;}
static uint32_t armcpu_core_timer[16], armcpu_core_sgi[16];
static bool gSpiIpi;
struct ArmCpuCoreStats {uint64_t wakeOpen, deviceInterrupts;};
static ArmCpuCoreStats gCore[16];
static void timerTaken(ArmCpuCoreStats &, bool) {}
static void ipiTaken(ArmCpuCoreStats &, bool) {}
static void wokenBy(ArmCpuCoreStats &, unsigned) {}
static void rtclock_intr(int) {}
static void ipi() {}
static void (*ipi_handler)() = ipi;
struct ArmCpuSpi {void (*handler)(void *);void *context;uint64_t count;};
static ArmCpuSpi gSpi[24];
static uint32_t gSpiRoutes[1024];
struct ArmCpu {unsigned logicalId = 2;bool diagnosePower = false;void interrupt();};
namespace PongSmp {static void interrupt(unsigned, bool) {}}
#include "irq.inc"

static int bad;
static void check(bool ok, const char *what) {if (!ok) {printf("FAIL %s\n", what);bad = 1;}}
static void handler(void *id) {gic.clear(uint32_t(uintptr_t(id)));}
static void attach(uint32_t id, unsigned slot) {gSpi[slot] = {handler, reinterpret_cast<void *>(uintptr_t(id)), 0};gSpiRoutes[id] = 1u << slot;}
static bool has(const std::string &text, const char *part) {return text.find(part) != text.npos;}
// One entry into the handler. "" when the core came back, else how the phone died.
static std::string run() {
    static ArmCpu cpu;
    gic.taken = gic.open = 0;
    try {cpu.interrupt();} catch (Reset) {return "reset";} catch (Panic &p) {return p.text;}
    check(!gic.open, "every interrupt taken is ended");
    return "";
}
static Gic::Line level(unsigned n) {return {true, false, false, n, 0};}
static Gic::Line edge(unsigned n) {return {false, false, false, n, 0};}
static Gic::Line stuck() {return {true, true, false, 0, 0};}
static void fresh() {gic.line.clear();gic.order.clear();gDist = 1;}

int main() {
    const uint32_t gpu = 332, touch = 95, wifi = 700;
    attach(gpu, 0);attach(touch, 1);attach(wifi, 2);
    char row[300] = "row", line[300];
    fresh();gic.line = {{0, edge(1)}, {27, edge(2)}, {touch, level(1)}, {gpu, level(2)}};
    check(run().empty() && !gic.line[gpu].off && !gic.line[touch].off && armcpu_irq_drain_most == 6, "ordinary drain of six");
    row0(row, sizeof row);report(line, sizeof line);
    check(has(line, " drainMax=6 longDrains=0 ") && !strcmp(row, "row"), "the longest drain can be read, nothing is reported");
    fresh();gic.line = {{27, edge(9000)}, {gpu, level(16000)}, {touch, level(16000)}, {wifi, level(16000)}};
    check(run().empty() && !gic.line[gpu].off && !gic.line[touch].off && !gic.line[wifi].off, "very long but finite bursts are left alone");
    fresh();gic.line = {{touch, level(60000)}, {gpu, level(60000)}, {wifi, level(60000)}};gic.order = {touch, gpu, wifi};
    check(run().empty() && !gic.line[gpu].off && !gic.line[touch].off && !gic.line[wifi].off, "nor is a mixture");

    fresh();gic.line = {{27, edge(3)}, {gpu, stuck()}, {wifi, level(2)}};
    check(run().empty() && gic.line[gpu].off && gic.line[gpu].seen <= 20000, "a device that never stops is switched off");
    check(!gic.line[wifi].off && !gic.line[wifi].left, "the others are served");
    row0(row, sizeof row);report(line, sizeof line);
    check(!strcmp(row, "row | spi_storm=1(id=332)") && has(line, " storm=1(332) "), "and named in kern.pong_core_off_stats and the log");
    gic.line[gpu].off = false;
    check(run().empty() && gic.line[gpu].off && armcpu_spi_storm_count == 2, "and again if its driver enables it again");
    fresh();gic.line = {{0, edge(~0u)}, {27, edge(~0u)}, {gpu, stuck()}, {wifi, level(~0u)}};gic.order = {27, gpu, gpu, 0, wifi, gpu};
    gic.line[0].left = gic.line[27].left = 30000;gic.line[wifi].left = 8000;
    check(run().empty() && gic.line[gpu].off && !gic.line[wifi].off, "it is found among timer, processor and device interrupts too");
    fresh();gic.line = {{touch, stuck()}, {gpu, stuck()}};
    check(run().empty() && gic.line[gpu].off && gic.line[touch].off, "two at once");

    fresh();gic.line = {{27, stuck()}};
    check(has(run(), "IRQ drain exceeds 200000 id=1b "), "a timer that never stops ends in a panic with its number");
    fresh();gic.line = {{gpu, stuck()}};gDist = 0;
    check(has(run(), "IRQ drain exceeds 200000 id=14c "), "as does a device that cannot be switched off");
    fresh();gic.line = {{touch, stuck()}, {gpu, stuck()}};gic.order = {touch, gpu};
    check(has(run(), "IRQ drain exceeds 200000 id="), "or two that take exact turns");
    fresh();gic.line = {{500, stuck()}};
    check(run().empty() && gic.line[500].off && gic.line[500].seen == 1 && armcpu_spi_unhandled == 1, "nobody's interrupt is switched off at once, as before");
    if (!bad) puts("PASS a stuck device interrupt is switched off after 16384 and named, any other is a panic with its number, bursts pass");
    return bad;
}
