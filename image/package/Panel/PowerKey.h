// SPDX-License-Identifier: BSD-2-Clause-Patent
// In Panel. PMK8350 Gen3 HLOS (not PBS). Observer EXT_READL only.
// The APID can have a different write owner. Never map that channel here.
namespace Spmi = PongUsb::PongSpmi;
static Spmi::Window keyObserver;
static bool findKey() {
    static Spmi::Window core,config;
    int apid=-1;
    unsigned owner=8;
    if (!Spmi::lookup(core,config,0x013,apid,owner) ||
        !keyObserver.open(Spmi::kObsrvr+0x20*unsigned(apid))) return false;
    uint8_t subtype=0;
    if (!Spmi::read(keyObserver,0x05,subtype)) return false;
    IOLog("pong-key: PPID=013 apid=%d owner=%u subtype=%02x observer\n",apid,owner,subtype);
    return subtype==9;
}
struct Debounce {
    bool raw=false, pressed=false, armed=false;
    unsigned samples=0;
    bool edge(bool down) {
        if (!samples || raw!=down) { raw=down; samples=1; return false; }
        if (samples>=2) return false;
        ++samples;
        if (!armed) { armed=!down; return false; } // ignore held key on entry
        if (pressed==down) return false;
        pressed=down;
        return true;
    }
};
// Bits of the one-byte report in PongPowerButton.cpp.
enum Keys : unsigned { Ctrl=1, Shift=2, WakeShift=4, Power=8 };
constexpr unsigned DisplaySleep=Ctrl|Shift;
static bool releaseKey() {
    for (unsigned i=0;i<3;++i) {
        if (pong_button_submit(0)) return true;
        IOSleep(10);
    }
    return false;
}
// Always ends with every key up. False only if that is unconfirmed.
static bool tap(unsigned modifiers,unsigned key) {
    bool ok=pong_button_submit(modifiers);
    IOSleep(12);
    if (ok && key) {
        ok=pong_button_submit(modifiers|key);
        IOSleep(12);
    }
    if (!ok) IOLog("pong-key: HID report refused keys=%x\n",modifiers|key);
    return releaseKey();
}
#include "VolumeKey.h"
extern "C" int pong_rest; // PongCoreOff.c: kern.pong_rest
// Nobody presses anything: every 48 ms, a press lasts longer. From its first sample to the release every 12 ms.
static unsigned napMs(const Debounce &key) {
    return (__atomic_load_n(&pong_rest,__ATOMIC_RELAXED)&2) && !key.raw && !key.pressed && volKeys.quiet()?48:12;
}
static bool pollKey() {
    bool mapped=false, fromBlank=false;
    uint64_t downAt=0, simulated=0;
    int mode=0;
    Debounce key;
    for (;;) {
        int next=PongTouch::shuttingDown()?0:get(Key);
        if (mode!=next) {
            if (mode==2 && !releaseKey()) return false;
            postKey(Cancel);
            mode=next;
            key={};
            simulated=0;
            put(Press,0);
            put(KeyState,0);
            if (mode && !mapped && !findKey()) return false;
            if (mode) mapped=true;
            if (mode==2 && !pong_button_start()) return false;
            IOLog("pong-key: mode=%d\n",mode);
        }
        int vol=PongTouch::shuttingDown()?0:get(VolMode);
        if(!vol && volKeys.mode)volKeys.tick(0,0,false);
        if (PongTouch::shuttingDown() && !mode) return true;
        if (!mode && !vol) { IOSleep(200); continue; }
        if(!mapped){if(!findKey())return false;mapped=true;}
        uint8_t status=0;
        if (!Spmi::read(keyObserver,0x10,status)) return false;
        if(vol && !volKeys.tick(vol,status,false)){ // no power chord is ever open here
            put(VolMode,0);volKeys.mode=0;put(VolState,-1);
            IOLog("pong-vol: observer or HID stopped\n");
        }
        if(!mode){IOSleep(napMs(key));continue;}
        if (int ms=__atomic_exchange_n(fields+Press,0,__ATOMIC_ACQ_REL)) simulated=nowMs()+unsigned(ms);
        bool changed=key.edge((status&0x80) || nowMs()<simulated);
        if (key.armed) put(KeyState,key.pressed?2:1);
        if (__atomic_exchange_n(&wakeTap,false,__ATOMIC_ACQ_REL) && mode==2 && pong_panel_dark()) {
            inc(WakeTaps);
            if (!tap(WakeShift,0)) return false;
        }
        if (changed) {
            uint64_t now=nowMs(), ms=now-downAt;
            if (key.pressed) {
                inc(Presses);
                downAt=now;
                fromBlank=blank();
            }
            IOLog("pong-key: %s count=%d HID=%u dark=%u blank=%u\n",key.pressed?"down":"up",
                  get(Presses),unsigned(mode==2),unsigned(pong_panel_dark()),unsigned(blank()));
            if (mode!=2 || get(Mode)!=3) {
            } else if (key.pressed) {
                // Wake on the way down. The matching release does nothing.
                if (fromBlank) postKey(Wake);
            } else if (fromBlank) {
            } else if (ms>=600) {
                inc(Longs);
                IOLog("pong-key: long %u ms ignored\n",unsigned(ms));
            } else if (get(State)==2 && !get(KeyBlank) && !pong_panel_dark()) {
                inc(Idles);
                IOLog("pong-key: short %u ms, display sleep\n",unsigned(ms));
                postKey(Sleep);
                if (!tap(DisplaySleep,Power)) return false;
            }
        }
        IOSleep(nowMs()<simulated?12:napMs(key));
    }
}
static void keyWorker(void *,wait_result_t) {
    if (!pollKey()) {
        put(KeyState,-1);put(VolState,-1);put(VolMode,0);
        IOLog("pong-key: STOP observer/HID, reboot before retry\n");
    }
    thread_terminate(current_thread());
}
