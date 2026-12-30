// SPDX-License-Identifier: BSD-2-Clause-Patent
// Root only, and nothing happens until asked for. One operation at a time, finished when the write returns.
//   kern.pong_camera_sensor  0 the ultrawide on the back (default)   1 the front camera   2 the main camera on the back.
//                            Every name below means the chosen one.
//                            Each has its own passed operations, settings, status and frames. EBUSY while an operation runs.
//   kern.pong_camera         1 bus clocks, command db, pins (reads)   2 camera clock block (reads)   3 votes (read requests)
//                            4 chip ID in Linux' order   5 chip ID in the stock order   (from 4 on: power up, and down again)
//                            6 look at PLL0, CSIPHY2 (front 5, main 1), CSID-lite0, write engine, SMMU (reads)   7 PLL0 on and off
//                            8 sensor streams, packets are counted, nothing is written to memory
//                            9 one frame into memory   10 frames into a ring, until the limit or a stop
//   kern.pong_camera_status  one line: result, exact phase and register of a stop, what was put back
//   kern.pong_camera_detail  every clock, power switch, rail and pin: before, last seen, verdict; and the picture path's registers
//   kern.pong_camera_stop    1 ends operation 10 after its current frame
//   kern.pong_camera_frame   the newest finished frame: 64 bytes of struct cam_frame_header, then RAW10. A shorter read gets the header.
//   kern.pong_camera_pattern, _exposure, _gain, _frames, _by_frame, _settle   see cam_choice() in PongCameraPart.h
//   kern.pong_camera_focus   main camera only: 0 the focus motor gets no power (default)   1 to 4095 a position (351 far, 3291 close).
//                            Whether there is power is decided at the start of an operation, the position can change while it runs.
//   kern.pong_camera_auto, _front_auto, _main_auto, /dev/pong-camera, /dev/pong-camera-front, /dev/pong-camera-main, the way for the
//   camera extension: see PongCameraDevice.h. These do not depend on kern.pong_camera_sensor.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <mach/thread_act.h>
#include <sys/conf.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include "PongCamera.h"

static LCK_GRP_DECLARE(camera_group,"pong.camera");
static LCK_MTX_DECLARE(camera_lock,&camera_group);
static LCK_MTX_DECLARE(camera_reader,&camera_group);
static struct cam_state camera[CamSensors]={[CamFront]={.sensor=CamFront},[CamMain]={.sensor=CamMain}};
static unsigned chosen_sensor;          // kern.pong_camera_sensor, changed with the lock
static unsigned sensor_now(void) {return __atomic_load_n(&chosen_sensor,__ATOMIC_RELAXED);}
#include "PongCameraDevice.h"

// For a deep sleep, by its last core.
bool pong_camera_busy(void);
bool pong_camera_busy(void)
{
    for (unsigned i=0;i<CamSensors;i++) if (camera[i].running) return true;
    return false;
}
static int camera_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)camera[sensor_now()].op;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<=0 || !cam_op_known((unsigned)value)) return EINVAL;
    if (!lck_mtx_try_lock(&camera_lock)) return EBUSY;
    const unsigned sensor=sensor_now();
    error=cam_run(&camera[sensor],(unsigned)value);
    lck_mtx_unlock(&camera_lock);
    if (!error && value==CamOpFrame) camera_publish(sensor);
    return error==EAGAIN ? ENOTSUP : error;                     // an operation before it is missing. Never EAGAIN: XNU repeats such a sysctl for ever
}
static int camera_sensor SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)sensor_now();
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>=CamSensors) return EINVAL;
    if (!lck_mtx_try_lock(&camera_lock)) return EBUSY;
    __atomic_store_n(&chosen_sensor,(unsigned)value,__ATOMIC_RELAXED);
    lck_mtx_unlock(&camera_lock);
    return 0;
}
static int camera_text SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1)
    enum {Size=16384};
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    char *text=kalloc_data(Size,Z_WAITOK|Z_ZERO);
    if (!text) return ENOMEM;
    if (lck_mtx_try_lock(&camera_lock)) {
        if (arg2) cam_detail(&camera[sensor_now()],text,Size);
        else cam_summary(&camera[sensor_now()],text,Size);
        lck_mtx_unlock(&camera_lock);
    } else {
        // The one that runs, whichever is chosen: an app may have started it. A phase is always a constant string.
        const unsigned one=camera[CamMain].running ? CamMain : camera[CamFront].running ? CamFront : CamBack;
        const char *phase=camera[one].phase;
        snprintf(text,Size,"%srunning, phase=%s frames=%u",cam_who(one),phase ? phase : "?",cam_frames_done(one));
    }
    int error=SYSCTL_OUT(req,text,strlen(text)+1);
    kfree_data(text,Size);
    return error;
}
static int camera_option SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=(int)cam_get(sensor_now(),(unsigned)arg2);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    return value>=0 && cam_set(sensor_now(),(unsigned)arg2,(uint32_t)value) ? 0 : EINVAL;
}
static int camera_stop SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=0;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value!=1) return EINVAL;
    cam_stop_stream();
    return 0;
}
static int camera_frame SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    struct cam_frame_header header={0};
    unsigned slot=0;
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr) return EPERM;
    const unsigned sensor=sensor_now();
    const struct cam_shape shape=cam_shape(sensor);
    const size_t bytes=(size_t)shape.stride*shape.shown;
    if (!req->oldptr) return SYSCTL_OUT(req,NULL,sizeof(header)+bytes);
    if (req->oldlen<sizeof(header)) return ENOMEM;
    if (!lck_mtx_try_lock(&camera_reader)) return EBUSY;     // one reader at a time, so that the ring never runs dry
    int error=ENOENT;
    if (cam_frame_hold(sensor,&slot,&header)) {
        error=SYSCTL_OUT(req,&header,sizeof(header));
        if (!error && req->oldlen>=sizeof(header)+bytes) error=SYSCTL_OUT(req,cam_frame_data(sensor,slot),bytes);
        cam_frame_release(sensor,slot);
    }
    lck_mtx_unlock(&camera_reader);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_sensor,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,camera_sensor,"I",
    "Pong camera: 0 back 1 front 2 main, for all other names");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,camera_control,"I",
    "Pong camera 1 bus 2 clocks 3 votes 4 chip ID (Linux order) 5 chip ID (stock order) 6 look 7 PLL0 8 count 9 frame 10 stream");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,0,camera_text,"A","Pong camera result");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_detail,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,1,camera_text,"A","Pong camera registers before and after");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_stop,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,camera_stop,"I","Pong camera: 1 ends the running stream");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_frame,CTLTYPE_OPAQUE|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,0,camera_frame,"S","Pong camera: newest finished frame");
#define OPTION(name,option,text) SYSCTL_PROC(_kern,OID_AUTO,pong_camera_##name,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED, \
    NULL,option,camera_option,"I","Pong camera: " text)
OPTION(pattern,CamPattern,"0 picture 1 one colour 2 colour bars 3 fading bars 4 noise");
OPTION(exposure,CamExposure,"exposure in lines: back of 8 us, 4 to 4130; front of 4.37 us, 8 to 7558; main of 8.71 us, 8 to 3764");
OPTION(gain,CamGain,"gain, 32 is one: back and main 32 to 2048, front 32 to 512");
OPTION(frames,CamFrames,"length of a stream, 0 until stopped");
OPTION(by_frame,CamByFrame,"write engine 0 counts lines 1 whole frames");
OPTION(settle,CamSettle,"receiver lanes, settle time in 2.5 ns");
OPTION(focus,CamFocus,"main camera: 0 motor without power, 1 to 4095 its position");
