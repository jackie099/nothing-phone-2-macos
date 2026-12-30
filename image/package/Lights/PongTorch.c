// SPDX-License-Identifier: BSD-2-Clause-Patent
// The torch: the white LEDs beside the main camera. The PM8350C feeds them from the current sources 0 and 3 of its flash block (chip 2,
// block 0xee on the power chips' bus; the maker's led_switch_0). The maker allows 500 mA for each source; here it is 250, as this phone's
// Linux has always had it. Untouched until somebody writes kern.pong_torch, a brightness in percent.
// While it is lit, a look every four seconds: too hot, a short circuit or a low supply switch it off.
// The bus arbiter as in Usb/PongUsb.cpp, PongSpmi: everybody may read through the observer, only the owner of a block may write to it.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <sys/errno.h>
#include <kern/locks.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <mach/vm_types.h>
extern vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
extern void IODelay(unsigned microseconds);
extern int pong_gpu_ld32(uintptr_t,uint32_t *);         /* nonzero: the bus refused it, and the kernel goes on */
extern int pong_gpu_st32(uintptr_t,uint32_t);

enum {Core=0x0c400000,Owners=0x0c42c000,OwnersAt=0x1000,Observers=0x0c440000,Channels=0x0c500000,PageBytes=0x4000,Blocks=0x400};
enum {Block=0x2ee,Kind=0x18,FourSources=0x07};
enum {Type=0x04,Subtype=0x05,Shorts=0x06,Faults=0x07,Timer=0x3e,Target=0x42,Module=0x46,Step=0x49,Strobe=0x4a,Enable=0x4e,Clamp=0xed};
enum {Sources=1<<0|1<<3,ShortBits=1<<0|1<<6,FaultBits=1<<0|1<<4|1<<5|1<<6};  /* supply low; hot, twice; its converter hot */
enum {StepMa=5,SourceMa=250,LookSeconds=4};
static LCK_GRP_DECLARE(torch_group,"pong torch");
static LCK_MTX_DECLARE(torch_lock,&torch_group);
static struct {uintptr_t observer,channel; thread_call_t look; bool ready,bad; int percent,error; unsigned at,times,offs; uint8_t shorts,faults;} t;

