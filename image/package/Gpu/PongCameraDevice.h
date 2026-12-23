// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongCameraControl.c. The running picture for one program, the camera extension (notes/camera5/ext):
//   /dev/pong-camera the ultrawide on the back, /dev/pong-camera-front the front camera, /dev/pong-camera-main the main camera.
//   One of them at a time: while one is open, or still on its way down, opening any gives EBUSY at once.
//   open    starts the stream     read    the next frame, 64 bytes of struct cam_frame_header and then RAW10; waits up to 100 ms, ETIMEDOUT
//   close   stops it              write   two numbers of 32 bits, exposure and gain, within cam_choice()
// Pictures are private. Only root and the account that macOS has for camera assistants get in. The node's mode says so, and every
// function here asks again who is calling: a descriptor can be handed on.
// The stream runs in a thread of ours, never longer than the device is open. The kernel closes it when the program ends, however
// it ends. It also stops while nobody reads for 2 s or the screen is dark, and goes on with the next read.
//   kern.pong_camera_auto   0 (default) operations 1 to 4 and 6 to 9 have to be run by hand after each start of the phone
//                           1 the first open runs those that are missing
//                           2 the same, and the stream shows what kern.pong_camera_pattern says instead of the picture
//                          -1 (not to be set) the hardware did not do what it should: closed until root writes this again
//   kern.pong_camera_front_auto, kern.pong_camera_main_auto   the same for the others. One that works does not let another loose.
// A node appears when operation 9 has passed for its camera, or when 1 or 2 is written to its switch.

enum {CameraUser=262, CameraWait=100000000, CameraIdle=2000000000};    // _cmiodalassistants; ns
#define CAMERA_CHECKS (((1u<<CamOpRing)-1)&~(1u|1u<<CamOpIdStock))
extern bool pong_panel_dark(void);
static LCK_MTX_DECLARE(device_lock,&camera_group);
static const char *const node_name[CamSensors]={"pong-camera","pong-camera-front","pong-camera-main"};
static struct {
    void *node[CamSensors];
    int major,choice[CamSensors];   // choice: kern.pong_camera_auto, _front_auto, _main_auto
    unsigned sensor;                // which one is open, or was last
    thread_t thread;                // the one that runs the stream
    bool open,running,picture,reading;      // picture: the checks are over, new frames are the stream's
    int error;                      // how the last stream ended
    uint32_t seen,told;             // the last frame that was handed out, and the last one that a reader was woken for
    uint64_t asked;                 // when somebody last read
} device={.major=-1};

