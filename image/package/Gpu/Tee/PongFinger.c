/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * For the fingerprint service (phone/finger): where the finger is. kern.pong_finger_touch: "DOWN X Y", panel pixels, the last place while
 * no finger is on the glass. Root only: it tells about every touch. */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
extern uint64_t pong_touch_finger;          /* TouchReports.h */
static int sysctl_pong_finger_touch SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    const uint64_t f=__atomic_load_n(&pong_touch_finger,__ATOMIC_ACQUIRE);
    char text[24];
    snprintf(text,sizeof text,"%u %u %u",(unsigned)(f>>32),(unsigned)(f&0xffff),(unsigned)(f>>16&0xffff));
    return SYSCTL_OUT(req,text,strlen(text)+1);
}
SYSCTL_PROC(_kern, OID_AUTO, pong_finger_touch, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_pong_finger_touch, "A", "First finger: down x y");
