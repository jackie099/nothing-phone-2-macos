// SPDX-License-Identifier: BSD-2-Clause-Patent
// The lights on the back (an AW20036 with 34 LEDs): one brightness for all of them. Off, and the chip untouched, until root writes
// kern.pong_glyph. PongAw20036Device.cpp talks to the chip with the maker's current step and balance; its brightest is the maker's default.
// The chip shares its bus (QUP0 SE5) with the USB repeater of the host role (Usb/Host/PongHostPhy.h): pong_qup5_lock is for both.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include "PongAw20036Device.h"

bool pong_qup5_lock(void);
void pong_qup5_unlock(void);
static LCK_GRP_DECLARE(lights_group,"pong lights");
static LCK_MTX_DECLARE(bus_lock,&lights_group);
static LCK_MTX_DECLARE(lights_lock,&lights_group);
bool pong_qup5_lock(void) {lck_mtx_lock(&bus_lock);return true;}
void pong_qup5_unlock(void) {lck_mtx_unlock(&bus_lock);}

static struct {bool ready; int level; unsigned starts,chip; LedBacklightStatus last;} lights;

static int lights_level SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    const LedBacklightBoardOps *chip=pong_aw20036_board_ops();
    int level=lights.level;
    int error=sysctl_handle_int(oidp,&level,0,req);
    if (error || !req->newptr) return error;
    if (level<0 || level>chip->info->default_max_level) return EINVAL;
    lck_mtx_lock(&lights_lock);
    // After a bus error the chip is started anew, for 0 as well: nobody knows what it shows. 0 leaves a chip alone that was never started.
    for (int tries=0;tries<2 && (level || lights.starts);tries++) {
        error=0;
        if (!lights.ready) {
            lights.ready=chip->init(++lights.starts,&lights.last);
            lights.chip=lights.last.chip_id;
            if (!lights.ready) error=ENXIO;
        }
        if (!error && !chip->set_level((uint8_t)level,&lights.last)) {lights.ready=false;error=EIO;}
        if (!error) {lights.level=level;break;}
    }
    lck_mtx_unlock(&lights_lock);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_glyph,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,lights_level,"I","Lights on the back: 0 off, 1..128 brightness");

static int lights_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[256];
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    lck_mtx_lock(&lights_lock);
    const LedBacklightStatus s=lights.last;
    const int n=scnprintf(text,sizeof text,"%s, brightness %d, %u starts, %u changes; chip %#x sleep %#x current %#x rows %#x; pin %#x %#x; bus error %u status %#x\n",
        lights.ready ? "ready" : "untouched or stopped",lights.level,lights.starts,s.updates,lights.chip,s.sleep_reg,s.global_reg,s.aux_reg,
        s.enable_pin_cfg,s.enable_pin_io,s.error_code,s.error_status);
    lck_mtx_unlock(&lights_lock);
    return SYSCTL_OUT(req,text,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_glyph_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED|CTLFLAG_MASKED,NULL,0,lights_status,"A","Lights on the back: the chip's answers (read only)");
