// The raster choice, the CPU copy and the snapshots. -DZOOM=1 is the sharp raster (1080x2412), 2 the old one.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include "PongScanout.h"
static int argument=-1;static unsigned asked;       // pong-zoom on the command line, -1 absent
extern "C" int PE_parse_boot_argn(const char *n,void *v,int size){
    assert(!strcmp(n,"pong-zoom") && size==4);asked++;
    if(argument<0)return 0;
    memcpy(v,&argument,4);return 1;
}
using IOReturn=int;using IOLock=std::mutex;
enum{kIOReturnSuccess=0};
static IOLock *IOLockAlloc(){return new IOLock;}
static void IOLockFree(IOLock *p){delete p;}
static void IOLockLock(IOLock *p){p->lock();}
static bool IOLockTryLock(IOLock *p){return p->try_lock();}
static void IOLockUnlock(IOLock *p){p->unlock();}
struct OSObject{};
struct IOCommandGate;
struct IOWorkLoop{int addEventSource(IOCommandGate *);void removeEventSource(IOCommandGate *);} loop;
struct IOCommandGate{
    using Action=int(*)(OSObject *,void *,void *,void *,void *);
    OSObject *owner;Action action;IOWorkLoop *at=nullptr;
    static IOCommandGate *commandGate(OSObject *o,Action a){return new IOCommandGate{o,a};}
    IOWorkLoop *getWorkLoop(){return at;}
    int attemptCommand(void *a){return action(owner,a,nullptr,nullptr,nullptr);}
    void release(){delete this;}
};
int IOWorkLoop::addEventSource(IOCommandGate *g){g->at=this;return 0;}
void IOWorkLoop::removeEventSource(IOCommandGate *g){g->at=nullptr;}
static size_t allocated;
static void *IOMallocData(size_t n){allocated=n;return malloc(n);}      // ASan guards its end
static unsigned ms;static std::function<void()> nap;
static void IOSleep(unsigned n){ms+=n;if(nap)nap();}
static bool ml_at_interrupt_context(){return false;}
static bool ml_get_interrupts_enabled(){return true;}
extern "C" unsigned pong_display_now_ms(void){return ms;}
#include "PongSnap.h"
#include "PongDpuPlan.h"
int pong_metal_pid=59;
extern "C" int pong_fbsnap_tag(const void *,bool){return 59;}

static const unsigned W=1080/ZOOM,H=2412/ZOOM,Pitch=(W*4+255)&~255u;
static uint32_t seedOf(unsigned x,unsigned y){return 0xff000000u|(x*2654435761u^y*40503u);}
static std::vector<uint32_t> picture(){
    std::vector<uint32_t> p(Pitch/4*H,0xcccccccc);
    for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++)p[y*Pitch/4+x]=seedOf(x,y);
    return p;
}
static uint32_t shown(unsigned x,unsigned y){return seedOf(x/ZOOM,y/ZOOM);}
static uint32_t crc(uint32_t c,uint32_t v){
    c^=v;for(int i=0;i<32;i++)c=(c>>1)^((c&1)?0xedb88320u:0);return c;
}
static unsigned channel(uint32_t v,unsigned c){return (v>>(8*c))&255;}

