// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after Worker.h to share the Wi-Fi/ADSP readiness and power path.
#include "BtProtocol.h"
#include "BtUart.h"
#include "BtPipe.h"
#include "BtStream.h"
#include "BtService.h"
#include "BtIrq.h"
extern "C" int pong_bt_load(int,uint8_t *,unsigned,unsigned *);
extern "C" int pong_bt_flag(void);

namespace bt {
static constexpr unsigned maxPatch=512*1024, maxNvm=64*1024;
static unsigned romOnly,native,requestBusy,breakLink;
static bool unclean; // a power-down did not verify: hands off until reboot
struct BtRequest {
    bool held=!__atomic_exchange_n(&requestBusy,1u,__ATOMIC_ACQ_REL);
    ~BtRequest(){ if (held) __atomic_store_n(&requestBusy,0u,__ATOMIC_RELEASE); }
};
// Wi-Fi's firmware runs: 5 looks around, 6-8 idle, 12-13 joins, 14 no network, 15 joined. From then on Wi-Fi leaves the chip's power alone.
static bool wifiRuns(unsigned wifi) { return (wifi>=5 && wifi<=8) || (wifi>=12 && wifi<=15); }
static int setup(Blobs *fw,Uart &uart,Hci<Uart> &hci,bool stack,bool &opened) {
    WcnLease lease;
    if (!lease.held || stopped()) return EBUSY;
    if (!desktopReady()) return EAGAIN;
    unsigned wifi=pong_wifi_state();
    if (stack && autoGate()!=AutoGate::OptIn) return EAGAIN;
    if (!wifiRuns(wifi) && (stack || wifi)) return EAGAIN;
    uart.stage(2);
    if (!wifi) {
        // Diagnostics only (kern.pong_bt=1 or 2), with automatic Wi-Fi disabled.
        if (!supplies()) return EIO;
        IOSleep(20);
    }
    int rc=uart.prepare();
    if (!rc) rc=hci.run(fw,stack?local:nullptr);
    // A failure during the enable pulse still owns XO until cleanup.
    if (rc) {
        if (!uart.close()) { unclean=true; IOLog("PongBT: startup cleanup uncertain\n"); return EIO; }
    } else opened=true;
    return rc;
}
static int serve(Uart &uart) {
    auto s=static_cast<Stream *>(IOMallocData(sizeof(Stream)));
    if (!s) return ENOMEM;
    bzero(s,sizeof(*s));
    s->start(now());
    __atomic_store_n(&breakLink,0u,__ATOMIC_RELEASE);
    int rc=bt_online();
    if (!rc) {
        uart.stage(12);
        IOLog("PongBT: H4 ready /dev/cu.BLTH\n");
        unsigned rounds=0;
        uint64_t parkAt=now()+60000;
        bool slept=false,due=false;
        irqOpen(uart);
        while (!stopped()) {
            const unsigned seen=pong_bell_seen(&line.bell); // before looking at anything
            if (slept) { due=uart.ringing(); slept=false; }
            bool work=false;
            unsigned id=bt_client();
            if (bool(id)!=(uart.step==13)) uart.stage(id?13:12);
            if (id) parkAt=now()+1000;
            else if (now()>=parkAt && bt_park()) break;
            rc=__atomic_exchange_n(&breakLink,0u,__ATOMIC_ACQ_REL)?EIO:
                s->pump(uart,id,pong_wifi_state()==15,work);
            if (rc || uart.se.bad) { if (!rc) rc=EIO; break; }
            if (work && ++rounds<8) continue;
            rounds=0;
            const uint64_t t=now();
            unsigned most=!id && parkAt-t<200?unsigned(parkAt-t):200;
            const unsigned poll=id?1:5,nap=parkAt>t?s->rest(t,most):1;
            if (nap) slept=irqRest(uart,seen,due,poll,nap);
            else IOSleep(poll);
            due=false;
        }
        irqClose(uart);
        if (!rc && stopped()) rc=ECANCELED;
    }
    bzero(s,sizeof(*s)); IOFreeData(s,sizeof(*s));
    return rc;
}
static int cycle(bool probe,bool stack,bool &attempted) {
    Blobs fw={};
    int rc=0;
    if (!probe) {
        fw.patch=static_cast<uint8_t *>(IOMallocData(maxPatch));
        fw.nvm=static_cast<uint8_t *>(IOMallocData(maxNvm));
        if (!fw.patch || !fw.nvm) rc=ENOMEM;
        if (!rc) rc=pong_bt_load(0,fw.patch,maxPatch,&fw.np);
        if (!rc) rc=pong_bt_load(1,fw.nvm,maxNvm,&fw.nn);
        if (!rc && !fw.prepare()) rc=EINVAL;
    }
    Uart uart{};
    Hci<Uart> hci{uart};
    if (!rc && stack && !pong_bt_flag()) rc=EPERM;
    bool opened=false;
    if (!rc) rc=setup(probe?nullptr:&fw,uart,hci,stack,opened);
    if (fw.patch) { bzero(fw.patch,maxPatch); IOFreeData(fw.patch,maxPatch); }
    if (fw.nvm) { bzero(fw.nvm,maxNvm); IOFreeData(fw.nvm,maxNvm); }
    if (stack && !rc) rc=serve(uart);
    if (opened && !uart.close()) {
        unclean=true; IOLog("PongBT: cleanup uncertain, reboot required\n"); rc=EIO;
    }
    attempted=uart.step!=0;
    IOLog("PongBT: stage=%u hw=%u rc=%d opcode=%x status=%u irq=%x rom=%x gf=%x segments=%u acks=%u\n",
          uart.step?uart.step:1,uart.hw,rc,hci.opcode,hci.status,uart.detail,hci.rom,hci.gf,hci.segments,hci.acks);
    if (hci.major) IOLog("PongBT: HCI version=%u manufacturer=%u LE events=%u reports=%u\n",
                        hci.major,hci.manufacturer,hci.events,hci.reports);
    return rc;
}
// After a UART or firmware fault the radio is off once cycle() returns, so
// the next open may start it again, at most five times. Ten good minutes
// refill that. The pause outlasts bluetoothd's 15 s of open attempts, which
// it makes with its stack mutex held.
struct Recovery {
    static constexpr unsigned limit=5,pause=20000,good=600000;
    unsigned used;
    bool again(int rc,uint64_t ran) {
        if (unclean || (rc!=EIO && rc!=ETIMEDOUT && rc!=EILSEQ && rc!=EMSGSIZE &&
                        rc!=EBUSY && rc!=EAGAIN)) return false;
        if (ran>=good) used=0;
        if (used==limit) return false;
        ++used; bump(Faults);
        return true;
    }
};
static void workerBT(void *arg,wait_result_t) {
    bool probe=arg==&romOnly,stack=arg==&native,attempted=false;
    uint64_t began=now();
    int rc=cycle(probe,stack,attempted);
    if (stack) {
        Recovery recovery{};
        for (;;) {
            if (rc==ECANCELED && !ended() && counter(&planned16)) {
                bt_mending(true);
                IOLog("PongBT: off for a sleep\n");
                if (bt_pause()) {
                    publish(14);
                    while (!ended() && (counter(&asleep) || !wifiRuns(pong_wifi_state()) || autoGate()!=AutoGate::OptIn)) IOSleep(50);
                    bt_mending(false);
                    if (ended() || !pong_bt_flag()) { rc=ECANCELED; break; }
                    publish(1);
                    began=now();
                    rc=cycle(false,true,attempted);
                    continue;
                }
            } else if (rc) {
                // ECANCELED without an end: the Wi-Fi half is being started again and needs the whole chip off.
                if (ended() || (rc!=ECANCELED && !recovery.again(rc,now()-began))) break;
                if (rc==ECANCELED) rc=EIO;
                // The client reads EIO. Standby waits until it has closed.
                bt_offline(rc); bt_mending(true); record(Result,rc); publish(11);
                IOLog("PongBT: fault rc=%d, restart %u of %u on demand\n",rc,recovery.used,Recovery::limit);
                uint64_t until=now()+Recovery::pause;
                while (!ended() && (now()<until || !bt_rearm())) IOSleep(100);
                if (ended()) { rc=ECANCELED; break; }
            }
            publish(14); // BT_EN low, UART released, tty available for reopen
            // Wi-Fi first: bluetoothd's open waits 2 s and is repeated for 15 s, a restart of Wi-Fi can take two minutes.
            while (!ended() && !bt_needed() && !wifiRuns(pong_wifi_state())) IOSleep(100);
            bt_mending(false);
            // A reopen while Wi-Fi or the touch panel restarts waits for them.
            while (!ended() && (!bt_needed() || !wifiRuns(pong_wifi_state()) || autoGate()!=AutoGate::OptIn)) IOSleep(100);
            if (ended() || !pong_bt_flag()) { rc=ECANCELED; break; }
            publish(1);
            began=now();
            rc=cycle(false,true,attempted);
        }
        bt_offline(rc);
    }
    record(Result,rc);
    publish(!attempted?0:rc?11:probe?10:9);
    thread_terminate(current_thread());
}
}
extern "C" unsigned pong_bt_state(void) {
    return __atomic_load_n(&bt::phaseBT,__ATOMIC_ACQUIRE);
}
extern "C" int pong_bt_request(unsigned cmd) {
    bt::BtRequest req;
    if (!req.held) return EBUSY;
    if (!cmd) {
        __atomic_store_n(&bt::stopBT,1u,__ATOMIC_RELEASE);
        bt_ring();
        return 0;
    }
    if (cmd>4) return EINVAL;
    if (cmd==4) {
        // Live test of the restart after a fault. It drops every link.
        unsigned v=pong_bt_state();
        if (v!=12 && v!=13) return EAGAIN;
        __atomic_store_n(&bt::breakLink,1u,__ATOMIC_RELEASE);
        bt_ring();
        return 0;
    }
    if (autoGate()!=AutoGate::OptIn || cancel()) return EAGAIN;
    if (cmd==3 && (counter(&bt::stopBT) || pong_bt_metric(bt::Overlay)!=1 || !bt::wifiRuns(pong_wifi_state()) ||
                   !pong_bt_flag())) return EAGAIN;
    if (!pong_wifi_state() && pong_wifi_flag(0)) return EAGAIN;
    unsigned expected=0;
    if (!__atomic_compare_exchange_n(&bt::phaseBT,&expected,1u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return EBUSY;
    __atomic_store_n(&bt::stopBT,0u,__ATOMIC_RELEASE);
    thread_t t=nullptr;
    void *mode=cmd==2?&bt::romOnly:cmd==3?&bt::native:nullptr;
    if (kernel_thread_start(bt::workerBT,mode,&t)!=KERN_SUCCESS) {
        bt::publish(0); return EAGAIN;
    }
    thread_deallocate(t);
    return 0;
}
namespace bt {
static void waitBT(void *,wait_result_t) {
    // Publish transport metadata early, without touching any radio registers.
    if (!bt_prepare() || !advertiseTransport()) {
        bt_unprepare();
        record(Overlay,3);
        IOLog("PongBT: transport metadata failed\n");
    } else {
        record(Overlay,1);
        const uint64_t until=now()+480000;
        uint64_t since=0;
        int rc=ETIMEDOUT;
        while (now()<until && !cancel() && !counter(&stopBT) && !pong_bt_state()) {
            // Wi-Fi may look for its network first. Without one, Bluetooth starts a minute later.
            const unsigned wifi=pong_wifi_state();
            if (autoGate()!=AutoGate::OptIn || !wifiRuns(wifi)) since=0;
            else if (!since) since=now();
            else if (now()-since>=(wifi==15?5000:60000)) {
                rc=pong_bt_request(3);
                if (rc!=EAGAIN || !pong_bt_flag()) break;
                since=0;
            }
            IOSleep(1000);
        }
        if (cancel() || counter(&stopBT)) rc=ECANCELED;
        if (rc && !pong_bt_state()) bt_unprepare();
        IOLog("PongBT: auto dispatch rc=%d wifi=%u\n",rc,pong_wifi_state());
    }
    thread_terminate(current_thread());
}
}
// Called by the Data hook only after it validated the opt-in and the runtime.
extern "C" void pong_bt_overlay_result(int error) {
    thread_t t=nullptr;
    if (!error && kernel_thread_start(bt::waitBT,nullptr,&t)==KERN_SUCCESS) {
        thread_deallocate(t);
    } else {
        bt::record(bt::Overlay,2);
        IOLog("PongBT: overlay/worker error=%d\n",error);
    }
}
