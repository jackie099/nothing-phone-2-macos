// The sound driver's real DMA and route code (Adsp/Tone.h, AudioDma.h, AudioRoute.h) and the sensor DSP's
// (SlpiRoute.h) and Wi-Fi's (Route.h, Arena.h) on one simulated SMMU: sound must keep playing whatever the others
// do, and the reverse.
#include "kernel_mock.h"
#include "SlpiLink.h"
#include <atomic>
#include <cmath>
extern "C" {unsigned long gPhysBase=0x801004000,gPhysSize=0x280000000;}
boolean_t pmap_valid_page(ppnum_t p) {Mock m; return ram.count(uint64_t(p)<<14)!=0;}
static unsigned pong_gpu_state() {return 5;} static unsigned pong_touch_state() {return 208;}
alignas(16384) static uint8_t smmu_[0x100000];
static uint32_t &reg(unsigned o) {return *(uint32_t *)(smmu_+o);}
static uintptr_t physical_window(uint64_t pa,size_t n) {assert(pa==0x15000000&&n==sizeof smmu_); return (uintptr_t)smmu_;}
static void IOSleep(unsigned n) {usleep(n*20);}
static uintptr_t map(uint64_t pa,size_t n) {return physical_window(pa,n);}
static bool environment() {return true;}

