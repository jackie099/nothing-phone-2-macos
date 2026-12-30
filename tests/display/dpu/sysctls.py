# Exercise actual root handlers, panel field access, request and DBV paths with
# stubbed XNU credentials, DSI and backlight. Reuse the DPU mock in test.cpp.
from pathlib import Path as P
import os
b=P(os.environ['PKG'])
p=(b/'Panel/Panel.h').read_text()
def piece(a,z):
    return p[p.index(a):p.index(z,p.index(a))]
out='''
#define main regression
#include "test.cpp"
#undef main
extern "C" {
struct Req {int v;bool newptr=true;};
static bool root=true;
#define SYSCTL_HANDLER_ARGS (int oidp,int arg1,int arg2,Req *req)
static int kauth_cred_get(){return 0;}
static bool kauth_cred_issuser(int){return root;}
static int sysctl_handle_int(int,int *v,int,Req *q){*v=q->v;return 0;}
'''
for name in ['PongDpuControl','PanelControl']:
    c=(b/'Gpu'/(name+'.c')).read_text()
    out+='#define SYSCTL_PROC(...)\n'+c[c.index('extern'):c.index('static int sysctl_pong_dpu_stats' if name=='PongDpuControl' else '#define PANEL_CTL')]
out+='''
static unsigned sent, published;
static int native_legacy_stage=10,pong_display_copies=6;
static void pong_light_publish(unsigned n){
    assert(linkLock->try_lock());linkLock->unlock();published=n;
}
}
namespace Sim { namespace Panel {
struct PanelDsi { bool brightness(unsigned n){sent=n;return true;} };
static int launch(bool){return 0;}
enum{PongQuietPanel};static void pong_quiet_ring(unsigned){}
static uint64_t clockMs=1000;static uint64_t nowMs(){return clockMs;}static bool blank(){return false;}
''' + piece('enum Index','static bool started') + piece('static PanelDsi','static bool powered') + '}\n' +piece('extern "C" int pong_panel_get','extern "C" bool pong_panel_skip')
out+='''
}
using namespace Sim;
static int setPanel(int i,int n){Req q{n};return sysctl_pong_panel(0,0,i,&q);}
static int setDpu(int n){Req q{n};return sysctl_pong_dpu(0,0,0,&q);}
static int setAuto(int n){Req q{n};return sysctl_pong_dpu_auto(0,0,0,&q);}
int main(){
 handoff();root=false;
 assert(setPanel(0,1)==EPERM && setDpu(1)==EPERM && setAuto(1)==EPERM);
 root=true;assert(!setAuto(0));
 device.tick(&boot,true);
 assert(!setPanel(0,1));Panel::put(Panel::State,1);
 assert(!setPanel(0,2));Panel::put(Panel::State,2);
 assert(!setPanel(1,1024) && Panel::apply() && sent==1024);
 assert(!setPanel(2,1));Panel::put(Panel::Published,1);
 // Order A: zero-copy first, then display sleep, key and the ten-second test.
 for(int n=1;n<=4;n++){
    assert(setDpu(n>1?n:2)==(n>1?0:EBUSY) && (n>1 || !setDpu(1)));device.tick(&boot,true);
    if(n==1){setTime(SampleUs);device.tick(&boot,true);}
    assert(stats.ready.get()==unsigned(n));
    assert(!setPanel(0,2) && !setPanel(2,1) && !setPanel(1,1100+n));
    assert(!setPanel(0,3) && !setPanel(0,4) && !setPanel(3,1) && !setPanel(3,0) && !setPanel(0,2));
    assert(Panel::apply() && sent==1100u+n && published==sent);
 }
 assert(show(0));
 assert(pong_panel_ui_target(625) && pong_panel_ui_target(1114));
 assert(Panel::apply() && sent==1114 && published==sent && stats.dcs.get()==6);
 // The light for the fingerprint sensor: macOS's wish and slider stay as they are, and it ends by itself.
 assert(setPanel(28,3001)==EINVAL && !setPanel(28,500) && Panel::apply() && sent==0xff0 && published==1114);
 Panel::clockMs+=499;assert(pong_panel_get(28)==1);Panel::clockMs++;assert(!pong_panel_get(28) && Panel::apply() && sent==1114);
 assert(!setPanel(28,500) && !setPanel(28,0) && Panel::wanted()==1114);
 assert(show(1) && !setDpu(0));device.tick(&boot,true);back();
 // Order B: display sleep and key mode first, then zero-copy.
 assert(!setPanel(0,3) && !setPanel(3,1));Panel::put(Panel::KeyState,1);assert(!setPanel(3,2));
 for(int n=1;n<=4;n++){assert(!setDpu(n));device.tick(&boot,true);
    if(n==1){setTime(us+SampleUs);device.tick(&boot,true);}
    assert(stats.ready.get()==unsigned(n));}
 assert(show(0) && !setDpu(0));device.tick(&boot,true);back();
 // Asleep: a level is only noted. A stopped worker takes none.
 Panel::put(Panel::State,3);assert(pong_dpu_hold(true));
 {auto n=writes.size();assert(!setDpu(4) && !setAuto(1));for(int i=0;i<500;i++){setTime(us+16667);device.tick(&boot,true);}
  assert(writes.size()==n && !pong_dpu_busy() && stats.goal.get()==4);}
 assert(!setDpu(0) && !setAuto(0));device.tick(&boot,true);
 Panel::put(Panel::State,-1);assert(setDpu(1)==EIO && setAuto(1)==EIO && !setDpu(0) && !setAuto(0));
 puts("PASS root and USB gates, panel mode 3/4 and key mode with every level in both orders, no EBUSY, dark request noted, stopped worker EIO");
 return 0;
}
'''
P('sysctls.cpp').write_text(out)
