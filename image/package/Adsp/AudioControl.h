// SPDX-License-Identifier: BSD-2-Clause-Patent
extern unsigned pong_audio_value(void);
extern int pong_audio_command(unsigned);
extern void pong_audio_detail(char *,unsigned);
static int speaker_test SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    if(!root())return EPERM;
    int v=(int)pong_audio_value();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if(rc||!req->newptr)return rc;
    if((unsigned)v>2)return EINVAL;
    if(v&&(current()!=Live||pong_gpu_state()!=5||pong_touch_state()!=208))return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
    if(!take())return EBUSY;
    rc=pong_audio_command((unsigned)v);
    drop();
    return rc;
}
// The turn of the desktop in degrees, from pong-rotate: at 270 the ear is on the left, at 90 on the right. Upright both play both sides.
extern unsigned pong_speaker_turn(void);
extern void pong_speaker_set_turn(unsigned);
static int speaker_side SYSCTL_HANDLER_ARGS {
#pragma unused(arg1,arg2)
    int v=(int)pong_speaker_turn();
    int rc=sysctl_handle_int(oidp,&v,0,req);
    if(rc||!req->newptr)return rc;
    if(v!=0&&v!=90&&v!=180&&v!=270)return EINVAL;
    pong_speaker_set_turn((unsigned)v);
    return 0;
}
SYSCTL_PROC(_kern,OID_AUTO,pong_speaker_turn,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,
    NULL,0,speaker_side,"I","Turn of the desktop, for left and right");
static int speaker_report SYSCTL_HANDLER_ARGS {
#pragma unused(oidp,arg1,arg2)
    if(!root())return EPERM;
    char buf[768];
    pong_audio_detail(buf,sizeof buf);
    return SYSCTL_OUT(req,buf,strlen(buf)+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_audio,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_LOCKED,
    NULL,0,speaker_test,"I","Pong 1 diagnostic 2 silent 0 latch stop");
SYSCTL_PROC(_kern,OID_AUTO,pong_audio_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,
    NULL,0,speaker_report,"A","Pong speaker telemetry");