static uint32_t rd(uintptr_t at) {uint32_t v=~0u; if (t.bad || pong_gpu_ld32(at,&v)) t.bad=true; return v;}
static void wr(uintptr_t at,uint32_t v) {if (!t.bad && pong_gpu_st32(at,v)) t.bad=true;}
static bool finished(uintptr_t window)
{
    for (unsigned n=0;n<2000 && !t.bad;n++) {
        const uint32_t s=rd(window+8);
        if (s&1) return !(s&0xe) && !t.bad;                 /* failed, denied, dropped */
        IODelay(1);
    }
    return false;
}
static bool get(unsigned reg,uint8_t *value)
{
    wr(t.observer,1u<<27|reg<<4);
    if (!finished(t.observer)) return false;
    *value=(uint8_t)rd(t.observer+0x18);
    return !t.bad;
}
static bool put(unsigned reg,uint8_t value)
{
    uint8_t back;
    wr(t.channel+0x10,value); wr(t.channel,reg<<4);
    return finished(t.channel) && get(reg,&back) && back==value;
}
static bool field(unsigned reg,uint8_t mask,uint8_t value)
{
    uint8_t old;
    return get(reg,&old) && ((old&mask)==value || put(reg,(uint8_t)((old&~mask)|value)));
}
static bool open_block(void)
{
    const uintptr_t core=ml_io_map(Core,PageBytes),owners=ml_io_map(Owners,PageBytes);
    uint8_t type=0,subtype=0;
    t.at=1;
    if (!core || !owners || rd(core)>>28!=7) return false;
    t.at=2;
    unsigned block=Blocks;
    for (unsigned i=0,n=rd(core+4)&0x7ff;i<n && i<Blocks && block==Blocks && !t.bad;i++)
        if ((rd(core+0x2000+4*i)>>8&0xfff)==Block && !(rd(owners+OwnersAt+4*i)&7)) block=i;     /* and it is ours to write */
    if (block==Blocks || t.bad) return false;
    t.at=3;
    t.observer=ml_io_map(Observers+0x20*block/PageBytes*PageBytes,PageBytes);
    t.channel=ml_io_map(Channels+0x1000*block/PageBytes*PageBytes,PageBytes);
    if (!t.observer || !t.channel) return false;
    t.observer+=0x20*block%PageBytes; t.channel+=0x1000*block%PageBytes;
    return get(Type,&type) && get(Subtype,&subtype) && type==Kind && subtype==FourSources;
}
static bool dark(void) {return field(Enable,Sources,0) && field(Module,0x80,0);}
static bool shine(int percent)
{
    int level=SourceMa*percent/100/StepMa;                  /* a step of the current is 5 mA, and 0 is one of them */
    if (level<1) level=1;
    for (unsigned n=0;n<4;n++) if (Sources>>n&1 && !field(Target+n,0x7f,(uint8_t)(level-1))) return false;
    if (t.percent) return true;                             /* lit already: only brighter or darker */
    if (!field(Clamp,0x7f,SourceMa/StepMa-1) || !field(Step,Sources,Sources)) return false;
    for (unsigned n=0;n<4;n++) if (Sources>>n&1 && (!put(Timer+n,0) || !field(Strobe+n,0x7f,1))) return false;
    return field(Module,0x80,0x80) && field(Enable,Sources,Sources);
}
static bool healthy(void) {return get(Shorts,&t.shorts) && get(Faults,&t.faults) && !(t.shorts&ShortBits) && !(t.faults&FaultBits);}
static void look_again(void)
{
    uint64_t when;
    clock_interval_to_deadline(LookSeconds,NSEC_PER_SEC,&when);
    thread_call_enter_delayed(t.look,when);
}
static void look(__unused void *a,__unused void *b)
{
    lck_mtx_lock(&torch_lock);
    if (t.percent) {
        if (healthy()) look_again();
        else {t.bad=false; if (!dark()) t.ready=false; t.percent=0; t.offs++;}
    }
    lck_mtx_unlock(&torch_lock);
}
static int torch(int percent)
{
    int error=0;
    lck_mtx_lock(&torch_lock);
    t.bad=false;
    if (percent && !t.look && !(t.look=thread_call_allocate(look,NULL))) error=ENOMEM;
    else if (percent && !t.ready && !(t.ready=open_block())) error=ENXIO;
    else if (t.ready) {
        const bool lit=t.percent!=0;
        bool done=percent ? shine(percent) && healthy() : dark();
        if (percent && !done) {t.bad=false; (void)dark();}
        t.percent=percent && done ? percent : 0;
        if (!done) error=EIO; else t.at=0;
        if (t.percent && !lit) {t.times++; look_again();}
    }
    t.error=error;
    lck_mtx_unlock(&torch_lock);
    return error;
}
void pong_torch_off(void);
void pong_torch_off(void) {if (t.percent) (void)torch(0);}  /* before the phone sleeps: nobody would look any more */

static int torch_level SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1,arg2)
    int percent=t.percent;
    const int error=sysctl_handle_int(oidp,&percent,0,req);
    if (error || !req->newptr) return error;
    return percent<0 || percent>100 ? EINVAL : torch(percent);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_torch,CTLTYPE_INT|CTLFLAG_RW|CTLFLAG_ANYBODY|CTLFLAG_LOCKED,NULL,0,torch_level,"I","The torch: 0 off, 1..100 percent");

static int torch_status SYSCTL_HANDLER_ARGS
{
#pragma unused(oidp,arg1,arg2)
    char text[128];
    lck_mtx_lock(&torch_lock);
    const int n=scnprintf(text,sizeof text,"%s, %d%%, %u times; step %u, last error %d; faults %#x %#x, %u times off by itself",
        t.ready ? "ready" : t.at ? "stopped" : "untouched",t.percent,t.times,t.at,t.error,t.shorts,t.faults,t.offs);
    lck_mtx_unlock(&torch_lock);
    return SYSCTL_OUT(req,text,(size_t)n+1);
}
SYSCTL_PROC(_kern,OID_AUTO,pong_torch_status,CTLTYPE_STRING|CTLFLAG_RD|CTLFLAG_LOCKED,NULL,0,torch_status,"A","The torch's current sources (read only)");
