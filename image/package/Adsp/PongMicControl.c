// SPDX-License-Identifier: BSD-2-Clause-Patent
// Root only, and nothing happens until asked for. Every step begins with everything off and leaves everything off.
//   kern.pong_mic         1 look: our own votes for two rails, the reset pin (reads)   2 rails and the codec's reset
//                         3 LPASS clocks, SoundWire bus, the codec's identity   4 codec, ADC, bus ports, TX macro
//                         5 capture graph on the DSP, opened and closed, not started   6 record for pong_mic_ms, show levels only
//                         7 stay ready for Core Audio, which switches it on and off   0 off
//                         A step whose predecessor has not passed is refused with ENXIO, a busy microphone with EBUSY.
//   kern.pong_mic_status  one line: last step, where and why it stopped, what could not be taken back, levels of step 6
//   kern.pong_mic_detail  rails, pins, bus, link to the DSP
//   kern.pong_mic_input   1 bottom (default)   2 top   3 third
//   kern.pong_mic_ms      how long step 6 listens, 100 to 10000
//   kern.pong_mic_gain    0 to 20, 1.5 dB each, in the codec        kern.pong_mic_boost   -40 to 40 dB, in the TX macro
// These settings count from the next start.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/codesign.h>
#include <kern/kalloc.h>
#include <kern/locks.h>
#include <kern/thread.h>
#include <mach/thread_act.h>
#include "PongMic.h"

static LCK_GRP_DECLARE(mic_group,"pong.mic");
static LCK_MTX_DECLARE(mic_door,&mic_group);            // one writer of kern.pong_mic at a time
static LCK_MTX_DECLARE(mic_bell,&mic_group);
static struct mic_state mic={MIC_DEFAULTS};
static struct mic_server server={.awake=1};
static PongMicPCM *mic_ring;
static unsigned engaged;                                // the state above belongs to: 0 nobody, 1 a step, 2 the server's thread
static bool rung,running;

static bool root(void) {return kauth_cred_issuser(kauth_cred_get());}
static bool engage(unsigned who)
{
    unsigned nobody=0;
    if (!__atomic_compare_exchange_n(&engaged,&nobody,who,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)) return false;
    mic.link=pong_mic_link();
    return true;
}
static void release(void) {MIC_SET(engaged,0);}

// No exception for root here: only the two processes of Core Audio, which ask the user before they hand sound to a program.
bool pong_mic_authorized(void)
{
    const proc_t p=current_proc();
    const char *id=csproc_get_platform_binary(p) ? csproc_get_identity(p) : NULL;
    return id && (!strcmp(id,"com.apple.audio.coreaudiod") || !strcmp(id,"com.apple.audio.Core-Audio-Driver-Service.helper") ||
                  !strcmp(id,"com.apple.audio.Core-Audio-Driver-Service"));
}

// ---- The server's thread. It sleeps without a timer while nobody records. ----
void pong_mic_kick(void)
{
    lck_mtx_lock(&mic_bell);
    rung=true;
    wakeup(&rung);
    lck_mtx_unlock(&mic_bell);
}
static void serve(void *unused,wait_result_t result)
{
#pragma unused(unused,result)
    for (;;) {
        unsigned wait=20;
        if (server.raised || engage(2)) {
            wait=mic_serve(&mic,&server);
            if (!server.raised) release();
            MIC_SET(pong_mic_quiet,server.served!=0 && !server.trouble);
        }
        lck_mtx_lock(&mic_bell);
        if (!rung) {
            struct timespec t={.tv_sec=wait/1000,.tv_nsec=wait%1000*1000000L};
            msleep(&rung,&mic_bell,PZERO,"pongmic",wait ? &t : NULL);
        }
        rung=false;
        lck_mtx_unlock(&mic_bell);
    }
}
static bool settle(unsigned ms)                         // until the microphone is down
{
    for (unsigned t=0;t<ms;t+=5) {
        if (MIC_GET(engaged)!=2) return true;
        mic_hw_ms(5);
    }
    return false;
}
void pong_mic_start(uint64_t origin,unsigned *seed)
{
    struct mic_sound *s=&pong_mic_link()->sound;
    mic_sound_start(s,origin);
    *seed=s->seed;
    MIC_SET(server.playing,1);
    __atomic_fetch_add(&server.starts,1,__ATOMIC_ACQ_REL);
    pong_mic_kick();
}
void pong_mic_stop(void)
{
    mic_sound_stop(&pong_mic_link()->sound);
    MIC_SET(server.playing,0);
    pong_mic_kick();
}
void pong_mic_awake(bool on)
{
    MIC_SET(server.awake,on);
    pong_mic_kick();
    if (!on) settle(2000);
}

