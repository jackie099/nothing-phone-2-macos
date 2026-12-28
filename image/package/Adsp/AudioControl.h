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
    if(v&&(current()!=Live||!pong_usb_active()||pong_gpu_state()!=5||pong_touch_state()!=208))return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
    if(!take())return EBUSY;
    rc=pong_audio_command((unsigned)v);
    drop();
    return rc;
}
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
