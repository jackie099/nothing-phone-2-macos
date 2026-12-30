// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8475 DSI0. Register offsets include the 6G +4 shift. Vendor
// dsi_ctrl_hw_cmn_kickoff_fifo_command, msm/dsi_host.c and PongBacklight.
// Only one worker owns these windows. No DMA address, PLL or pixel registers.
#include "../PongDispGate.h"
namespace {
struct PanelDsi {
    PongUsb::Map cc, host;
    bool stuck=false; // a started command never confirmed, FIFO is lost
    enum : unsigned {
        Version=0, Ctrl=4, Status=8, Dma=0x3c, Len=0x4c, Trigger=0x84, Go=0x90,
        Irq=0x110, Pattern=0x15c, Data=0x17c, ResetFifo=0x1ec,
        Busy=2, Done=1, Error=1u<<24, Enables=0xa222aa02u
    };
    bool clocks() {
        if (PongDispGate::isClosed(pong_display_gate)) return false; // everything here starts with this question
        // sm8450.dtsi and dispcc-sm8450.c, read-only GDSCR and CBCRs.
        unsigned power=cc.r(0x1000);
        if (power==~0u || !(power>>31)) return false;
        const unsigned branches[]={0xa4,0x28,0x2c,0x38,0x04};
        for (unsigned reg:branches) {
            unsigned v=cc.r(reg);
            if (v>>31 || !(v&1)) {
                IOLog("pong-panel: clock +%x=%x stopped\n",0x8000+reg,v);
                return false;
            }
        }
        return true;
    }
    bool running() {
        const unsigned ctl=host.r(Ctrl);
        return (host.r(Version)&0xffff0000)==0x20060000 && (ctl&0x1f1)==0x1f1 &&
               (ctl&6) && !(host.r(Pattern)&7) && !(host.r(Irq)&Error);
    }
    bool survey() {
        if (!cc.open(0x0af08000,0x4000) || !clocks() || !host.open(0x0ae94000,0x4000))
            return false;
        IOLog("pong-panel: DSI0 ver=%08x ctrl=%x status=%x dma=%x trig=%x tpg=%x irq=%x\n",
              host.r(Version),host.r(Ctrl),host.r(Status),host.r(Dma),
              host.r(Trigger),host.r(Pattern),host.r(Irq));
        return running() && !(host.r(Status)&Busy);
    }
    void ack() { host.w(Irq,(host.r(Irq)&Enables)|Done); }
    bool send(unsigned header, unsigned data, unsigned tail, unsigned words, bool lp) {
        if (!clocks() || !running() || (host.r(Status)&Busy)) return false;
        const unsigned ctrl=host.r(Ctrl), dma=host.r(Dma), len=host.r(Len);
        const unsigned trigger=host.r(Trigger), pattern=host.r(Pattern);
        if (host.r(Irq)&Done) ack();
        if (host.r(Irq)&(Done|Error) || (host.r(Status)&Busy)) return false;
        if (!(ctrl&4)) host.w(Ctrl,ctrl|4);
        // HW holds SW-triggered DMA clear of an MDP frame (6G >= 1.2).
        host.w(Trigger,(trigger&~7u)|4u|0x1000u);
        host.w(Pattern,0x30006);
        host.w(Data,header);
        host.w(Data,data);                         // zero pad short packet
        if (words==3) { host.w(Data,tail); host.w(Data,0); }
        unsigned config=(dma&~0xe5000000u)|0x10000000u|(lp?0x4000000u:0);
        host.w(Dma,config);
        host.w(Len,words*4);
        if (host.r(Pattern)!=0x30006 || host.r(Dma)!=config || host.r(Len)!=words*4) {
            IOLog("pong-panel: FIFO setup not latched, no trigger\n");
            // No DMA has been launched here.
        } else {
            host.w(Go,1);
            const uint64_t end=PongUsb::nowMs()+50;
            for (;;) {
                unsigned irq=host.r(Irq), status=host.r(Status);
                if ((irq&Done) && !(status&Busy)) {
                    bool ok=!(irq&Error);
                    ack();
                    restore(ctrl,dma,len,trigger,pattern);
                    return ok && running();
                }
                if (PongUsb::nowMs()>=end) {
                    // Even an idle sample without a fresh DONE is ambiguous.
                    // Never reset or reuse a FIFO whose DMA may still retire.
                    IOLog("pong-panel: quarantine cmd=%08x irq=%x status=%x\n",header,irq,status);
                    stuck=true;
                    return false;
                }
                IOSleep(1);
            }
        }
        if (!(host.r(Status)&Busy)) restore(ctrl,dma,len,trigger,pattern);
        return false;
    }
    void restore(unsigned ctrl,unsigned dma,unsigned len,unsigned trigger,unsigned pattern) {
        host.w(Pattern,0);
        host.w(ResetFifo,1); IODelay(1); host.w(ResetFifo,0);
        host.w(Dma,dma); host.w(Len,len); host.w(Trigger,trigger);
        if (pattern) host.w(Pattern,pattern);
        if (!(ctrl&4)) host.w(Ctrl,ctrl);
    }
    bool brightness(unsigned v) {
        return ((v>=10 && v<=2048) || v==0xff0) && // the last one for the fingerprint sensor only
               send(0xc0390003,0xff000051|((v&255)<<16)|((v>>8)<<8),0,2,false);
    }
    bool sleep() {
        if (!send(0x80050028,0,0,1,false)) return false;
        IOSleep(2);
        if (!send(0x80050010,0,0,1,false)) return false;
        IOSleep(100);
        return true;
    }
    bool wake() {
        // Retained-power wake, only the LP sleep-out tail of nt37705_on.
        // No cold calibration, HBM DBVs, GPIO, reset pulse or rail votes.
        if (!send(0x80050011,0,0,1,true)) return false;
        IOSleep(100);
        if (!send(0x80050029,0,0,1,true) ||
            !send(0xc0390006,0x52aa55f0,0xffff0808,3,true) ||
            !send(0x801501e0,0,0,1,true)) return false;
        IOSleep(28);
        return true;
    }
};
}
