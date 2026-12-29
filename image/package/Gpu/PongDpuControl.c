/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
extern bool pong_usb_active(void);
extern int pong_panel_get(int);
extern unsigned pong_dpu_level(void);
extern int pong_dpu_request(unsigned);
extern int pong_dpu_format(char *, size_t);
extern int pong_dpu_auto(int);
extern int pong_dpu_climb(char *, size_t);
static int sysctl_pong_dpu SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = (int)pong_dpu_level();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    // 8 and 9 only switch early flips off and on, at any level.
    // 10/11, 60..120 and 200..286 set the display clock (PongVsync.h).
    if (value >= 8 && value <= 286) return pong_dpu_request((unsigned)value);
    if (value < 0 || value > 4) return EINVAL;
    if (value && !pong_usb_active()) return ENOTCONN;
    // Panel modes, sleep and the power key exclude no level: the panel
    // worker holds the climb back while the panel is dark. A stopped
    // worker (state -1) keeps the copied path until the next boot.
    if (value && pong_panel_get(4) < 0) return EIO;
    return pong_dpu_request((unsigned)value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu, "I", "Pong 0 GOP 1 survey 2 latch GOP 3 translated GOP 4 WS");
static int sysctl_pong_dpu_auto SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_dpu_auto(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value < 0) return EINVAL;
    if (value && pong_panel_get(4) < 0) return EIO;
    return pong_dpu_auto(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_auto, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu_auto, "I", "1 climb to zero-copy by itself and retry, 0 stay at the present level");
extern int pong_dpu_scale(int);
static int sysctl_pong_dpu_scale SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_dpu_scale(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    return value < 0 ? EINVAL : pong_dpu_scale(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_scale, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu_scale, "I", "Larger desktops: 1 the display controller shrinks them, 0 the CPU does");
extern int pong_ltpo_mode(void);
extern int pong_ltpo_request(int);
static int sysctl_pong_ltpo SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value = pong_ltpo_mode();
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    // XNU repeats a sysctl that answers EAGAIN, for ever and deaf to signals
    error = pong_ltpo_request(value);
    return error==EAGAIN ? EBUSY : error;
}
SYSCTL_PROC(_kern, OID_AUTO, pong_ltpo, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_ltpo, "I", "Panel refresh while idle: 0 always 120 Hz, 1/10/60 slow down but not below, 201/210/260 straight to 1/10/60 Hz");
static int sysctl_pong_dpu_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[2304];
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, sizeof(line));
    int n = arg2 ? pong_dpu_climb(line,sizeof(line)) : pong_dpu_format(line,sizeof(line));
    if (n < 0 || (size_t)n >= sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req, line, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu_stats, "A", "Pong display handoff and latch counters");
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_climb, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 1, sysctl_pong_dpu_stats, "A", "Automatic zero-copy climb, display sleep hold and last refusal");

// The GPU driver asks for the first one from WindowServer, hence readable by all.
extern int pong_ubwc(int);
extern int pong_ubwc_format(char *, size_t);
static int sysctl_pong_ubwc SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = pong_ubwc(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (value < 0) return EINVAL;
    return pong_ubwc(value);
}
SYSCTL_PROC(_hw, OID_AUTO, unixnu_dpu_ubwc_scanout, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_ubwc, "I", "Compressed front buffers: 0 off, 2 WindowServer");
static int sysctl_pong_ubwc_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[256];
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, sizeof(line));
    int n = pong_ubwc_format(line,sizeof(line));
    if (n < 0 || (size_t)n >= sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req, line, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_ubwc_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_ubwc_stats, "A", "Pong compressed front buffer counters");

extern int pong_dpu_scale_format(char *, size_t);
static int sysctl_pong_dpu_scale_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[320];
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, sizeof(line));
    int n = pong_dpu_scale_format(line,sizeof(line));
    if (n < 0 || (size_t)n >= sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req, line, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_dpu_scale_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_dpu_scale_stats, "A", "Pong scaled picture counters");
extern int pong_dpu_colour(int);
static int sysctl_pong_colour SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    int value = pong_dpu_colour(-1);
    int error = sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    return value < 0 ? EINVAL : pong_dpu_colour(value);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_colour, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_colour, "I", "Night Shift and colour filters: 1 the display controller applies them, 0 nothing does");
extern int pong_dpu_colour_format(char *, size_t);
static int sysctl_pong_colour_stats SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp, arg1, arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char line[640];
    if (!req->oldptr) return SYSCTL_OUT(req, NULL, sizeof(line));
    int n = pong_dpu_colour_format(line,sizeof(line));
    if (n < 0 || (size_t)n >= sizeof(line)) return EOVERFLOW;
    return SYSCTL_OUT(req, line, (size_t)n + 1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_colour_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, sysctl_pong_colour_stats, "A", "Pong colour matrix, as macOS sent it and as the panel gets it");
