// SPDX-License-Identifier: BSD-2-Clause-Patent
// The shipped control and device code with the shipped camera core on the model of the phone: who gets in, what stops the sensor, and that
// only one of the cameras runs. "device back", "device front", "device main": everything with that camera; "device pair": all.
#include "kernel.h"
#include "PongCamera.h"
static struct cam_state camera[CamSensors];
static unsigned cam;
#define state camera[cam]               // the model looks at it, too
#include "../model.c"
#undef state
static uint64_t device_clock(void) {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)*FAST;}
static atomic_bool dark;
bool pong_panel_dark(void) {return dark;}
#define cam_hw_ns device_clock          // the model's own time stands still between operations
#define printf(...) (void)0
#include "PongCameraControl.c"
#undef printf

enum {Root=0, Camera=262, MOST=64+5120*3072};
static uint8_t buffer[MOST];
static struct cam_shape shape;          // of the camera under test
#define FULL ((ssize_t)(64+shape.stride*shape.shown))
static struct cam_frame_header got;
static atomic_uint operations;          // sleeps of an operation: something is going on in the hardware
static uint64_t model_at;
static void pace(void)                  // the model's time is made to last as long as the device's
{
    operations++;
    if (m.ns>model_at && m.ns-model_at<1000000000) usleep((useconds_t)((m.ns-model_at)/1000/FAST));
    model_at=m.ns;
    cam_device_tick();
}
#define AS(id,call) ({const uid_t old=caller.uid;caller.uid=(id);const int rc_=(call);caller.uid=old;rc_;})
static int do_open(void) {return device_switch->d_open(makedev(40,cam),0,0,NULL);}
static int do_close(void) {return device_switch->d_close(makedev(40,cam),0,0,NULL);}
static int do_read(void)
{
    struct uio u={buffer,FULL,false};
    const int rc=device_switch->d_read(makedev(40,cam),&u,0);
    if (!rc) {CHECK(!u.left,"%zd bytes short",u.left);memcpy(&got,buffer,sizeof got);}
    return rc;
}
static int do_write(uint32_t exposure,uint32_t gain)
{
    uint32_t v[2]={exposure,gain};
    struct uio u={(uint8_t *)v,sizeof v,true};
    return device_switch->d_write(makedev(40,cam),&u,0);
}
static int next(void)                   // as the extension does it
{
    for (unsigned i=0;i<200;i++) {const int rc=do_read();if (rc!=ETIMEDOUT) return rc;}
    return ETIMEDOUT;
}
static unsigned in_sensor(void) {return cam ? front16(0x202) : m.sensor[0x202/2];}
static int put(int (*what)(struct sysctl_req *),int value) {struct sysctl_req r={NULL,0,&value,sizeof value};return what(&r);}
static int look_at(int (*what)(struct sysctl_req *)) {int v=-99;struct sysctl_req r={&v,sizeof v,NULL,0};CHECK(!what(&r),"sysctl");return v;}
static bool running(void) {lck_mtx_lock(&device_lock);const bool on=device.running || device.thread;lck_mtx_unlock(&device_lock);return on;}
__attribute__((no_sanitize("thread"))) static unsigned passed(void) {return camera[cam].passed;}
// Under a sanitizer the model needs up to half a second of the device's clock for a frame, so this only tells late from never.
static void stopped(void) {const uint64_t since=cam_hw_ns();while (running() && cam_hw_ns()-since<30ull*CameraIdle) usleep(1000);}
static void quiet(const char *when)     // nothing runs and nothing has power
{
    CHECK(!running(),"%s: still running",when);
    const unsigned n=operations;
    usleep(20000);
    CHECK(n==operations && !domain() && !m.streaming && !m.route_leased && !m.leased,"%s: the camera is still on",when);
    for (unsigned s=0;s<CamSensors;s++) CHECK(cam_get(s,CamPattern)==2 && cam_get(s,CamFrames)==5,"%s: settings of root changed: pattern %u frames %u",when,cam_get(s,CamPattern),cam_get(s,CamFrames));
}
static int (*switch_of(unsigned which))(struct sysctl_req *)
{
    return which==CamMain ? sysctl_pong_camera_main_auto : which ? sysctl_pong_camera_front_auto : sysctl_pong_camera_auto;
}
static const char *const names[CamSensors]={"pong-camera","pong-camera-front","pong-camera-main"};
#define OTHERS(s) for (unsigned s=0;s<CamSensors;s++) if (s!=cam)
static void fresh(int choice)           // the phone has just started
{
    for (unsigned s=0;s<CamSensors;s++) camera[s]=(struct cam_state){.sensor=s};
    memset(&shared,0,sizeof shared);
    power_on();
    set_fault(None,0,0);
    model_at=0;
    memset(device.choice,0,sizeof device.choice);
    device.error=0;
    dark=false;
    CHECK(!AS(Root,put(sysctl_pong_camera_sensor,(int)cam)) && AS(Root,look_at(sysctl_pong_camera_sensor))==(int)cam,"sensor");
    if (choice) CHECK(!AS(Root,put(switch_of(cam),choice)),"auto");
}