static int step(unsigned level)
{
    if (level<=MicListen) {
        if (MIC_GET(server.enabled) || !engage(1)) return EBUSY;
        MIC_SET(pong_mic_quiet,0);
        const int error=mic_run(&mic,level);
        release();
        return error;
    }
    if (mic.passed<MicListen) return ENXIO;
    if (MIC_GET(server.enabled)) return 0;
    if (!MIC_GET(pong_mic_link()->online)) return ENXIO;
    if (!running) {
        thread_t t=NULL;
        if (kernel_thread_start(serve,NULL,&t)!=KERN_SUCCESS) return ENOMEM;
        thread_deallocate(t);
        running=true;
    }
    if (!pong_mic_publish(&mic_ring)) return ENOMEM;
    pong_mic_link()->sound.ring=mic_ring;
    MIC_SET(server.enabled,1);
    MIC_SET(mic_ring->online,1);
    pong_mic_kick();
    return 0;
}
static int off(void)
{
    if (!MIC_GET(server.enabled)) return 0;
    MIC_SET(mic_ring->online,0);
    MIC_SET(server.enabled,0);
    pong_mic_kick();
    return settle(5000) ? 0 : EBUSY;
}
static int mic_control SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    if (!root()) return EPERM;
    int value=MIC_GET(server.enabled) ? MicServe : MicOff;
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (value<MicOff || value>MicServe) return EINVAL;
    if (!lck_mtx_try_lock(&mic_door)) return EBUSY;
    error=value ? step((unsigned)value) : off();
    lck_mtx_unlock(&mic_door);
    return error;
}
static int mic_option SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1)
    if (!root()) return EPERM;
    int value=mic_get(&mic,(unsigned)arg2);
    int error=sysctl_handle_int(oidp,&value,0,req);
    if (error || !req->newptr) return error;
    if (!engage(1)) return EBUSY;
    const bool good=mic_set(&mic,(unsigned)arg2,value);
    release();
    return good ? 0 : EINVAL;
}
// Readable at any time, also before the first step and during one: numbers may be a moment old, strings are constants.
static int mic_text SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1)
    enum {Size=4096};
    if (!root()) return EPERM;
    char *text=kalloc_data(Size,Z_WAITOK|Z_ZERO);
    if (!text) return ENOMEM;
    if (!mic.link) mic.link=pong_mic_link();
    if (arg2) mic_detail(&mic,text,Size);
    else {
        mic_summary(&mic,text,Size);
        const size_t at=strlen(text);
        const char *trouble=server.trouble;
        snprintf(text+at,Size-at," | %s%s ready=%u playing=%u served=%u%s%s",MIC_GET(engaged) ? "busy" : "idle",server.raised ? " streaming" : "",
            MIC_GET(server.enabled),MIC_GET(server.playing),server.served,trouble ? " trouble: " : "",trouble ? trouble : "");
    }
    const int error=SYSCTL_OUT(req,text,strlen(text)+1);
    kfree_data(text,Size);
    return error;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_mic,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,NULL,0,mic_control,"I",
    "Pong microphones: 1 look 2 power 3 bus 4 codec 5 graph 6 levels 7 ready for Core Audio 0 off");
SYSCTL_PROC(_kern,OID_AUTO,pong_mic_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,mic_text,"A","Pong microphones: result");
SYSCTL_PROC(_kern,OID_AUTO,pong_mic_detail,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,1,mic_text,"A","Pong microphones: registers");
#define OPTION(name,option,text) SYSCTL_PROC(_kern,OID_AUTO,pong_mic_##name,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED, \
    NULL,option,mic_option,"I","Pong microphones: " text)
OPTION(input,MicInput,"1 bottom 2 top 3 third");
OPTION(gain,MicGain,"codec gain, 0 to 20, 1.5 dB each");
OPTION(boost,MicBoost,"TX macro gain in dB, -40 to 40");
OPTION(ms,MicTime,"how long step 6 listens, 100 to 10000");