static void rasters(){
    using namespace PongMode;
    assert(zoom()==ZOOM && asked==1 && Width==W && Height==H && scale()==2/ZOOM && W/scale()==540 && H/scale()==1206);
    assert(zoom()==ZOOM && asked==1); // once per boot
    const uint64_t surfW=W;uint32_t w=PongMode::Width;
    assert(surfW==PongMode::Width && w==W && PongMode::Width*4==W*4 && logical(W,H) && !logical(H,W) && !logical(540*ZOOM,1206*ZOOM));
    uint8_t a[16],b[16];for(int i=0;i<16;i++)a[i]=b[i]=uint8_t(17*i);
    tag(b);
    assert(!memcmp(a,b,15) && (a[15]!=b[15])==(ZOOM==1)); // version and variant stay
    printf("PASS raster %ux%u, scale %u, 540x1206 points, %s UUID\n",W,H,scale(),ZOOM==1?"own":"old");
}
static std::vector<uint32_t> gop;     // 4320 bytes a row, two guard words on both sides
static uint32_t *panel(){return gop.data()+2;}
static constexpr uint64_t GopBytes=4320ull*2412;
static void copies(){
    const auto src=picture();
    const uint32_t whole[4]={0,0,W,H};
    std::vector<uint32_t> snap(W*H+1,0xabababab);
    for(bool armed:{false,true}){
        gop.assign(1080*2412+4,0xfeedface);
        assert(PongMode::blit(panel(),GopBytes,4320,src.data(),src.size()*4,Pitch,whole,whole,false,nullptr,0,armed?snap.data():nullptr));
        for(unsigned y=0;y<2412;y++)for(unsigned x=0;x<1080;x++)assert(panel()[y*1080+x]==shown(x,y));
        assert(gop[0]==0xfeedface && gop[1]==0xfeedface && gop[gop.size()-2]==0xfeedface && gop.back()==0xfeedface);
        if(armed)for(unsigned y=0;y<H;y++)for(unsigned x=0;x<W;x++)assert(snap[y*W+x]==seedOf(x,y));
    }
    assert(snap.back()==0xabababab);
    gop.assign(gop.size(),0xfeedface);
    assert(!PongMode::blit(panel(),GopBytes-1,4320,src.data(),src.size()*4,Pitch,whole,whole,false,nullptr,0));
    assert(!PongMode::blit(panel(),GopBytes,4320,src.data(),uint64_t(Pitch)*(H-1),Pitch,whole,whole,false,nullptr,0));
    const uint32_t over[4]={1,0,W,H};
    assert(!PongMode::blit(panel(),GopBytes,4320,src.data(),src.size()*4,Pitch,whole,over,false,nullptr,0));
    for(auto v:gop)assert(v==0xfeedface);
    const uint32_t from[4]={2,3,30,40},to[4]={6,8,30,40};
    assert(PongMode::blit(panel(),GopBytes,4320,src.data(),src.size()*4,Pitch,from,to,false,nullptr,0xff000000));
    for(unsigned y=0;y<2412;y++)for(unsigned x=0;x<1080;x++){
        const unsigned lx=x/ZOOM,ly=y/ZOOM;const bool in=lx>=6 && lx<36 && ly>=8 && ly<48;
        assert(panel()[y*1080+x]==(in?seedOf(lx-4,ly-5):0xff000000));
    }
    puts("PASS CPU copy of a frame and of a part, snapshot words, guards, refusals");
}
static PongSnap::Presented front;static OSObject display;
static int serve(OSObject *,void *a,void *,void *,void *){
    auto *result=static_cast<PongSnap::Result *>(a);
    *result=PongSnap::load()==PongSnap::Armed?front.strip(panel(),0xb8000000,GopBytes):PongSnap::Result{EBUSY,"context"};
    return 0;
}
struct Shot{int rc;const char *why;std::string head;std::vector<uint32_t> px;};
static Shot take(size_t size){
    const void *data=nullptr;const char *why=nullptr;
    Shot s;s.rc=pong_fbsnap_take(&data,size,&why);s.why=why;
    if(!s.rc){
        s.head.assign(static_cast<const char *>(data),160);
        if(size>160){s.px.resize((size-160)/4);memcpy(s.px.data(),static_cast<const char *>(data)+160,size-160);}
        pong_fbsnap_done();
    }
    assert(PongSnap::load()==PongSnap::Free);
    return s;
}
// As tools/pong-screen reads it.
static void decode(const Shot &s,unsigned z,const char *via){
    unsigned w,h,stride,zoom,pw,ph,gen,frame,took,raw,sum;int pid;char from[4];
    assert(!s.rc && s.head.size()==160 && s.head.back()=='\n');
    assert(sscanf(s.head.c_str(),"PFB1 %ux%u BGRX stride=%u zoom=%u panel=%ux%u gen=%u frame=%u pid=%d via=%3s ms=%u raw=%x panelCRC=%x",
                  &w,&h,&stride,&zoom,&pw,&ph,&gen,&frame,&pid,from,&took,&raw,&sum)==13);
    assert(w==1080/z && h==2412/z && stride==4*w && zoom==z && pw==1080 && ph==2412 && pid==59 && !strcmp(from,via));
    if(s.px.empty())return;
    assert(s.px.size()==w*h);
    uint32_t a=~0u,b=~0u;
    for(auto v:s.px)a=crc(a,v);
    for(unsigned y=0;y<2412;y++)for(unsigned x=0;x<1080;x++)b=crc(b,s.px[y/z*w+x/z]);
    assert(~a==raw && ~b==sum);
}
static void content(const Shot &s,unsigned z,uint32_t (*pixel)(unsigned,unsigned)){
    const unsigned w=1080/z;
    for(unsigned y=0;y<2412/z;y++)for(unsigned x=0;x<w;x++){
        const uint32_t got=s.px[y*w+x];
        if(z==1){assert(got==pixel(x,y));continue;}
        for(unsigned c=0;c<4;c++){
            const unsigned sum=channel(pixel(2*x,2*y),c)+channel(pixel(2*x+1,2*y),c)+channel(pixel(2*x,2*y+1),c)+channel(pixel(2*x+1,2*y+1),c);
            assert(channel(got,c)==(sum+2)/4);
        }
    }
}
static uint32_t black(unsigned,unsigned){return 0xff000000;}
static void snapshots(){
    PongSnap::attach(&display,&loop,serve);
    assert(take(2605119).rc==EINVAL && take(10420001).rc==EINVAL && take(0).rc==EINVAL && !allocated);
    front.pid=59;front.pitch=4320;front.blank=false;
    // idle: read back from the scanout
    for(size_t size:{size_t(160),PongSnap::Small,PongSnap::Whole}){
        const auto src=picture();const uint32_t whole[4]={0,0,W,H};
        assert(PongMode::blit(panel(),GopBytes,4320,src.data(),src.size()*4,Pitch,whole,whole,false,nullptr,0));
        const auto s=take(size);
        if(size==PongSnap::Whole && ZOOM==2){assert(s.rc==EINVAL);continue;}
        const unsigned z=size==PongSnap::Whole?1:2;
        decode(s,z,"gop");if(size>160)content(s,z,shown);
    }
    assert(allocated==(ZOOM==1?PongSnap::Raw:PongSnap::Small));
    // a frame that arrives meanwhile, by copy or from the zero-copy surface
    for(size_t size:{PongSnap::Small,PongSnap::Whole}){
        if(size==PongSnap::Whole && ZOOM==2)continue;
        nap=[]{
            uint32_t *sink=front.begin(59);
            if(!sink)return;
            const auto src=picture();
            for(unsigned y=0;y<PongMode::Height;++y)memcpy(sink+y*PongMode::Width,src.data()+y*Pitch/4,PongMode::Width*4);
            front.finish(59,4320,sink,true);
        };
        const auto s=take(size);nap=nullptr;
        const unsigned z=size==PongSnap::Whole?1:2;
        decode(s,z,"cpu");content(s,z,shown);
    }
    // a blanked display: every pixel has to be black
    front.invalidate();front.filled(nullptr,4320);
    for(unsigned i=0;i<1080*2412;i++)panel()[i]=0xff000000;
    auto s=take(PongSnap::Small);decode(s,2,"gop");content(s,2,black);
    panel()[1080*1700+77]=0xff000001;s=take(PongSnap::Small);
    assert(s.rc==EIO && !strcmp(s.why,"blank-mismatch"));
    front.blank=false;s=take(PongSnap::Small);
    if(ZOOM==2)assert(s.rc==EIO && !strcmp(s.why,"replica-mismatch"));
    else decode(s,2,"gop");
    pong_metal_pid=60;s=take(PongSnap::Small);assert(s.rc==ECANCELED);pong_metal_pid=59;
    PongSnap::detach(&display);
    puts(ZOOM==1?"PASS snapshots: small picture = 2x2 average in the unchanged format, whole frame on request, scanout and arriving frame, blank check"
                :"PASS snapshots: as before, no whole-frame read, scanout and arriving frame, blank and replica checks");
}
static void budget(){
    using namespace PongDpu;
    const uint64_t span=(uint64_t(Pitch)*high(raster())+Page-1)&~uint64_t(Page-1),length=(span+CpuPage-1)&~uint64_t(CpuPage-1);
    const uint64_t worst=(uint64_t(ZOOM==1?5120:3072)*high(raster())+Page-1)/Page;
    static_assert(Bytes==425984 && SlotBytes==24u<<20 && SlotTables==12 && Scratch==100 && Window+Slots*SlotBytes==0x1c000000);
    static_assert(PlainBytes==12u<<20 && sizeOf(1080,2412)==Full && sizeOf(540,1206)==Half);
    assert(raster()==sizeOf(W,H) && worst+4<=PlainBytes/Page && length<=PlainBytes-4*Page && room(raster())==PlainBytes-4*Page);
    assert(allowedSurface(Pitch,length,length) && allowedSurface(W*4,length,length));
    assert(!allowedSurface(W*4-4,length,length) && !allowedSurface(Pitch+2,length,length) && !allowedSurface(Pitch,length,Pitch*H-1));
    assert(!allowedSurface((ZOOM==1?5120:3072)+4,PlainBytes-4*Page,PlainBytes-4*Page));
    assert(allowedSurface(ZOOM==1?4320:2160,PlainBytes-4*Page,PlainBytes-4*Page));
    assert(!allowedSurface(ZOOM==1?4320:2160,PlainBytes-3*Page,PlainBytes-4*Page)); // a larger slot is no reason to take more
    // the other raster's frames never pass
    assert(!allowedSurface(ZOOM==1?2304:4352,ZOOM==1?2785280:10502144,ZOOM==1?2785280:10502144));
    alignas(16384) static uint64_t arena[Bytes/8];
    Tables t{arena,0x810000000};t.init();
    const auto leaf=[&](uint64_t iova)->uint64_t{      // the walk the SMMU does: 1 GiB, 2 MiB, 4 KiB
        uint64_t e=arena[iova>>30];if((e&3)!=3)return 0;
        e=arena[((e&0xffffff000)-t.phys)/8+((iova>>21)&511)];if((e&3)!=3)return e;
        const uint64_t at=(e&0xffffff000)-t.phys;assert(at>=FirstSlot*Page && at<Scratch*Page || at==3*Page);
        return arena[at/8+((iova>>12)&511)];
    };
    for(unsigned k=0;k<Slots;k++){
        for(unsigned i=0;i<span/Page;i++)t.slot(k)[i]=(0x900000000+k*0x2000000ull+i*Page)|ScanPte;
        t.guard(k,unsigned(span/Page));
    }
    for(unsigned k=0;k<Slots;k++)for(uint64_t off=0;off<SlotBytes;off+=Page){
        const uint64_t e=leaf(address(k)+off);
        if(off<span)assert(e==((0x900000000+k*0x2000000ull+off)|ScanPte));
        else if(off<span+4*Page)assert(e==(t.pa(Scratch+(off-span)/Page)|Pte));
        else assert(!e);
    }
    for(uint64_t i=0;i<6*Block;i+=Page)assert((leaf(Alias+i)&~(Leaf|3))==Gop+(i&~uint64_t(Block-1)));
    assert(!leaf(Window+Slots*SlotBytes) && !leaf(Window-Page));
    printf("PASS page budget: row %u, %u rows, %llu pages of 4 KiB = %llu bytes a frame (%llu CPU pages wired), 3 frames %.1f MiB, %u slots %.1f MiB;\n"
           "     %u of %u table entries a slot, 4 guard pages, worst allowed row %llu entries; tables %u bytes\n",Pitch,H,
           (unsigned long long)(span/Page),(unsigned long long)span,(unsigned long long)(length/CpuPage),3*length/1048576.,Slots,Slots*length/1048576.,
           unsigned(span/Page),SlotTables*Entries,(unsigned long long)worst+4,Bytes);
}
// A larger desktop: the picture of a snapshot, against the same filter in floating point, and who may be shown.
static void larger(){
    static const unsigned sizes[][3]={{1280,2858,5120},{1344,3002,5376},{1600,3574,6400}};
    for(const auto &[w,h,row]:sizes){
        std::vector<uint32_t> src(row/4*h,0xcccccccc),out(1080*2412+2,0xfeedface);
        for(unsigned y=0;y<h;y++)for(unsigned x=0;x<w;x++)src[y*row/4+x]=seedOf(x,y);
        // the last pixels of the source are the last bytes that may be read
        std::vector<uint32_t> tight(src.begin(),src.begin()+row/4*(h-1)+w);
        PongMode::shrink(out.data()+1,reinterpret_cast<const uint8_t *>(tight.data()),row,w,h);
        assert(out.front()==0xfeedface && out.back()==0xfeedface);
        for(unsigned y=0;y<2412;y+=(y<8 || y>2400?1:7))for(unsigned x=0;x<1080;x++){
            const double fx=x*double(w)/1080,fy=y*double(h)/2412;const unsigned sx=unsigned(fx),sy=unsigned(fy),nx=sx+1<w?sx+1:sx,ny=sy+1<h?sy+1:sy;
            for(unsigned c=0;c<4;c++){
                const double top=channel(seedOf(sx,sy),c)*(1-(fx-sx))+channel(seedOf(nx,sy),c)*(fx-sx);
                const double low=channel(seedOf(sx,ny),c)*(1-(fx-sx))+channel(seedOf(nx,ny),c)*(fx-sx);
                const double want=top*(1-(fy-sy))+low*(fy-sy),got=channel(out[1+y*1080+x],c);
                if(fx-sx>1/200. && fx-sx<1-1/200. && fy-sy>1/200. && fy-sy<1-1/200.)assert(got>want-5 && got<want+3);
            }
        }
        const uint32_t whole[4]={0,0,w,h},panelRect[4]={0,0,W,H},part[4]={0,0,1080,2412};
        assert(front.eligible(nullptr,0x42475241,0,whole,panelRect,w,h)==(ZOOM==1?59:0));
        assert(!front.eligible(nullptr,0x42475241,0,whole,panelRect) && !front.eligible(nullptr,0x42475241,0,whole,part,w-1,h));
        assert(!front.eligible(nullptr,0x42475241,1,whole,panelRect,w,h) && !front.eligible(nullptr,0x52476841,0,whole,panelRect,w,h));
        // the copy of such a picture, and the read back of it for a snapshot
        if(ZOOM!=1)continue;
        assert(PongMode::blit(panel(),GopBytes,4320,src.data(),src.size()*4,row,whole,panelRect,false,nullptr,0xff000000));
        assert(front.eligible(nullptr,0x42475241,0,whole,panelRect,w,h)==59);
        PongSnap::state=PongSnap::Armed;assert(!front.begin(59) && PongSnap::state==PongSnap::Armed);PongSnap::state=PongSnap::Free;
        front.finish(59,4320,nullptr,true);assert(front.pid==59);
        PongSnap::attach(&display,&loop,serve);
        decode(take(PongSnap::Whole),1,"gop");
        PongSnap::detach(&display);
        assert(front.eligible(nullptr,0x42475241,0,panelRect,panelRect)==59 && !front.shrunk);
    }
    puts("PASS larger desktops: bilinear snapshot within its bounds, whole surfaces only, copied ones can be read back");
}
int main(){
    argument=ZOOM==PongMode::DefaultZoom?-1:ZOOM; // the default needs no argument
    rasters();copies();snapshots();budget();larger();
}
