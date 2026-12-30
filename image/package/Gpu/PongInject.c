/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Board control archive. No persistent text, readback or command logging. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <pexpert/pexpert.h>
extern int pong_touch_inject(const char *);
extern int pong_keyboard_inject(char *);
bool pong_inject_enabled(void);
bool pong_inject_enabled(void) {
    const char *p=PE_boot_args();
    bool found=false;
    while (p && *p) {
        while (*p==' ' || *p=='\t') ++p;
        const char *word=p;
        while (*p && *p!=' ' && *p!='\t') ++p;
        size_t n=p-word;
        if (n>=11 && !memcmp(word,"pong-inject",11) && (n==11 || word[11]=='=')) {
            if (found || n!=13 || memcmp(word,"pong-inject=1",13)) return false;
            found=true;
        }
    }
    return found;
}

static int sysctl_pong_inject SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1)
    if (!kauth_cred_issuser(kauth_cred_get()) || !pong_inject_enabled()) return EPERM;
    if (!req->newptr || req->newidx || !req->newlen) return EINVAL;
    char text[5+128+1];
    size_t n=req->newlen;
    if (n>=sizeof(text)) return E2BIG;
    int rc=SYSCTL_IN(req,text,n);
    if (!rc) {
        if (text[n-1]==0) --n;
        text[n]=0;
        for (size_t i=0;i<n;i++)
            if (text[i]<' ' || text[i]>'~') { rc=EINVAL; break; }
        if (!rc) rc=arg2 ? pong_keyboard_inject(text) : pong_touch_inject(text);
    }
    memset(text,0,sizeof(text));
    __asm__ volatile("" : : "r"(text) : "memory");
    return rc;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_touch_inject, CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_inject, "A", "Pong development touch (panel pixels)");
SYSCTL_PROC(_kern, OID_AUTO, pong_kbd_inject, CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED,
    NULL, 1, sysctl_pong_inject, "A", "Pong development keyboard (US)");

/* For the turning of the desktop (phone/sensors): never in the middle of a drag. At most a day, also before the first touch. */
extern uint64_t pong_touch_lifted_at;
static int sysctl_pong_touch_lifted SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    uint64_t at=__atomic_load_n(&pong_touch_lifted_at,__ATOMIC_ACQUIRE),ns=0; int ms=0;
    if (at!=1) {
        absolutetime_to_nanoseconds(mach_absolute_time()-at,&ns);
        ms=!at||ns>=86400000000000ull ? 86400000 : ns<1000000 ? 1 : (int)(ns/1000000);
    }
    return sysctl_handle_int(oidp,&ms,0,req);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_touch_lifted, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_touch_lifted, "I", "Milliseconds since the last finger left the screen, 0 while one is on it");

/* Rate of repeated touch moves. Contact changes are never delayed. */
extern unsigned pong_touch_hz;
static int sysctl_pong_touch_hz SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    int hz=(int)__atomic_load_n(&pong_touch_hz,__ATOMIC_RELAXED);
    int rc=sysctl_handle_int(oidp,&hz,0,req);
    if (rc || !req->newptr) return rc;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if ((hz<30 || hz>120) && (hz<1000 || hz>1085)) return EINVAL;
    __atomic_store_n(&pong_touch_hz,(unsigned)hz,__ATOMIC_RELAXED);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_touch_hz, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_touch_hz, "I", "Pong touch move reports per second (30 to 120), or 1000 + 0.1 ms after each panel refresh");

/* Sensor read time that every synced round with a finger is started early by, in microseconds. */
extern uint64_t pong_touch_lead;
extern void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *result);
extern unsigned pong_touch_mimic;
static int sysctl_pong_touch_lead SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    uint64_t ns=0;
    absolutetime_to_nanoseconds(__atomic_load_n(&pong_touch_lead,__ATOMIC_RELAXED),&ns);
    int us=(int)(ns/1000);
    return sysctl_handle_int(oidp,&us,0,req);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_touch_lead, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_touch_lead, "I", "Pong touch sensor read time in microseconds");
static int sysctl_pong_touch_mimic SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    int on=(int)__atomic_load_n(&pong_touch_mimic,__ATOMIC_RELAXED);
    int rc=sysctl_handle_int(oidp,&on,0,req);
    if (rc || !req->newptr) return rc;
    if (!kauth_cred_issuser(kauth_cred_get()) || !pong_inject_enabled()) return EPERM;
    if (on!=0 && on!=1) return EINVAL;
    __atomic_store_n(&pong_touch_mimic,(unsigned)on,__ATOMIC_RELAXED);
    return 0;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_touch_mimic, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_touch_mimic, "I", "Pong test: injected gestures read the sensor like a finger");