static const uid_t others[]={1,99,261,263,501,502,(uid_t)-2};
static void one(void)
{
    static int (*const doors[])(struct sysctl_req *)={sysctl_pong_camera,sysctl_pong_camera_status,sysctl_pong_camera_detail,sysctl_pong_camera_stop,
        sysctl_pong_camera_frame,sysctl_pong_camera_pattern,sysctl_pong_camera_exposure,sysctl_pong_camera_gain,sysctl_pong_camera_frames,
        sysctl_pong_camera_by_frame,sysctl_pong_camera_settle,sysctl_pong_camera_auto,sysctl_pong_camera_front_auto,sysctl_pong_camera_main_auto,sysctl_pong_camera_focus,sysctl_pong_camera_sensor};
    struct node *const mine=&node[cam];
    unsigned foreign=0;                 // nodes of the others
    int (*const auto_switch)(struct sysctl_req *)=switch_of(cam);

    // Nothing there and nothing touched until root asks for it.
    fresh(0);
    for (unsigned s=0;s<CamSensors;s++) CHECK(!device_switch && !node[s].made,"a node from the start");
    for (unsigned i=0;i<sizeof doors/sizeof *doors;i++) for (unsigned k=0;k<8;k++) {
        int value=1;
        struct sysctl_req r={buffer,sizeof buffer,k&1 ? &value : NULL,sizeof value};
        CHECK(AS(k<7 ? others[k] : (uid_t)Camera,doors[i](&r))==EPERM,"control %u is open to %u",i,k);
    }
    CHECK(AS(Root,put(auto_switch,3))==EINVAL && AS(Root,put(auto_switch,-1))==EINVAL,"auto takes anything");
    CHECK(AS(Root,put(sysctl_pong_camera_sensor,3))==EINVAL && AS(Root,put(sysctl_pong_camera_sensor,-1))==EINVAL,"a fourth camera");
    CHECK(AS(Root,put(sysctl_pong_camera_focus,500))==(cam==CamMain ? 0 : EINVAL) && AS(Root,put(sysctl_pong_camera_focus,4096))==EINVAL && !AS(Root,put(sysctl_pong_camera_focus,0)),"focus");
    CHECK(!camera_publish(cam) && mine->made==1 && mine->uid==Camera && mine->mode==0600 && !strcmp(mine->name,names[cam]),"node %s",mine->name);
    OTHERS(s) foreign+=node[s].made;
    CHECK(AS(Camera,do_open())==EAGAIN && AS(Root,do_open())==EAGAIN && !m.accesses,"open without checks");
    // In the wrong order: refused, and never with EAGAIN, because macOS repeats such a sysctl for ever.
    CHECK(AS(Root,put(sysctl_pong_camera,2))!=EAGAIN && !m.accesses,"a sysctl that never ends");
    CHECK(AS(Root,put(sysctl_pong_camera,9))==ENOTSUP && AS(Root,put(sysctl_pong_camera,4))==ENOTSUP && !m.accesses,"operations before the ones they need");
    for (int op=1;op<=8;op++) if (op!=5) {
        CHECK(!AS(Root,put(sysctl_pong_camera,op)),"operation %d",op);
        CHECK(AS(Camera,do_open())==EAGAIN,"open after operation %d",op);
    }
    puts("ok controls: root only; no node before it is asked for; no stream before all checks have passed by hand");

    // By hand, then the picture.
    CHECK(!AS(Root,put(sysctl_pong_camera,9)) && camera[cam].passed==CAMERA_CHECKS && CAMERA_CHECKS==0x3de,"passed=%x",camera[cam].passed);
    OTHERS(s) {CHECK(!camera[s].passed,"camera %u passed=%x",s,camera[s].passed);foreign+=node[s].made;}
    CHECK(mine->made==1 && !foreign,"%u nodes, %u of others",mine->made,foreign);
    for (unsigned i=0;i<7;i++) CHECK(AS(others[i],do_open())==EPERM,"open as %u",others[i]);
    CHECK(!device.open && !device.running,"a refused open started something");
    CHECK(!AS(Camera,do_open()),"open");
    CHECK(AS(Camera,do_open())==EBUSY && AS(Root,do_open())==EBUSY,"open twice");
    CHECK(!AS(Camera,next()) && got.magic==CAM_MAGIC && got.sensor==cam && got.width==shape.width && got.height==shape.shown && !got.pattern && got.sequence>1,"first picture: %u of pattern %u",got.sequence,got.pattern);
    uint32_t last=got.sequence;
    for (unsigned n=0;n<10;n++) {
        CHECK(!AS(Camera,next()) && got.sequence>last,"picture %u after %u",got.sequence,last);
        last=got.sequence;
        for (unsigned y=0;y<shape.shown;y+=191) for (unsigned x=0;x<shape.width;x+=97) {
            const uint8_t *q=buffer+64+y*shape.stride+x/4*5;
            const unsigned v=(unsigned)q[x%4]<<2|(q[4]>>x%4*2&3),first=(unsigned)buffer[64]<<2|(buffer[68]&3);
            CHECK(v==((first+pixel(0,x,y,0))&1023),"pixel %u,%u of a torn or foreign frame",x,y);
        }
    }
    // A descriptor in other hands is worth nothing.
    for (unsigned i=0;i<7;i++) {
        memset(buffer,0x77,sizeof buffer);
        CHECK(AS(others[i],do_read())==EPERM && AS(others[i],do_write(1000,64))==EPERM,"read or write as %u",others[i]);
        for (unsigned k=0;k<sizeof buffer;k++) CHECK(buffer[k]==0x77,"byte %u for %u",k,others[i]);
    }
    puts("ok reading: whole new frames in order for the camera's account; EPERM for seven other accounts, also with an open descriptor");

    static const uint32_t limit[CamSensors][4]={{4,4130,32,2048},{8,7558,32,512},{8,3764,32,2048}},usual[CamSensors][2]={{0x100,0xc0},{2290,0x80},{1148,0x80}};
    const uint32_t *const l=limit[cam];
    CHECK(AS(Camera,do_write(l[0]-1,64))==EINVAL && AS(Camera,do_write(l[1]+1,64))==EINVAL && AS(Camera,do_write(1000,l[2]-1))==EINVAL && AS(Camera,do_write(1000,l[3]+1))==EINVAL,"limits");
    for (unsigned s=0;s<CamSensors;s++) CHECK(cam_get(s,CamExposure)==usual[s][0] && cam_get(s,CamGain)==usual[s][1],"a refused write changed something");
    CHECK(!AS(Camera,do_write(1234,77)),"write");
    for (unsigned n=0;n<6 && got.exposure!=1234;n++) CHECK(!AS(Camera,next()),"read");
    CHECK(got.exposure==1234 && got.gain==77 && in_sensor()==1234,"exposure %u gain %u, sensor %u",got.exposure,got.gain,in_sensor());
    OTHERS(s) CHECK(cam_get(s,CamExposure)==usual[s][0] && cam_get(s,CamGain)==usual[s][1],"exposure of camera %u changed",s);
    OTHERS(s) CHECK(AS(Root,put(sysctl_pong_camera_sensor,(int)s))==EBUSY,"another camera in the middle of an operation");
    CHECK(AS(Root,put(sysctl_pong_camera,4))==EBUSY && AS(Root,put(sysctl_pong_camera,10))==EBUSY,"two operations at once");
    struct uio small={buffer,FULL-1,false};
    CHECK(AS(Camera,camera_read(makedev(40,cam),&small,0))==EINVAL,"a buffer that is too small");
    signalled=true;
    CHECK(AS(Camera,next())==EINTR || AS(Camera,next())==EINTR,"a signal does not end the wait");
    signalled=false;
    puts("ok exposure and gain: within the driver's limits, both or none, seen in the frames; no other operation in between");

    // The end of the program is a close, at any moment.
    CHECK(!AS(Camera,do_close()),"close");
    quiet("after close");
    CHECK(AS(Camera,do_read())==ENXIO,"a read behind the close");
    quiet("after a read behind the close");
    for (unsigned n=0;n<6;n++) {
        CHECK(!AS(Camera,do_open()),"open again");
        usleep(n*9000);
        CHECK(!AS(others[n],do_close()),"close");      // the last user of a descriptor may be anybody
        quiet("closed early");
    }
    CHECK(!AS(Camera,do_open()) && !AS(Camera,next()) && got.sequence>last,"an old picture: %u after %u",got.sequence,last);

    // A program that hangs, and a dark screen: the sensor stops, and goes on when somebody reads.
    stopped();
    quiet("nobody reads");
    CHECK(device.open && !AS(Camera,next()),"does not go on");
    dark=true;
    last=cam_frames_done(cam);
    stopped();
    CHECK(cam_frames_done(cam)-last<=2,"%u frames in the dark",cam_frames_done(cam)-last);        // more: it only stopped because nobody read
    quiet("dark");
    last=cam_frames_done(cam);
    for (unsigned n=0;n<5;n++) CHECK(AS(Camera,do_read())==ETIMEDOUT && !running(),"a picture in the dark");
    dark=false;
    CHECK(!AS(Camera,next()) && got.sequence>last,"does not go on");
    CHECK(!AS(Camera,do_close()),"close");
    quiet("after the pauses");
    puts("ok stop: on close at any moment (7 of them), when nobody reads, when the screen is dark");

    // The first open runs what is missing. A pattern never reaches an app that did not ask for one.
    for (int choice=1;choice<=2;choice++) {
        fresh(choice);
        CHECK(!camera[cam].passed && !AS(Camera,do_open()),"open");
        CHECK(!AS(Camera,next()) && got.pattern==(choice==2 ? 2 : 0) && (camera[cam].passed&CAMERA_CHECKS)==CAMERA_CHECKS,"pattern %u passed=%x",got.pattern,camera[cam].passed);
        CHECK(!AS(Camera,do_close()),"close");
        quiet("after the first use");
    }
    fresh(1);
    CHECK(!AS(Camera,do_open()),"open");
    for (unsigned n=0;n<10000 && !(passed()&1u<<CamOpLook);n++) usleep(100);
    CHECK(!AS(Camera,do_close()) && !(camera[cam].passed&1u<<CamOpFrame),"close during the checks: passed=%x",camera[cam].passed);
    quiet("closed during the checks");
    puts("ok first use: missing checks run once, in order; closed in between, the rest does not run");

    // A failure closes the door until root opens it again. A stop because of the desktop does not.
    static const struct {enum fault f; unsigned at; bool broken;} failures[]={{CciDead,0,true},{PllNoLock,0,true},{SensorSilent,0,true},{EngineIdle,0,true},{SmmuTaken,0,true},{Stop,40,false}};
    for (unsigned i=0;i<sizeof failures/sizeof *failures;i++) {
        fresh(1);
        set_fault(failures[i].f,failures[i].at,0);
        CHECK(!AS(Camera,do_open()) && AS(Camera,next())==EIO && AS(Camera,do_read())==EIO,"%s goes unnoticed",fault_name[failures[i].f]);
        CHECK(!AS(Camera,do_close()),"close");
        quiet("after a failure");
        CHECK(AS(Root,look_at(auto_switch))==(failures[i].broken ? -1 : 1),"%s: auto is %d",fault_name[failures[i].f],device.choice[cam]);
        OTHERS(s) CHECK(!device.choice[s],"%s: the switch of camera %u moved",fault_name[failures[i].f],s);
        const unsigned before=m.accesses;
        if (failures[i].broken) CHECK(AS(Camera,do_open())==ENXIO && AS(Root,do_open())==ENXIO && m.accesses==before,"open after %s",fault_name[failures[i].f]);
        fresh(1);
        CHECK(!AS(Camera,do_open()) && !AS(Camera,next()) && !AS(Camera,do_close()),"after %s and a new start",fault_name[failures[i].f]);
    }
    no_threads=true;
    CHECK(AS(Camera,do_open())==ENOMEM && !device.open,"no thread");
    no_threads=false;
    puts("ok failures: a check or a stream that fails is not repeated until root allows it");
}