// One lease for all, checked: no register access without it.
static std::atomic<int> route{0}; static thread_local bool mine;
static bool pong_audio_route_lock() {
    for (unsigned i=0;i<500;i++) {int f=0; if (route.compare_exchange_strong(f,1)) {mine=true; return true;} IOSleep(1);}
    return false;
}
static void pong_audio_route_unlock() {assert(mine); mine=false; route=0;}
static thread_local bool polling;                       // fault status reads need no lease
static unsigned offset(uintptr_t a) {unsigned o=unsigned(a-(uintptr_t)smmu_); assert(o<sizeof smmu_); assert(mine||polling); return o;}
static int pong_touch_ld32(uintptr_t a,uint32_t *v) {*v=reg(offset(a)); return 0;}
static int pong_touch_ld64(uintptr_t a,uint64_t *v) {*v=*(uint64_t *)(smmu_+offset(a)); return 0;}
static thread_local unsigned writer;                    // the SID that is writing
static unsigned bankOwner[72],slotOwner[113];
static int pong_touch_st32(uintptr_t a,uint32_t v) {
    unsigned o=offset(a); assert(mine);
    if (o>=0x800&&o<0x800+4*113) {unsigned &w=slotOwner[(o-0x800)/4]; assert(!w||w==writer); w=writer;}
    else if (o>=0xc00&&o<0xc00+4*113) {unsigned &w=slotOwner[(o-0xc00)/4]; assert(!w||w==writer); w=writer;}
    else {
        unsigned b=o>=0x1000&&o<0x1000+4*72?(o-0x1000)/4 : o>=0x1800&&o<0x1800+4*72?(o-0x1800)/4 : o/4096-128;
        assert(b>=8&&b<72&&(!bankOwner[b]||bankOwner[b]==writer)); bankOwner[b]=writer;
        if (o/4096>=128&&(o&4095)==0x58) {reg(o)&=~v; return 0;}
    }
    reg(o)=v; return 0;
}
static int pong_touch_st64(uintptr_t a,uint64_t v) {
    unsigned o=offset(a),b=o/4096-128; assert(mine&&b<72&&bankOwner[b]==writer); *(uint64_t *)(smmu_+o)=v; return 0;
}
namespace Audio {
static bool aborting() {return false;}
#include "Tone.h"
#include "PongMicLink.h"
#include "AudioDma.h"
static bool start() {writer=Dma::Sid; bool ok=Dma::setup(false); writer=0; return ok;}
static bool stop() {writer=Dma::Sid; bool ok=Dma::detach(); writer=0; return ok;}
static bool healthy() {polling=true; bool ok=Dma::healthy(); polling=false; return ok;}
}
#ifdef FORGET                                           // the control: this test must notice a missing reservation
extern "C" unsigned pong_audio_route_slot(void) {return 0;}
#else
#include "export.inc"                                   // the line itself, out of Adsp/AudioExports.h
#endif
static bool desktopReady() {return true;}
namespace Arena {
#include "SlpiRoute.h"
static bool start() {writer=Sid; bool ok=setup(); writer=0; return ok;}
}
// Wi-Fi's route code with stand-ins for its memory. wifiRoute() is cut out of Worker.h.
constexpr unsigned VM_WIMG_WCOMB=6,VM_WIMG_MASK=0xff;
static void pmap_set_cache_attributes(ppnum_t,unsigned) {}
static unsigned pmap_cache_attributes(ppnum_t) {return VM_WIMG_WCOMB;}
namespace Wifi {
constexpr uint64_t Iova=0xa0000000;
constexpr size_t ArenaBytes=64*1024*1024,TableBytes=144*1024;
struct Window {
    volatile uint8_t *v=nullptr; size_t n=0;
    bool open(uint64_t pa,size_t bytes) {n=bytes; v=(volatile uint8_t *)physical_window(pa,bytes); return v;}
} smmu;
struct Memory {                                         // pages far from the DSPs' ones, made once
    uint8_t *va; uint64_t pa; size_t n;
    Memory(size_t n,uint64_t pa):va((uint8_t *)aligned_alloc(16384,n)),pa(pa),n(n) {Mock m; for (size_t i=0;i<n;i+=16384) ram[pa+i]=va+i;}
    uint64_t getPhysicalSegment(size_t at,IOByteCount *left,unsigned) {*left=n-at; return pa+at;}
    void *getBytesNoCopy() {return va;}
};
Memory *arena,*tables,*msiPage;
uint8_t *arenaVa; uint64_t tablePa,msiPa,cbOffset; bool dmaOwned,quietBoot=true;
bool fail(const char *s) {IOLog("PongWifi: failed %s\n",s); return false;}
void clean(void *p,size_t n) {(void)p; (void)n; __asm__ volatile("dsb sy":::"memory");}
Memory *buffer(size_t n,uint64_t *pa) {
    static Memory table(TableBytes,0x940000000ull),msi(16384,0x941000000ull);
    Memory &m=n==TableBytes?table:msi; assert(n==m.n); *pa=m.pa; memset(m.va,0,n); return &m;
}
bool allocateArena() {static Memory a(ArenaBytes,0x950000000ull); arena=&a; arenaVa=a.va; return true;}
#include WIFI_ROUTE
#include WIFI_ARENA
#include "wifiRoute.inc"
static bool start() {writer=Sid; bool ok=wifiRoute(true); writer=0; return ok;}
static bool leave() {writer=Sid; bool ok=wifiRoute(false); writer=0; return ok;}
}
// What stands in the table before either of them, from the phone: USB, debug, two streams of the DSPs, touch, Wi-Fi.
static void entry(unsigned slot,unsigned match,unsigned bank) {reg(0x800+4*slot)=match; reg(0xc00+4*slot)=bank;}
static void reset(unsigned top) {
    memset(smmu_,0,sizeof smmu_); memset(bankOwner,0,sizeof bankOwner); memset(slotOwner,0,sizeof slotOwner);
    reg(0)=0x200406; reg(0x20)=0x4c017e71; reg(0x24)=0x6000004b; reg(0x28)=0x5111;
    for (unsigned i=0;i<113;i++) reg(0xc00+4*i)=0x20000;
    entry(0,0x80000000,73); entry(112,0x800000e0,74); entry(111,0x800005b6,6); entry(110,0x800005a3,7);
    entry(1,0x84022800,1); entry(109,0x80001c01,8); reg(0x1000+4*8)=0x1f300; reg(0x1800+4*8)=1;       // display, Wi-Fi
    for (unsigned i=2;i<top;i++) entry(i,0x80004000|i,5);                                             // everything below is taken
    Audio::Dma::slot=Audio::Dma::bank=0; Audio::Dma::parked=Audio::Dma::liveRoute=false;
    Arena::slot=Arena::bank=0; Arena::liveRoute=false; logbuf.clear();
    Wifi::slot=Wifi::bank=0; Wifi::liveRoute=false;
}
static void before_wifi(unsigned top) {                 // the same boot, seconds earlier
    reset(top); entry(109,0,0x20000); reg(0x1000+4*8)=reg(0x1800+4*8)=0;
}
static bool routed(unsigned slot,unsigned sid,unsigned bank) {
    return reg(0x800+4*slot)==(0x80000000|sid)&&reg(0xc00+4*slot)==bank&&(reg((128+bank)*4096)&1);
}
static bool both() {return routed(Audio::Dma::slot,0x1801,Audio::Dma::bank)&&routed(Arena::slot,0x541,Arena::bank);}
static bool wifi() {
    if (!routed(Wifi::slot,0x1c01,Wifi::bank)||!pong_audio_route_lock()) return false;
    bool ok=Wifi::survey(false,true)&&Wifi::image(true); pong_audio_route_unlock(); return ok;
}
static int failures;
static void expect_(bool ok,const char *what) {printf("%s %s\n",ok?"  ok  ":"  FAIL",what); if (!ok) {failures++; fputs(logbuf.c_str(),stdout);}}
static bool cycles(unsigned n) {for (unsigned i=0;i<n;i++) if (!Audio::start()||!Audio::healthy()||!Audio::stop()) return false; return true;}

