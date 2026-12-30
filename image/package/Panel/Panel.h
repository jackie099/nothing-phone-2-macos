// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after PongTouch in PongUsb.cpp. No hardware from sysctl, HID,
// Legacy PM callbacks or registry methods. Each endpoint has one writer.
#include "Dsi.h"
#include "../Adsp/PongQuiet.h"
extern "C" bool pong_panel_dark(void);
extern "C" int pong_panel_begin_dcs(void);
extern "C" void pong_panel_end_dcs(bool, bool);
extern "C" bool pong_dpu_hold(bool);
extern "C" int pong_dispcold_restore(void);
extern "C" bool pong_light_start(unsigned);
extern "C" void pong_light_publish(unsigned);
extern "C" bool pong_button_start(void);
extern "C" bool pong_button_submit(unsigned);
extern "C" bool pong_panel_activity(bool);

namespace {
namespace Panel {
enum Index { Mode, Target, Slider, Key, State, Applied, Skips, Calls, KeyState, Presses, Published, Dark,
             Activity, ActivityErrors, KeyBlank, VolMode, VolState, VolPlus, VolMinus,
             Press, Idles, Longs, Fallbacks, WakeTaps, Ignored, HoldMs, HoldFails, TouchWake, Finger, Count };
static int fields[Count];
static int get(Index i) { return __atomic_load_n(fields+i,__ATOMIC_ACQUIRE); }
static void put(Index i,int v) { __atomic_store_n(fields+i,v,__ATOMIC_RELEASE); }
static int inc(Index i) { return __atomic_add_fetch(fields+i,1,__ATOMIC_RELAXED); }
static bool started[2], suppress;
static void blockCopies(bool on) { __atomic_store_n(&suppress,on,__ATOMIC_RELEASE); }
using PongUsb::nowMs;
// The HID senders only post edges. All PM, DSI and timeout work is serialized
// on the panel thread. Never infer input from swaps, sleep-out or timer wakes.
enum Action { None, Sleep, Wake, Cancel };
static int keyAction;
static unsigned contacts;
static void postKey(Action a) {
    __atomic_store_n(&keyAction,int(a),__ATOMIC_RELEASE);
    pong_quiet_ring(PongQuietPanel);
}
static unsigned touchCount() { return __atomic_load_n(&contacts,__ATOMIC_ACQUIRE); }
// The panel thread asks, the key thread owns every button report.
static bool wakeTap;
static void requestWakeTap() { __atomic_store_n(&wakeTap,true,__ATOMIC_RELEASE); }
// Asleep, falling asleep or waking. Never true after a panel fault.
static bool blank() { return get(Mode)==3 && get(State)>0 && (get(State)>=3 || get(KeyBlank) || pong_panel_dark()); }
// In a pocket only the power key may light the panel. Without a working key a finger still does, or nothing would.
static bool touchWakes() { return get(TouchWake) || get(Key)!=2 || get(KeyState)<=0; }
struct Input {
    unsigned seen=0;
    uint64_t deadline=0;
    void poll(int mode,bool pmDark) {
        int action=__atomic_exchange_n(&keyAction,None,__ATOMIC_ACQ_REL);
        unsigned serial=touchCount();
        bool touch=serial!=seen;
        seen=serial;
        // A grip on the glass while pressing the key must not undo it.
        if (deadline && action!=Wake) touch=false;
        // The finger was reported to a lit panel that has gone dark since.
        if (!touchWakes() && (pmDark || blank())) touch=false;
        bool keyEnabled=mode==3 && get(Key)==2 && get(KeyState)>0;
        if (!keyEnabled || pmDark) {
            // Once macOS owns sleep, a later native wake must work by itself.
            if (deadline && pmDark) IOLog("pong-key: short macOS dark=1\n");
            deadline=0;
            if (get(KeyBlank)) put(KeyBlank,0);
        }
        if (mode!=3) return;
        if (!keyEnabled) action=None;
        if (action==Cancel) deadline=0;
        if (touch || action==Wake) {
            bool wake=pmDark || get(KeyBlank) || get(State)>=3 || action==Wake;
            deadline=0;
            put(KeyBlank,0);
            // A key event is what wakes the display on any Mac. Only useful
            // (and only harmless) while macOS itself has the display off.
            if (pmDark && keyEnabled) requestWakeTap();
            if (pong_panel_activity(wake)) inc(Activity);
            else inc(ActivityErrors);
            if (wake) IOLog("pong-panel: HID %s wake dark=%u activity=%d errors=%d\n",
                            touch?"touch":"key",unsigned(pmDark),get(Activity),get(ActivityErrors));
        } else if (action==Sleep && !pmDark) {
            // Dark at once. macOS display PM takes over when the chord lands.
            put(KeyBlank,1);
            deadline=nowMs()+3000;
        } else if (deadline && nowMs()>=deadline) {
            deadline=0;
            inc(Fallbacks);
            IOLog("pong-key: short macOS dark=0, panel-only sleep, session not locked\n");
        }
    }
};
static PanelDsi dsi;
// The optical fingerprint sensor sees the finger by the panel's light: kern.pong_finger_light asks for the stock's finger brightness
// (qcom,mdss-dsi-bl-hbm-level) for at most three seconds. macOS's own wish stays in Target and comes back by itself.
enum { FingerDbv=0xff0, FingerMs=3000 };
static uint64_t fingerUntil;
static bool fingerLight() { return nowMs()<__atomic_load_n(&fingerUntil,__ATOMIC_ACQUIRE); }
static int wanted() { return get(Target) && fingerLight()?int(FingerDbv):get(Target); }
static bool apply(bool wake=false) {
    // Coalesce slider events while waiting. Recheck mode under the
    // transaction lock. Never call into backlight services holding it.
    int rc=pong_panel_begin_dcs();
    if (rc) return rc==EBUSY; // rollback/quarantine, keep Target pending
    const int value=wanted();
    bool send=wake || (get(Mode)>=2 && value && value!=get(Applied));
    bool ok=!send || dsi.brightness(value);
    pong_panel_end_dcs(ok,send);
    if (!ok || !send) return ok;
    put(Applied,value);
    if (get(Published)==1 && value!=FingerDbv) pong_light_publish(value);
    static unsigned sent;
    if (sent<8 || sent%64==0)
        IOLog("pong-panel: DCS 51 dbv=%d complete native=%d\n",value,get(Calls));
    ++sent;
    return true;
}
// A system sleep may have taken the display's power (Sleep/PongDispCold.cpp). Usually it is back before macOS lights the screen. State is
// 4 by now, so it cannot be taken again.
static bool powered() {
    for (unsigned i=0;pong_dispcold_restore()<0;++i) {
        if (i==2) return false;
        IOSleep(100);
    }
    return true;
}
static bool cycle() {
    Input input;
    bool surveyed=false, asleep=false, held=false, late=false;
    uint64_t since=0, manual=0, granted=0;
    int prior=-1;
    for (;;) {
        const unsigned seen=pong_quiet_seen(PongQuietPanel); // before looking at anything
        if (PongTouch::shuttingDown()) return true;
        const int mode=get(Mode);
        if (mode!=prior) {
            IOLog("pong-panel: mode=%d dark=%u\n",mode,unsigned(pong_panel_dark()));
            prior=mode; since=manual=0;
        }
        if (mode && !surveyed) {
            if (!dsi.survey()) return false;
            surveyed=true;
        }
        if (mode==4 && !manual) manual=nowMs()+10000;
        if (manual && nowMs()>=manual) {
            int test=4;
            __atomic_compare_exchange_n(fields+Mode,&test,2,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
            continue;
        }
        input.poll(mode,mode==3 && pong_panel_dark());
        const bool dark=mode==4 || (mode==3 && (get(KeyBlank) || pong_panel_dark()));
        if (!dark) since=granted=0;
        else if (!since) since=nowMs();
        if (!asleep && dark) {
            // Zero-copy goes first. The display gate finishes its kick,
            // restores the firmware pipe and copies until the release.
            // It never waits for this thread and this thread only polls.
            held=true;
            const bool copied=pong_dpu_hold(true);
            const uint64_t waited=nowMs()-since;
            if (copied && !granted) {
                granted=nowMs();
                put(HoldMs,int(waited));
            }
            if (!copied && waited>=2000 && !late) {
                late=true;
                inc(HoldFails);
                IOLog("pong-panel: zero-copy still busy after %u ms, panel stays lit\n",unsigned(waited));
            }
            if (late && !copied && get(KeyBlank)) {
                // Give the lit panel its touch back. macOS may still ask.
                put(KeyBlank,0);
                input.deadline=0;
            }
            if (copied && waited>=120 && mode==get(Mode)) {
                put(State,4);
                blockCopies(true);
                if (!dsi.sleep()) {
                    if (!dsi.stuck) dsi.wake(); // light it if we still can
                    return false;
                }
                asleep=true;
                IOLog("pong-panel: sleep 28/10 skips=%d copied in %d ms\n",get(Skips),get(HoldMs));
            }
        } else if (asleep && !dark) {
            put(State,4);
            blockCopies(false);
            if (!powered()) return false;
            // Sleep/wake has exclusive ownership. Always resend the
            // last DBV after sleep-out, even for a request to disable.
            bool lit=dsi.wake();
            for (unsigned i=0;i<2 && !lit && !dsi.stuck;++i) {
                IOSleep(120);
                lit=dsi.wake();
            }
            if (!lit || !apply(true)) return false;
            asleep=false;
            IOLog("pong-panel: wake 11/29 dbv=%d skips=%d\n",get(Applied),get(Skips));
        }
        if (held && !asleep && !dark) {
            // Lit again (or never slept). The gate climbs back by itself
            // after the next good frame.
            held=late=false;
            pong_dpu_hold(false);
        }
        if (!mode) surveyed=false;
        if (!asleep && !dark && mode>=2 && get(Target) && wanted()!=get(Applied) && !apply())
            return false;
        put(State,asleep?3:mode>=2?2:mode);
        if (mode>=2 && !dark && get(Slider) && !get(Published) && get(Applied)!=FingerDbv)
            put(Published,pong_light_start(get(Applied))?1:-1);
        IOSleep(mode>=2?16:200);
        // Lit and nothing under way: a key, a finger, a new brightness or a new mode rings. macOS turning its display off does not,
        // that is noticed up to 84 ms late. With the panel dark or on its way the short pace stays.
        if (mode>=2 && !dark && !asleep && !held && !input.deadline && wanted()==get(Applied))
            pong_quiet_nap(PongQuietPanel,seen,84);
    }
}
static void run(void *,wait_result_t) {
    if (!cycle()) {
        pong_dpu_hold(true); // copied path only from now on
        blockCopies(false);
        put(KeyBlank,0);
        put(State,-1);
        put(Slider,0);
        IOLog("pong-panel: STOP mode=%d last=%d, reboot before retry\n",get(Mode),get(Applied));
    }
    thread_terminate(current_thread());
}
#include "PowerKey.h"
#include "Pmic.h"

static int launch(bool key) {
    if (PongTouch::shuttingDown()) return EBUSY;
    if (__atomic_exchange_n(&started[key],true,__ATOMIC_ACQ_REL)) return 0;
    thread_t t=nullptr;
    if (kernel_thread_start(key?keyWorker:run,nullptr,&t)!=KERN_SUCCESS) {
        __atomic_store_n(&started[key],false,__ATOMIC_RELEASE);
        return EAGAIN;
    }
    thread_deallocate(t);
    return 0;
}
}
}
static void pong_panel_contact() {
    if (Panel::get(Panel::Mode)!=3) return;
    __atomic_add_fetch(&Panel::contacts,1u,__ATOMIC_RELEASE);
    pong_quiet_ring(PongQuietPanel);
}
static bool pong_panel_blank() { return Panel::blank(); }
static void pong_panel_dark_contact() {
    Panel::inc(Panel::Ignored);
    if (Panel::touchWakes()) pong_panel_contact();
}
extern "C" int pong_panel_get(int i) {
    return i==Panel::Dark?int(pong_panel_dark()):i==Panel::Finger?Panel::fingerLight():Panel::get(Panel::Index(i));
}
extern "C" int pong_panel_request(int i,int v) {
    using namespace Panel;
    if (v<0) return EINVAL;
    if (i==VolMode) {
        if(v>2)return EINVAL;
        if(v&&(get(KeyState)<0||get(VolState)<0))return EIO;
        if(v==2 && (get(VolMode)!=1||get(VolState)!=1))return EBUSY;
        if(v){int rc=launch(true);if(rc)return rc;}
    } else if (i==Key) {
        if (v>2) return EINVAL;
        if (v && get(KeyState)<0) return EIO;
        if (v==2 && (!get(Key) || get(KeyState)!=1)) return EBUSY;
        if (v) { int rc=launch(true); if (rc) return rc; }
    } else if (i==TouchWake) {
        if (v>1) return EINVAL;
    } else if (i==Press) {
        // Test aid. Same debounce and decisions as the PMIC key status bit.
        if (v && (v<40 || v>3000)) return EINVAL;
        if (v && (!get(Key) || get(KeyState)!=1)) return EAGAIN;
    } else {
        if (v && get(State)<0) return EIO;
        if (i==Mode) {
            if (v>4) return EINVAL;
            if (v && (__atomic_load_n(&native_legacy_stage,__ATOMIC_ACQUIRE)!=10 ||
                      !__atomic_load_n(&pong_display_copies,__ATOMIC_ACQUIRE))) return EAGAIN;
            if (v>=2 && (get(Mode)<1 || get(State)<1)) return EAGAIN;
            if (v>=3 && !get(Applied)) return EAGAIN;
            if (v) { int rc=launch(false); if (rc) return rc; }
            if (v<2) put(Slider,0);
        } else if (i==Target) {
            if (v<10 || v>2048) return EINVAL;
            if (get(Mode)<2) return EAGAIN;
        } else if (i==Slider) {
            if (v>1) return EINVAL;
            if (v && (get(Mode)<2 || get(State)!=2 || !get(Applied) || get(Published)<0)) return EAGAIN;
        } else if (i==Finger) {
            if (v>FingerMs) return EINVAL;
            if (v && (get(Mode)<2 || get(State)!=2 || !get(Applied) || blank())) return EAGAIN;
            __atomic_store_n(&fingerUntil,v?nowMs()+unsigned(v):0,__ATOMIC_RELEASE);
        } else return EINVAL;
    }
    put(Index(i),v);
    pong_quiet_ring(PongQuietPanel);
    return 0;
}
extern "C" bool pong_panel_ui_target(unsigned value) {
    using namespace Panel;
    if (value<10 || value>2048 || get(Mode)<2 || !get(Slider) || get(State)<1) return false;
    if (!pong_panel_dark() && !get(KeyBlank) && get(State)==2) {
        put(Target,int(value));
        inc(Calls);
        pong_quiet_ring(PongQuietPanel);
    }
    return true;
}
extern "C" bool pong_panel_skip(void) {
    using namespace Panel;
    if (!__atomic_load_n(&suppress,__ATOMIC_ACQUIRE)) return false;
    // The first newly validated surface is also a wake signal. Keep it
    // even if DCS sleep-in hasn't returned yet. No wait on the display gate.
    int mode=get(Mode);
    if (mode!=4 && (mode!=3 || (!get(KeyBlank) && !pong_panel_dark()))) return false;
    inc(Skips);
    return true;
}