static void *close_it(void *p) {CHECK(!AS(Camera,camera_close(makedev(40,(int)(intptr_t)p),0,0,NULL)),"close");return NULL;}
// All have been used and may be opened.
static void both(void)
{
    static int (*const node_call[])(dev_t,int,int,struct proc *)={camera_open,camera_close};
    fresh(1);
    OTHERS(s) CHECK(!AS(Root,put(switch_of(s),1)),"auto");
    for (unsigned s=0;s<CamSensors;s++) CHECK(node[s].made==1 && !strcmp(node[s].name,names[s]),"node %u: %s",s,node[s].name);
    CHECK(AS(Camera,node_call[0](makedev(40,3),0,0,NULL))==ENXIO && AS(Root,node_call[0](makedev(40,255),0,0,NULL))==ENXIO && !device.open,"a fourth camera opens");
    struct uio fourth={buffer,MOST,false};
    uint32_t v[2]={1000,64};
    struct uio in={(uint8_t *)v,sizeof v,true};
    CHECK(AS(Camera,camera_read(makedev(40,3),&fourth,0))==ENXIO && AS(Camera,camera_write(makedev(40,3),&in,0))==ENXIO,"a fourth camera reads or writes");
    static const uint8_t then[]={1,2,0,2,1,0};          // each after each other one
    for (unsigned turn=0;turn<sizeof then;turn++) {
        const unsigned me=cam,you=then[turn];
        CHECK(!AS(Camera,do_open()) && !AS(Camera,next()) && got.sensor==me,"open %u",me);
        const uint32_t before=got.sequence;
        // The other one: no, at once, and nothing happens to the first.
        const uint64_t since=cam_hw_ns();
        CHECK(AS(Camera,camera_open(makedev(40,(int)you),0,0,NULL))==EBUSY && AS(Root,camera_open(makedev(40,(int)you),0,0,NULL))==EBUSY && cam_hw_ns()-since<100000000,"both open");
        struct uio u={buffer,MOST,false};
        CHECK(AS(Camera,camera_read(makedev(40,(int)you),&u,0))==ENXIO && u.left==MOST,"the other one's pictures");
        CHECK(!AS(Camera,camera_close(makedev(40,(int)you),0,0,NULL)) && device.open && device.sensor==me,"closing the other one");
        CHECK(!AS(Camera,next()) && got.sensor==me && got.sequence>before,"the first one is disturbed");
        // Which one root has chosen for the controls does not matter to the nodes, and it cannot be changed under a running stream.
        CHECK(AS(Root,put(sysctl_pong_camera_sensor,(int)you))==EBUSY,"chosen while a stream runs");
        // On the way down: still no. Then yes.
        pthread_t t;
        pthread_create(&t,NULL,close_it,(void *)(intptr_t)me);
        unsigned refused=0;
        int rc;
        for (;;) {
            lck_mtx_lock(&device_lock);
            const bool down=!device.open && device.running;
            lck_mtx_unlock(&device_lock);
            if (down || !running()) break;
            usleep(200);
        }
        while (running()) {
            const uint64_t at=cam_hw_ns();
            lck_mtx_lock(&device_lock);
            const bool on=device.running;
            lck_mtx_unlock(&device_lock);
            if (!on) break;
            rc=AS(Camera,camera_open(makedev(40,(int)you),0,0,NULL));
            if (!rc) break;
            CHECK(rc==EBUSY && cam_hw_ns()-at<1000000000,"open while the other one stops: %d",rc);
            refused++;
            usleep(500);
        }
        pthread_join(t,NULL);
        CHECK(refused,"never seen on its way down");
        if (device.open) CHECK(!AS(Camera,camera_close(makedev(40,(int)you),0,0,NULL)),"close");
        quiet("after the other one was refused");
        CHECK(!m.streaming && camera[me].passed&1u<<CamOpFrame,"passed");
        cam=you;
        shape=cam_shape(cam);
        // The model has one phone: what it checks from now on is the other camera.
    }
    puts("ok one at a time: the other one is refused at once, while one runs and while it stops; no foreign pictures; then the other one opens, all 6 ways");

    // What one breaks, the other may still do, unless something was left on.
    for (unsigned lost=0;lost<2;lost++) {
        fresh(1);
        const unsigned next_one=(cam+1)%CamSensors;
        CHECK(!AS(Root,put(switch_of(next_one),1)),"auto");
        set_fault(lost ? TitanStuckOn : SensorSilent,0,0);
        CHECK(!AS(Camera,do_open()) && AS(Camera,next())==EIO && !AS(Camera,do_close()) && device.choice[cam]==-1 && device.choice[next_one]==1,"a failure: %d %d",device.choice[cam],device.choice[next_one]);
        CHECK(cam_locked()==lost,"locked");
        set_fault(None,0,0);
        cam=next_one;
        shape=cam_shape(cam);
        const int rc=AS(Camera,do_open());
        CHECK(!rc,"open: %d",rc);
        CHECK(lost ? AS(Camera,next())==ENXIO : !AS(Camera,next()) && got.sensor==cam,"the other one after a failure");
        CHECK(!AS(Camera,do_close()) && device.choice[cam]==(lost ? -1 : 1),"auto is %d",device.choice[cam]);
    }
    puts("ok failures of one: the other one still works; if something stayed on, none opens until a reboot");
}

int main(int argc,char **argv)
{
    tick=pace;
    cam=argc!=2 ? 0 : !strcmp(argv[1],"main") ? CamMain : !strcmp(argv[1],"front");
    shape=cam_shape(cam);
    printf("-- %s\n",argc==2 ? argv[1] : "?");
    if (argc==2 && !strcmp(argv[1],"pair")) both(); else one();
    return 0;
}