static bool camera_user(void)
{
    const kauth_cred_t who=kauth_cred_get();
    return kauth_cred_issuser(who) || kauth_cred_getuid(who)==CameraUser;
}
static bool camera_wanted(void)     // with the lock
{
    return device.open && cam_hw_ns()-device.asked<CameraIdle && !pong_panel_dark();
}
// From cam_hw_ms(): every few milliseconds of an operation, right after a new frame, too.
void cam_device_tick(void)
{
    if (__atomic_load_n(&device.thread,__ATOMIC_RELAXED)!=current_thread()) return;     // root's own operation
    lck_mtx_lock(&device_lock);
    if (device.told!=cam_frames_done(device.sensor)) {device.told=cam_frames_done(device.sensor);wakeup(&device);}
    if (!camera_wanted()) cam_stop_stream();            // each time: an operation that just begins forgets an earlier stop
    lck_mtx_unlock(&device_lock);
}
static bool camera_goes_on(void)
{
    lck_mtx_lock(&device_lock);
    const bool on=camera_wanted();
    lck_mtx_unlock(&device_lock);
    return on;
}
static void camera_stream(void *arg,wait_result_t result)
{
#pragma unused(arg,result)
    static const uint8_t checks[]={CamOpBus,CamOpClocks,CamOpVotes,CamOpIdLinux,CamOpLook,CamOpPll,CamOpStream,CamOpFrame};
    int error=EBUSY;
    bool broken=false;
    lck_mtx_lock(&device_lock);
    const unsigned sensor=device.sensor;                // stays while device.running is set
    const int choice=device.choice[sensor];
    __atomic_store_n(&device.thread,current_thread(),__ATOMIC_RELAXED);
    lck_mtx_unlock(&device_lock);
    if (lck_mtx_try_lock(&camera_lock)) {
        const uint32_t pattern=cam_get(sensor,CamPattern),frames=cam_get(sensor,CamFrames);
        struct cam_state *const c=&camera[sensor];
        error=0;
        if (!pattern) cam_set(sensor,CamPattern,2);            // the first frame in memory has to be known data
        for (unsigned i=0;i<sizeof checks && !error && camera_goes_on();i++)
            if (!(c->passed&1u<<checks[i])) error=choice>0 ? cam_run(c,checks[i]) : EAGAIN;
        if (!error && camera_goes_on()) {
            cam_set(sensor,CamPattern,choice==2 ? pattern : 0);
            cam_set(sensor,CamFrames,0);
            lck_mtx_lock(&device_lock);
            device.seen=cam_frames_done(sensor);              // nothing from before
            device.picture=true;
            lck_mtx_unlock(&device_lock);
            error=cam_run(c,CamOpRing);
        }
        cam_set(sensor,CamPattern,pattern);
        cam_set(sensor,CamFrames,frames);
        // Not after a stop because of the desktop (console gone, GPU busy): that names no register.
        broken=cam_locked() || (error==EIO && (c->down_faults || (c->up.why && c->up.window<CamWindows)));
        lck_mtx_unlock(&camera_lock);
    }
    if (error) printf("pong-camera: %s: error %d%s\n",node_name[sensor],error,broken ? ", closed until its auto switch is written" : "");
    lck_mtx_lock(&device_lock);
    if (broken) device.choice[sensor]=-1;
    device.error=error;
    device.running=device.picture=false;
    __atomic_store_n(&device.thread,NULL,__ATOMIC_RELAXED);
    wakeup(&device);
    lck_mtx_unlock(&device_lock);
    thread_terminate(current_thread());
}
static int camera_start(void)       // with the lock, which the new thread waits for
{
    thread_t thread;
    if (kernel_thread_start(camera_stream,NULL,&thread)!=KERN_SUCCESS) return ENOMEM;
    thread_deallocate(thread);
    device.running=true;
    device.error=0;
    return 0;
}
static int camera_open(dev_t dev,int flags,int type,struct proc *p)
{
#pragma unused(flags,type,p)
    if (!camera_user()) return EPERM;
    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    lck_mtx_lock(&device_lock);
    int error=0;
    if (device.open || device.running) error=EBUSY;     // by whichever camera
    else if (device.choice[sensor]<0) error=ENXIO;
    else if (!device.choice[sensor] && (camera[sensor].passed&CAMERA_CHECKS)!=CAMERA_CHECKS) error=EAGAIN;      // cam_run() asks again
    else {
        device.sensor=sensor;
        device.asked=cam_hw_ns();
        device.open=!(error=camera_start());
    }
    lck_mtx_unlock(&device_lock);
    return error;
}
// Not a question of who calls. The kernel lets no open come between the last user's end and this.
static int camera_close(dev_t dev,int flags,int type,struct proc *p)
{
#pragma unused(flags,type,p)
    lck_mtx_lock(&device_lock);
    if (!device.open || (unsigned)minor(dev)!=device.sensor) {lck_mtx_unlock(&device_lock);return 0;}
    device.open=false;
    cam_stop_stream();
    // A frame and the way down take 0.2 s, one of the checks up to 1 s. The thread stops even if this gives up.
    for (unsigned i=0;i<50 && device.running;i++) {
        struct timespec rest={0,CameraWait};
        msleep(&device,&device_lock,PZERO,"pongcam",&rest);
    }
    lck_mtx_unlock(&device_lock);
    return 0;
}
static int camera_read(dev_t dev,struct uio *uio,int flags)
{
#pragma unused(flags)
    if (!camera_user()) return EPERM;
    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    const struct cam_shape shape=cam_shape(sensor);
    const uint32_t bytes=shape.stride*shape.shown;
    if (uio_resid(uio)<(user_ssize_t)(sizeof(struct cam_frame_header)+bytes)) return EINVAL;
    struct cam_frame_header header;
    unsigned slot=0;
    bool held=false;
    const uint64_t start=cam_hw_ns();
    lck_mtx_lock(&device_lock);
    int error=!device.open || device.sensor!=sensor ? ENXIO : device.reading ? EBUSY : 0;    // one reader, so that the ring never runs dry
    if (!error) {
        device.reading=true;
        device.asked=start;
        if (!device.running && !device.error && !pong_panel_dark()) error=camera_start();       // it had only paused
        while (!error) {
            if (device.picture && cam_frame_hold(sensor,&slot,&header)) {
                held=header.sequence!=device.seen;
                if (held) {device.seen=header.sequence;break;}
                cam_frame_release(sensor,slot);
            }
            if (!device.running && device.error) error=device.error;
            else if (cam_hw_ns()-start>=CameraWait) error=ETIMEDOUT;
            else {
                struct timespec rest={0,CameraWait/5};
                error=msleep(&device,&device_lock,PZERO|PCATCH,"pongcam",&rest);
                if (error==EWOULDBLOCK) error=0;
            }
        }
        lck_mtx_unlock(&device_lock);
        if (held) {
            error=uiomove((const char *)&header,(int)sizeof header,uio);
            if (!error) error=uiomove(cam_frame_data(sensor,slot),(int)bytes,uio);
            cam_frame_release(sensor,slot);
        }
        lck_mtx_lock(&device_lock);
        device.reading=false;
    }
    lck_mtx_unlock(&device_lock);
    return error;
}
static int camera_write(dev_t dev,struct uio *uio,int flags)
{
#pragma unused(flags)
    if (!camera_user()) return EPERM;
    const unsigned sensor=(unsigned)minor(dev);
    if (sensor>=CamSensors) return ENXIO;
    uint32_t value[2];                                  // exposure, gain
    if (uio_resid(uio)!=(user_ssize_t)sizeof value) return EINVAL;
    const int error=uiomove((const char *)value,(int)sizeof value,uio);
    if (error) return error;
    for (unsigned i=0;i<2;i++) {
        const struct cam_choice k=cam_choice(sensor,CamExposure+i);
        if (value[i]<k.low || value[i]>k.high) return EINVAL;
    }
    return cam_set(sensor,CamExposure,value[0]) && cam_set(sensor,CamGain,value[1]) ? 0 : EINVAL;
}
static const struct cdevsw camera_cdevsw={
    .d_open=camera_open,.d_close=camera_close,.d_read=camera_read,.d_write=camera_write,.d_ioctl=eno_ioctl,
    .d_stop=eno_stop,.d_reset=eno_reset,.d_ttys=NULL,.d_select=eno_select,.d_mmap=eno_mmap,.d_strategy=eno_strat,
    .d_reserved_1=eno_getc,.d_reserved_2=eno_putc,.d_type=0,
};
static int camera_publish(unsigned sensor)
{
    lck_mtx_lock(&device_lock);
    if (device.major<0) device.major=cdevsw_add(-1,&camera_cdevsw);
    if (device.major>=0 && !device.node[sensor])
        device.node[sensor]=devfs_make_node(makedev(device.major,(int)sensor),DEVFS_CHAR,CameraUser,0,0600,"%s",node_name[sensor]);
    const bool made=device.node[sensor]!=NULL;
    lck_mtx_unlock(&device_lock);
    return made ? 0 : ENOMEM;
}
static int camera_auto SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    int value=device.choice[arg2];
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<0 || value>2) return EINVAL;
    lck_mtx_lock(&device_lock);
    device.choice[arg2]=value;
    lck_mtx_unlock(&device_lock);
    return value ? camera_publish((unsigned)arg2) : 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_front_auto,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,CamFront,camera_auto,"I",
    "Pong front camera for apps: 0 after the checks by hand 1 checks at the first open 2 same, with the test pattern");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_main_auto,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,CamMain,camera_auto,"I",
    "Pong main camera for apps: 0 after the checks by hand 1 checks at the first open 2 same, with the test pattern");
SYSCTL_PROC(_kern,OID_AUTO,pong_camera_auto,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,CamBack,camera_auto,"I",
    "Pong camera for apps: 0 after the checks by hand 1 checks at the first open 2 same, with the test pattern");
