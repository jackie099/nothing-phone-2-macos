// SPDX-License-Identifier: BSD-2-Clause-Patent
// The lights on the back (Lights/PongAw20036Device.cpp) over a simulated serial engine and AW20036. The chip forgets everything without its enable pin,
// ignores the brightness pages while it sleeps, and may stop answering or lose its state at any transfer.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <vector>
static unsigned checks,failures;
#define CHECK(ok,...) do {checks++;if (!(ok)) {failures++;printf("FAILED line %d: ",__LINE__);printf(__VA_ARGS__);printf("\n");}} while (0)

static struct Chip {
    bool on=false,asleep=true; uint8_t page=0,pointer=0,control[256]={},light[72]={};
    void forget() {memset(control,0,sizeof control);memset(light,0,sizeof light);control[0]=0x18;control[3]=0x10;asleep=true;page=0xc0;}
    void write(uint8_t r,uint8_t v)
    {
        if (r==0xf0) {page=v;return;}
        if (page==0xc4) {CHECK(r<72,"brightness %02x",r);if (!asleep && r<72) light[r]=v;return;}
        CHECK(page==0xc0,"page %02x",page);
        if (r==2) {forget();return;}
        if (r==1) asleep=v>>7;
        control[r]=v;
        if (r==3) CHECK(v==0x58,"current step %02x, the maker's is 58",v);
    }
    uint8_t read(uint8_t r) {return r==1 ? uint8_t(asleep<<7) : page==0xc0 ? control[r] : r<72 ? light[r] : 0;}
} chip;
static std::map<uint64_t,uint32_t> plain;               // clocks and pins: what was written
static std::set<unsigned> pins_written;
static struct {uint32_t reg[0x1000]; std::vector<uint8_t> out; uint32_t irq; bool writing,stretch; unsigned count;} engine;
static long fail_at,transfers; static bool dead; static int locks;

static bool answers(void) {transfers++;return chip.on && !dead && (!fail_at || transfers!=fail_at) && (engine.reg[0x600/4]>>9&127)==0x3a;}
static void done(bool ok) {engine.irq|=ok ? 1 : 1|1<<10;}
static uint32_t engine_read(unsigned off)
{
    if (off==0x610) return engine.irq|(engine.writing && engine.reg[0x80c/4] ? 1u<<30 : 0);
    return off==0x40 ? 0 : off==0x68 ? 3<<8 : off==0x64 ? 0 : engine.reg[off/4];
}
static void engine_write(unsigned off,uint32_t v)
{
    engine.reg[off/4]=v;
    if (off==0x618) engine.irq&=~v;
    if (off==0x604) {engine.irq|=v&4 ? 1<<4 : 1<<5;engine.writing=false;}
    if (off==0x600 && v>>27==1) {engine.writing=true;engine.stretch=v&4;engine.out.clear();}
    if (off==0x600 && v>>27==2) {
        const bool ok=answers();
        if (ok) {engine.reg[0x780/4]=chip.read(chip.pointer);engine.reg[0x804/4]=1;}
        done(ok);
    }
    if (off==0x700 && engine.writing) {
        for (int i=0;i<4 && engine.out.size()<engine.reg[0x26c/4];i++) engine.out.push_back(uint8_t(v>>8*i));
        if (engine.out.size()<engine.reg[0x26c/4]) return;
        engine.writing=false;
        const bool ok=answers();
        if (ok && engine.stretch) chip.pointer=engine.out[0];
        else if (ok) {CHECK(engine.out.size()==2,"%zu bytes",engine.out.size());chip.write(engine.out[0],engine.out[1]);}
        done(ok);
    }
}
static uint32_t sim_read(volatile uint8_t *at)
{
    const uint64_t pa=uint64_t(at);
    CHECK(locks==1,"a register without the bus lock");
    if (pa>=0x994000 && pa<0x998000) return engine_read(unsigned(pa-0x994000));
    if (pa==0x100000+0x27618+0x1c+8) return 0;                                      // the third level is 19.2 MHz
    if (pa>=0x100000+0x27618+0x1c && pa<0x100000+0x27618+0x3c) return 1<<8;
    return plain[pa];
}
static void sim_write(volatile uint8_t *at,uint32_t v)
{
    const uint64_t pa=uint64_t(at);
    CHECK(locks==1,"a register without the bus lock");
    if (pa>=0x994000 && pa<0x998000) {engine_write(unsigned(pa-0x994000),v);return;}
    plain[pa]=v;
    if (pa<0xf100000) {CHECK(pa==0x162008 && (v&0x80c0)==0x80c0,"clock register %llx",pa);return;}
    pins_written.insert(unsigned(pa-0xf100000)>>12);
    if (pa==0xf100000+44*0x1000+4) {if (!(v&2)) chip.forget();chip.on=v&2;}
}
class IOMemoryMap {public: uint64_t at; void release() {delete this;} uint64_t getVirtualAddress() {return at;}};
class IODeviceMemory {
public:
    uint64_t pa,size;
    static IODeviceMemory *withRange(uint64_t pa,uint64_t size)
    {
        CHECK(pa+size<=0xf11c000 || pa>=0xf120000,"a window over GPIO 28 to 31: %llx + %llx",pa,size);
        return new IODeviceMemory{pa,size};
    }
    IOMemoryMap *map(int) {return new IOMemoryMap{pa};}
    void release() {delete this;}
};
enum {kIOMapAnywhere=1,kIOMapInhibitCache=2};
static void IOSleep(unsigned) {}
static void IODelay(unsigned) {}
#define IOLog(...) (void)0
// ---- PongLights.c: kern.pong_glyph over the driver ----
#include <cerrno>
struct sysctl_req {const int *newptr; int old; char *text;};
struct Lock {bool held;};
static Lock *bus;                                       // `locks` counts the bus lock only
static void lck_mtx_lock(Lock *l) {CHECK(!l->held,"a lock taken twice");l->held=true;if (l==bus) locks++;}
static void lck_mtx_unlock(Lock *l) {CHECK(l->held,"unlock");l->held=false;if (l==bus) locks--;}
static bool root=true;
#define LCK_GRP_DECLARE(name,text) int name=0
#define LCK_MTX_DECLARE(name,group) Lock name={bool(*(group))}
#define SYSCTL_HANDLER_ARGS (void *oidp,void *arg1,int arg2,sysctl_req *req)
#define SYSCTL_PROC(...) static_assert(true)
#define SYSCTL_OUT(req,from,n) (strlcpy((req)->text,from,n),0)
#define kauth_cred_get() 0
#define kauth_cred_issuser(who) root
#define scnprintf snprintf
static int sysctl_handle_int(void *,int *value,int,sysctl_req *req) {req->old=*value;if (req->newptr) *value=*req->newptr;return 0;}
extern "C" bool pong_qup5_lock(void);
extern "C" void pong_qup5_unlock(void);
#include "device.inc"
#include "control.inc"
static int put(int level) {sysctl_req r={&level,0,nullptr};return lights_level(nullptr,nullptr,0,&r);}
static int get(void) {sysctl_req r={nullptr,0,nullptr};CHECK(!lights_level(nullptr,nullptr,0,&r),"reading");return r.old;}
static const char *status(void) {static char text[256];sysctl_req r={nullptr,0,text};CHECK(!lights_status(nullptr,nullptr,0,&r),"status");return text;}

