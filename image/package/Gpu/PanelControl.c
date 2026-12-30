/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/kalloc.h>

extern int pong_panel_get(int);
extern int pong_panel_request(int,int);
extern int pong_pmic_format(char *,int);

static int
sysctl_pong_panel SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_panel_get(arg2);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    // Every request is asynchronous. The panel worker gets the display
    // back on firmware GOP by itself before it sleeps (pong_dpu_hold).
    // XNU repeats a sysctl that answers EAGAIN, for ever and deaf to signals
    error = pong_panel_request(arg2,value);
    return error==EAGAIN ? EBUSY : error;
}
#define PANEL_CTL(name,i,access,help) \
    SYSCTL_PROC(_kern, OID_AUTO, name, CTLTYPE_INT | CTLFLAG_##access | CTLFLAG_LOCKED, \
                NULL, i, sysctl_pong_panel, "I", help)
PANEL_CTL(pong_panel,0,RW,"0 disable and wake, 1 survey, 2 awake, 3 follow display PM, 4 ten-second blank test");
PANEL_CTL(pong_brightness,1,RW,"NT37705 requested DBV 10..2048, zero before first request");
PANEL_CTL(pong_panel_ui,2,RW,"1 publish brightness services and accept slider, 0 ignore slider");
PANEL_CTL(pong_powerkey,3,RW,"PMK8350 0 stop, 1 observe, 2 short press sleeps or wakes the display");
PANEL_CTL(pong_panel_state,4,RD,"0 disabled, 1 surveyed, 2 awake, 3 sleeping, 4 transition, -1 stopped");
PANEL_CTL(pong_panel_dbv,5,RD,"Last completed DCS 51, zero if none");
PANEL_CTL(pong_panel_skips,6,RD,"Swaps retired while blank without GOP copy");
PANEL_CTL(pong_panel_calls,7,RD,"Native brightness requests accepted");
PANEL_CTL(pong_powerkey_state,8,RD,"0 disabled, 1 up, 2 down, -1 fault");
PANEL_CTL(pong_powerkey_presses,9,RD,"Debounced presses");
PANEL_CTL(pong_panel_ui_ready,10,RD,"0 unpublished, 1 both services published, -1 failed");
PANEL_CTL(pong_panel_dark,11,RD,"Legacy display PM or validated blank");
PANEL_CTL(pong_panel_activity,12,RD,"Successful HID activity updates from contact or key wake");
PANEL_CTL(pong_panel_activity_errors,13,RD,"Failed IOHIDSystem activity updates");
PANEL_CTL(pong_panel_key_blank,14,RD,"Panel held dark by the key until macOS display PM takes over");
PANEL_CTL(pong_volkeys,15,RW,"Volume 0 off, 1 observe, 2 Consumer HID pulses");
PANEL_CTL(pong_volkeys_state,16,RD,"Volume 0 off or arming, 1 up, 2 louder, 3 quieter, 4 both, -1 stopped");
PANEL_CTL(pong_volkeys_plus,17,RD,"Volume increase presses");
PANEL_CTL(pong_volkeys_minus,18,RD,"Volume decrease presses");
PANEL_CTL(pong_powerkey_press,19,RW,"Simulate one key press of 40..3000 ms, needs pong_powerkey 1 or 2");
PANEL_CTL(pong_powerkey_idles,20,RD,"Short presses that asked macOS to sleep the display");
PANEL_CTL(pong_powerkey_longs,21,RD,"Long presses ignored");
PANEL_CTL(pong_powerkey_fallbacks,22,RD,"macOS kept the display on, panel-only sleep, session not locked");
PANEL_CTL(pong_powerkey_waketaps,23,RD,"Right Shift taps sent to wake a sleeping display");
PANEL_CTL(pong_touch_ignored,24,RD,"Contacts on a dark panel, never seen by macOS");
PANEL_CTL(pong_panel_hold_ms,25,RD,"Milliseconds from dark to the copied path before the last sleep");
PANEL_CTL(pong_panel_hold_fails,26,RD,"Zero-copy did not let go in time, panel stayed lit");
PANEL_CTL(pong_touch_wake,27,RW,"1 a finger lights a dark panel, 0 only the power key does as long as it works");
PANEL_CTL(pong_finger_light,28,RW,"Panel at the fingerprint sensor's brightness for that many milliseconds, 1..3000, 0 ends it");

static int
sysctl_pong_pmic SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    enum { size=8192 };
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,size);
    char *text=kalloc_data(size,Z_WAITOK|Z_ZERO);
    if (!text) return ENOMEM;
    const int used=pong_pmic_format(text,size);
    const int error=used<0?EBUSY:SYSCTL_OUT(req,text,(size_t)used+1);
    kfree_data(text,size);
    return error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_pmic, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_MASKED, NULL, 0, sysctl_pong_pmic, "A",
    "Converters and regulators of the power chips: type, status, millivolts, mode, enable (read only)");