int main() {
    reset(0);
    expect_(Arena::start()&&cycles(5),"sensors first, then sound five times");
    reset(0);
    expect_(cycles(1),"sound once");
    expect_(Arena::start(),"then the sensors");
    expect_(cycles(5)&&Arena::slot!=Audio::Dma::slot&&Arena::bank!=Audio::Dma::bank,"and sound again five times");
    reset(0);
    expect_(Audio::start()&&Arena::start()&&both()&&Audio::healthy(),"sensors start while sound plays");
    expect_(Audio::stop()&&cycles(3),"that sound ends, more follows");
    reset(0);
    expect_(cycles(1),"sound once below Wi-Fi");
    entry(109,0,0x20000);                                                                            // Wi-Fi leaves
    expect_(Arena::start()&&cycles(3),"Wi-Fi leaves a better slot, sensors, sound");
    reset(107);
    expect_(cycles(1)&&Arena::start()&&cycles(3),"only two free slots");
    reset(108);
    expect_(cycles(1)&&!Arena::start()&&cycles(3),"one free slot: the sensors do without, sound keeps it");
    reset(0);
    expect_(Arena::start()&&cycles(1),"both ready");
    reg((128+Arena::bank)*4096+0x58)=0x402;                                                          // the DSP crashed on a bad address
    polling=true; bool seen=Arena::faults()!=0; polling=false;
    expect_(seen&&cycles(5)&&Audio::start()&&Audio::healthy()&&Audio::stop(),"sound survives a fault of the sensor DSP");
    for (unsigned round=0;round<40&&!failures;round++) {
        reset(0);
        bool a=false,s=false; pthread_t t[2];
        struct Job {bool *ok; unsigned wait; bool sound;} j[2]={{&a,round*37%200,true},{&s,round*91%700,false}};
        for (int i=0;i<2;i++) pthread_create(t+i,nullptr,[](void *p)->void * {auto j=(Job *)p; usleep(j->wait); *j->ok=j->sound?cycles(4):Arena::start(); return nullptr;},j+i);
        for (auto x:t) pthread_join(x,nullptr);
        if (!a||!s||!cycles(1)) expect_(false,"both at once");
    }
    if (!failures) expect_(true,"both at once, 40 interleavings");
    // The same with the real Wi-Fi code.
    before_wifi(0);
    expect_(Wifi::start()&&wifi()&&cycles(5)&&wifi(),"Wi-Fi first, then sound five times");
    before_wifi(0);
    expect_(Audio::start()&&Wifi::start()&&Audio::healthy()&&Audio::stop()&&cycles(3)&&wifi(),"Wi-Fi starts while a sound plays");
    before_wifi(0);
    expect_(cycles(1),"a sound finishes");
    expect_(Wifi::start()&&wifi()&&Wifi::slot!=Audio::Dma::slot&&Wifi::bank!=Audio::Dma::bank,"then Wi-Fi starts");
    expect_(cycles(5)&&wifi(),"and sound goes on five times, Wi-Fi stays routed");
    expect_(Arena::start()&&cycles(3)&&wifi()&&routed(Arena::slot,0x541,Arena::bank),"then the sensors, and sound again");
    before_wifi(0);
    expect_(cycles(1)&&Arena::start()&&Wifi::start()&&cycles(3)&&wifi()&&routed(Arena::slot,0x541,Arena::bank),"sound, sensors, Wi-Fi, sound");
    expect_(Wifi::leave()&&cycles(3)&&routed(Arena::slot,0x541,Arena::bank),"Wi-Fi leaves, the others stay");
    before_wifi(109);
    expect_(cycles(1)&&!Wifi::start()&&cycles(3),"one free slot: Wi-Fi does without, sound keeps it");
    for (unsigned round=0;round<40&&!failures;round++) {
        before_wifi(0);
        bool ok[3]={}; pthread_t t[3];
        struct Job {bool *ok; unsigned wait; int who;} j[3]={{ok,round*37%200,0},{ok+1,round*91%700,1},{ok+2,round*53%900,2}};
        for (int i=0;i<3;i++) pthread_create(t+i,nullptr,[](void *p)->void * {auto j=(Job *)p; usleep(j->wait);
            *j->ok=j->who==0?cycles(4):j->who==1?Arena::start():Wifi::start(); return nullptr;},j+i);
        for (auto x:t) pthread_join(x,nullptr);
        if (!ok[0]||!ok[1]||!ok[2]||!cycles(1)||!wifi()) expect_(false,"all three at once");
    }
    if (!failures) expect_(true,"all three at once, 40 interleavings");
    puts(failures?"FAIL sound, sensors and Wi-Fi on one SMMU":"PASS sound, sensors and Wi-Fi on one SMMU");
    return !!failures;
}