static void lit(int fade,const char *what)
{
    static const uint8_t maker[36]={38,0,4,4,4,4,4,4,4,4,3,4,53,63,4,4,4,4,4,4,4,2,4,4,33,0,4,5,30,27,63,30,21,2,4,4};
    CHECK(chip.asleep==!fade,"%s: asleep %d",what,chip.asleep);
    if (!fade) return;
    CHECK(chip.control[3]==0x58 && chip.control[0x80]==2 && chip.control[0x85]==0x58,"%s: control %02x %02x %02x",what,chip.control[3],chip.control[0x80],chip.control[0x85]);
    for (int i=0;i<36;i++) CHECK(chip.light[2*i]==maker[i] && chip.light[2*i+1]==(maker[i] ? fade : 0),"%s: light %d is %d x %d",what,i,chip.light[2*i],chip.light[2*i+1]);
}
static void the_switch(void)
{
    chip={};transfers=0;
    CHECK(!put(0) && !transfers && !lights.starts && !get(),"0 at the start must not touch the chip");
    CHECK(put(-1)==EINVAL && put(129)==EINVAL && !transfers,"limits");
    root=false;CHECK(!put(5) && get()==5 && !put(0),"the desktop's user");root=true;chip={};transfers=0;lights={};
    CHECK(!put(128) && get()==128,"on");lit(128,"switch on");
    CHECK(strstr(status(),"ready, brightness 128, 1 starts") && strstr(status(),"chip 0x18"),"%s",status());
    CHECK(!put(0) && !get(),"off");lit(0,"switch off");
    // One bus error anywhere in a change: the second try inside the same write puts it right.
    for (int to : {0,77}) for (long at=1;at<400;at++) {
        CHECK(!put(50),"50");
        transfers=0;fail_at=at;
        const int error=put(to);
        const bool reached=transfers>=at;
        fail_at=0;
        CHECK(!error && get()==to,"%d with a fault at %ld: error %d, reads %d",to,at,error,get());lit(to,"switch after a fault");
        if (!reached) break;
    }
    // The chip stays silent: an error every time, never a success with the lights on; and right again as soon as it answers.
    CHECK(!put(50),"50");
    dead=true;CHECK(put(0) && put(0) && put(30),"a silent chip, but no error");dead=false;
    CHECK(!put(0),"off after the silence");lit(0,"after the silence");
    CHECK(!locks,"still locked");
}
int main(void)
{
    bus=&bus_lock;
    the_switch();
    const LedBacklightBoardOps *ops=pong_aw20036_board_ops();
    LedBacklightStatus s;
    CHECK(ops->info->default_max_level==128 && ops->info->active_leds==34,"info");
    chip.forget();
    CHECK(ops->init(1,&s) && s.chip_id==0x18,"start");
    for (int level : {1,128,40,0,0,7,0}) {CHECK(ops->set_level(uint8_t(level),&s) && !s.error_code,"level %d",level);lit(level,"in turn");}
    chip.forget();CHECK(ops->set_level(9,&s),"after a lost state");lit(9,"after a lost state");
    CHECK(pins_written==(std::set<unsigned>{44,206,207}),"other pins were written");
    // One transfer fails, each in turn, at a start and at a change; the next start puts everything right.
    long all=0;
    for (long at=1;;at++) {
        transfers=0;fail_at=at;
        bool ok=ops->init(2,&s) && ops->set_level(50,&s) && ops->set_level(60,&s) && ops->set_level(0,&s);
        const bool reached=transfers>=at;
        fail_at=0;
        if (!reached) {CHECK(ok,"failed without a fault");all=at;break;}
        if (ok) lit(0,"after a fault that only cost a look at the chip");
        CHECK(ops->init(3,&s) && ops->set_level(33,&s),"no recovery after transfer %ld",at);
        lit(33,"after a fault");
    }
    dead=true;CHECK(!ops->init(4,&s) && !ops->set_level(3,&s),"a chip that is not there");dead=false;
    CHECK(!locks,"still locked");
    printf("lights: %u checks, %u failures, %ld transfers\n",checks,failures,all);
    return failures!=0;
}
