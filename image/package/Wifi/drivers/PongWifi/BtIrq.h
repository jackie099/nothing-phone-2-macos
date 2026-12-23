// SPDX-License-Identifier: BSD-2-Clause-Patent
// The radio thread sleeps until the UART has bytes, the client has written, or its own next deadline. It used to look every millisecond.
// stock-cape.dts, qup_uart@894000 (QUP 2, serial engine 5): interrupts <0 0x24b 4>, so SPI 587, level.
//
//   kern.pong_bt_irq         1 sleep like that (default), 0 look every millisecond as before. Root, at any time. Boot argument pong-bt-irq=0.
//   kern.pong_bt_irq_status  is the interrupt attached and trusted, how often did it come, sleeps with and without trust
//
// The handler only masks the line and wakes the thread. It touches no register of the serial engine, whose clock can be off. The thread
// unmasks the line on its way to sleep; the line is level triggered, so whatever is still there rings at once.
#include "../../../Adsp/PongBell.h"
namespace bt {
struct Irq {
    static constexpr unsigned Line=32+587, HollowLimit=64;
    enum Off {No,Refused,Hollow,Late};
    pong_bell bell;
    unsigned asked,allowed,tried,attached,off;  // off: why the interrupt is not used any more
    unsigned irqs,result,readback;
    unsigned before,words,hollow;               // the thread's: interrupts and words at its last sleep, interrupts in a row without a word
};
static Irq line;
static void uartInterrupt(void *) {
    armcpu_spi_mask(Irq::Line,true);
    __atomic_fetch_add(&line.irqs,1u,__ATOMIC_RELAXED);
    __atomic_fetch_add(&line.bell.heard,1u,__ATOMIC_RELEASE);
    pong_bell_ring(&line.bell);
}
static bool irqAllowed() {
    if (!__atomic_load_n(&line.asked,__ATOMIC_ACQUIRE)) {
        unsigned value=1;
        if (!PE_parse_boot_argn("pong-bt-irq",&value,sizeof value)) value=1;
        __atomic_store_n(&line.allowed,value!=0,__ATOMIC_RELEASE);
        __atomic_store_n(&line.asked,1u,__ATOMIC_RELEASE);
    }
    return __atomic_load_n(&line.allowed,__ATOMIC_ACQUIRE);
}
// Radio thread. Before the first sleep of a session.
static void irqOpen(Uart &uart) {
    if (!line.tried) {
        line.tried=1;
        uint64_t route=0;
        line.result=unsigned(armcpu_spi_attach(Irq::Line,false,uartInterrupt,nullptr,&line.readback,&route));
        if (line.result) line.off=Irq::Refused;
        else {armcpu_spi_mask(Irq::Line,true);line.attached=1;}
        IOLog("PongBT: UART interrupt attach=%x readback=%x\n",line.result,line.readback);
    }
    pong_bell_distrust(&line.bell);             // It has to prove itself again in every session.
    line.hollow=0;line.words=uart.words;line.before=line.bell.heard;
}
static void irqClose(Uart &uart) {
    if (!uart.listening) return;
    armcpu_spi_mask(Irq::Line,true);
    uart.listen(false);
}
static bool irqUsable() {return line.attached && !line.off && irqAllowed();}
// After a look. `due`: the thread has slept with the line open, and the UART had something for it when it woke up. That is what the
// interrupt has to announce, bytes alone do not count: some are read before the UART has a reason to ring.
// True: it has slept with the line open.
static bool irqRest(Uart &uart,unsigned seen,bool due,unsigned poll,unsigned nap) {
    if (!irqUsable()) {
        irqClose(uart);
        pong_bell_distrust(&line.bell);
        pong_bell_rest(&line.bell,seen,poll);
        return false;
    }
    bool lost=false;
    const unsigned heard=__atomic_load_n(&line.bell.heard,__ATOMIC_ACQUIRE);
    if (heard!=line.before && uart.words==line.words) {
        if (++line.hollow>=Irq::HollowLimit) {line.off=Irq::Hollow;IOLog("PongBT: UART interrupt without bytes, polling\n");return false;}
    } else if (uart.words!=line.words) line.hollow=0;
    line.before=heard;line.words=uart.words;
    const unsigned ms=pong_bell_nap(&line.bell,due,now(),poll,nap,&lost);
    if (lost && line.bell.late==1) IOLog("PongBT: UART interrupt missing\n");
    if (line.bell.late>=PongBellTooLate) {line.off=Irq::Late;IOLog("PongBT: UART interrupt does not come, polling\n");return false;}
    uart.listen(true);
    if (uart.pending()) return false;           // Came after the look. Not to be left to the interrupt that has just been cleared.
    armcpu_spi_mask(Irq::Line,false);
    pong_bell_rest(&line.bell,seen,ms);
    return true;
}
}
extern "C" void bt_ring(void) {pong_bell_ring(&bt::line.bell);}
extern "C" int bt_irq_allow(int value) {
    if (value<0) return bt::irqAllowed();
    (void)bt::irqAllowed();
    __atomic_store_n(&bt::line.allowed,unsigned(value!=0),__ATOMIC_RELEASE);
    if (value) {bt::line.bell.late=0;if (bt::line.off!=bt::Irq::Refused) bt::line.off=bt::Irq::No;}
    bt_ring();
    return 0;
}
extern "C" void bt_irq_text(char *text,unsigned size) {
    static const char *const why[]={"no","refused","empty","late"};
    const auto &l=bt::line;
    snprintf(text,size,"allowed=%d attached=%u off=%s irqs=%u readback=%x %s=%u/%u bells=%u/%u late=%u",
             bt::irqAllowed(),l.attached,why[l.off%4],l.irqs,l.readback,pong_bell_trusted(&l.bell)?"sleeps":"polls",
             l.bell.naps,l.bell.polls,l.bell.trust,unsigned(PongBellProof),l.bell.late);
}
