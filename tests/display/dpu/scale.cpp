// Desktops larger than the panel, on the register model of test.cpp: the scaler's words against Linux's arithmetic, one latch from
// size to size and back, and every way out. -DZOOM=2 has no scaler to spare: there every other size is refused.
#define main regression
#include "test.cpp"
#undef main
struct Desk {unsigned w,h,row;Packed packed;};
// Row and compressed layout as macOS and the GPU driver (nm_a740_compute_ubwc4_layout) make them.
static constexpr Desk desks[]={{1280,2858,5120,{14757888,94208,5120,128}},{1344,3002,5376,{16269312,98304,5376,128}},{1600,3574,6400,{23052288,114688,6400,128}}};
static uint64_t whole(uint64_t n) {return (n+16383)&~16383ull;}
static bool large(unsigned i,const Desk &d,uint64_t length=0) {
    auto &m=mem[i];m.pa=0x808000000+i*0x2000000ull;m.view.length=length?length:whole(uint64_t(d.row)*d.h);
    largeSize=sizeOf(d.w,d.h);largeRow=d.row;
    return device.present(&boot,&m,&m,d.row,m.view.length,Bgra,59,true,d.w,d.h);
}
static unsigned word(unsigned off) {return unsigned(r[P+off]);}
// Values of the firmware that can be told from ours.
static void odd() {
    for(const auto &f:Scale)if(f.offset && f.offset!=0x38 && f.offset!=0xa04)r[P+f.offset]=0x5a000000|f.offset;
    r[P+ImageSize]=0x5a000004;
}
static std::map<unsigned,unsigned> words() {
    std::map<unsigned,unsigned> m;
    for(const auto &f:Scale)m[f.offset]=word(f.offset);
    for(unsigned o:{0x04,0x08,0x0c,0x10,0x14,0x1c,0x24,0x28,0x30,0x34,0x44,0x48})m[o]=word(o);
    return m;
}
static void fresh() {
    handoff();odd();ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;__atomic_store_n(&scaling,1u,__ATOMIC_RELAXED);
    Pairs::mode=0;through(4);
}
static std::vector<unsigned> since(size_t at) {return {writes.begin()+at,writes.end()};}
static const std::vector<unsigned> flip(){return {Ack,P+0x14,FlushPort,GoPort};}
// Linux v6.18 by its own steps: include/linux/math.h mult_frac, dpu_plane.c, dpu_hw_util.c, dpu_core_perf.c.
static uint32_t multFrac(uint32_t x,uint32_t n,uint32_t d) {const uint32_t q=x/d,rest=x%d;return q*n+rest*n/d;}
static uint64_t linuxClock(unsigned h) {
    uint64_t clk=1080ull*2450*120;
    if(h>2412){clk*=h;clk/=2412;}
    return clk*105/100;
}
static void arithmetic() {
    printf("     size       step x  step y   MHz  MB/s linear at 120 Hz\n");
    const unsigned mhz[]={395,414,494};
    for(unsigned i=0;i<3;i++) {
        const auto &d=desks[i];const unsigned size=sizeOf(d.w,d.h);
        assert(shrinks(size,500000000) && phaseStep(d.w,1080)==multFrac(1u<<21,d.w,1080) && phaseStep(d.h,2412)==multFrac(1u<<21,d.h,2412));
        assert(mdpClock(size)==linuxClock(d.h) && mdpClock(size)/1000000==mhz[i] && mdpClock(size)<=500000000);
        assert(mdpRate(size)>=uint64_t(d.w)*2450*120*4*120/100 && mdpRate(size)<=PipeRate);
        assert(d.packed.ok(size) && whole(uint64_t(d.row)*d.h)<=room(size) && allowedSurface(d.row,room(size),room(size),size)==(ZOOM==1));
        printf("     %ux%u  %6x  %6x  %4u  %u\n",d.w,d.h,phaseStep(d.w,1080),phaseStep(d.h,2412),unsigned(mdpClock(size)/1000000),unsigned(mdpRate(size)/1000000));
    }
    assert(phaseStep(1280,1080)==0x25ed09 && phaseStep(2858,2412)==0x25eac5);
    assert(linuxClock(2412)/1000000==333 && mdpClock(Full)==linuxClock(2412));
    assert(mdpClock(sizeOf(1600,3617))<=500000000 && mdpClock(sizeOf(1600,3618))>500000000);
    for(auto [w,h]:std::vector<std::pair<unsigned,unsigned>>{{1601,3574},{1600,3575},{1079,2858},{1280,2411},{1080,2412},{540,1206},{2160,4824},{0,0},{65535,65535}})
        assert(!shrinks(sizeOf(w,h),~0u));
    assert(!shape(uint64_t(1)<<32|1280,2858) && !shape(1280,uint64_t(1)<<32|2858) && !shape(0,0) && !shape(~0ull,~0ull) && !shape(1280,65536+2858));
    assert(shape(1080/ZOOM,2412/ZOOM)==SizeOf && shape(1280,2858)==(ZOOM==1?sizeOf(1280,2858):0));
    puts("PASS steps, clock and limits as Linux has them, three sizes allowed, nothing above");
}
// The clock of the pipe: the calculation, and what the survey does with it.
static void clocked() {
    assert(mdpRunsAt(0,0x105,0x4e,0x2000)==500000000 && mdpRunsAt(0,0x105,0xab00004e,0x2000)==500000000); // above L: calibration
    assert(mdpRunsAt(0,0x105,0x3a,0x9800)==375000000 && mdpRunsAt(0,0x104,0x4e,0x2000)==600000000); // half steps, and the most
    assert(!mdpRunsAt(0,0x104,0x4e,0x2001) && !mdpRunsAt(0,0x103,0x4e,0x2000) && !mdpRunsAt(0,0x100,0x4e,0x2000) && !mdpRunsAt(0,0x105,65535,65535));
    assert(mdpRunsAt(0,1,0,0)==19200000 && mdpRunsAt(0,3,0,0)==9600000);                             // the crystal: known, and too slow
    for(unsigned source:{2,3,4,5,6,7})assert(!mdpRunsAt(0,source<<8|5,0x4e,0x2000));
    assert(!mdpRunsAt(0,0,0x4e,0x2000) && !mdpRunsAt(0,~0u,0x4e,0x2000) && !mdpRunsAt(~0u,0x105,0x4e,0x2000) && !mdpRunsAt(~0u,~0u,~0u,~0u));
    assert(!mdpRunsAt(0,0x105,0,0x2000) && !mdpRunsAt(0,0x105,~0u,0x2000) && !mdpRunsAt(0,0x105,0x4e,0) && !mdpRunsAt(0,0x105,0x4e,~0u) &&
        !mdpRunsAt(0,0x105,0x10000,0x2000));
    assert(!mdpRunsAt(1u<<31,0x105,0x4e,0x2000) && !mdpRunsAt(1,0x105,0x4e,0x2000) && !mdpRunsAt(1u<<4,0x105,0x4e,0x2000) &&
        mdpRunsAt(2,0x105,0x4e,0x2000)==500000000);
    // Without a rate the driver is the one without the scaler: 1:1 works, the switch stays on, and nothing is written elsewhere.
    struct Case {unsigned at,value,denied;bool three,one;const char *what;};
    const Case cases[]={{0,0,0,true,true,"500 MHz"},{0xaf00010,0x47,0,true,false,"455 MHz"},{0xaf00010,0x3a,0,false,false,"372 MHz"},
        {0xaf080f0,0x405,0,false,false,"PLL1"},{0xaf080f0,~0u,0,false,false,"CFG all ones"},{0xaf080f0,0,0,false,false,"CFG zero"},
        {0xaf080f0,1,0,false,false,"crystal"},{0xaf00010,~0u,0,false,false,"L all ones"},{0xaf00014,0,0,false,false,"alpha zero"},
        {0xaf080ec,1u<<31,0,false,false,"root off"},{0,0,0xaf00010,false,false,"L not readable"},{0,0,0xaf080f0,false,false,"CFG not readable"}};
    for(const auto &c:cases) {
        handoff();odd();ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;scaling=1;Pairs::mode=0;
        assert(shape(1600,3574) && clockNow()==~0u);                        // not read yet: the climb may start with it
        char b[320];assert(pong_dpu_scale_format(b,sizeof b)>0 && strstr(b,"mdpMHz=0 "));
        if(c.at)r[c.at]=c.value;
        deny=c.denied;setTime(0);step(1);deny=0;
        assert(writes.empty() && stats.ready.get()==1);
        for(unsigned n=2;n<=4;n++){step(n);assert(stats.ready.get()==n);}
        assert(!stats.blocked.get() && pllReads<=2 && pong_dpu_scale(-1)==1 && shape(1080,2412)==Full);
        assert(!!shape(1280,2858)==c.three && !!shape(1600,3574)==c.one);
        assert(show(0) && large(1,desks[0])==c.three);
        if(!c.three)assert(stats.reason.get()==Input && !stats.blocked.get());
        step(0);back();
    }
    // Every survey reads it again.
    fresh();assert(shape(1280,2858) && pllReads==2);step(0);
    r[0xaf080f0]=0x605;writes.clear();setTime(0);step(1);assert(!shape(1280,2858) && clockNow()==0 && pllReads==2);
    step(0);r[0xaf080f0]=0x105;writes.clear();setTime(0);step(1);assert(shape(1280,2858) && clockNow()==500000000);step(0);
    puts("PASS clock of the pipe: 500 MHz from its words, other sources, zeros, ones, off or not yet used leave the scaler off, 1:1 untouched");
}
static void switching() {
    for(const auto &d:desks) {
        fresh();const auto firmware=words();const unsigned size=sizeOf(d.w,d.h);
        // one size: address only, and the word that Linux doesn't know is never written
        assert(show(0) && show(1));auto at=writes.size();assert(show(0) && since(at)==flip());
        for(unsigned a:writes)assert(a!=P+ImageSize);
        const auto plain=words();const unsigned txn=stats.txn.get();
        // to the larger one in one latch
        at=writes.size();assert(large(2,d) && activeAddress==address(2) && activeWidth==size && activePitch==d.row);
        assert(stats.txn.get()==txn+1 && stats.level.get()==4 && !stats.drops.get());
        auto order=since(at);
        assert(order[0]==C+0x610 && order[1]==C+0x7f0);order.erase(order.begin(),order.begin()+2);      // its new slot
        std::vector<unsigned> want={Ack};
        for(const auto &f:Scale)want.push_back(P+f.offset);
        for(unsigned o:{0x04,0x30,0x34,0x38,0x24,0x28,0x44,0x48,0x138,0x1c,0x14})want.push_back(P+o);
        want.push_back(FlushPort);want.push_back(GoPort);
        assert(order==want);
        const std::map<unsigned,unsigned> expected={{0x00,size},{0x04,size},{0x08,0},{0x0c,Full},{0x10,0},{0x14,address(2)},{0x1c,0},{0x24,d.row},{0x28,0},
            {0x30,0x236ff},{0x34,Unpack},{0x38,1u<<31},{0x44,firmware.at(0x44)},{0x48,firmware.at(0x48)},
            {0x100,0},{0x104,0},{0x108,size},{0x110,0},{0x114,0},{0x118,size},{0x120,0},{0x124,0},{0x128,size},{0xa90,0},{0xa94,0},{0xa98,0},{0xa9c,0},
            {0xa10,multFrac(1u<<21,d.w,1080)},{0xa14,multFrac(1u<<21,d.h,2412)},{0xa18,multFrac(1u<<21,d.w,1080)},{0xa1c,multFrac(1u<<21,d.h,2412)},
            {0xa20,0x02040204},{0xa40,size},{0xa44,size},{0xa48,Full},{0xa04,0x34001}};     // bit 31 reads as zero
        assert(words()==expected && !stats.differ.get() && stats.image.get()==0x5a000004);
        at=writes.size();assert(large(2,d) && since(at)==flip());
        device.tick(&boot,true);assert(device.live());
        assert(large(3,d));at=writes.size();assert(large(2,d) && since(at)==flip());
        // and back: everything as it was, also the word
        at=writes.size();assert(show(1));order=since(at);want.erase(want.end()-3);want.insert(want.end()-2,P+0x14);
        assert(order==want);
        auto again=words();assert(again.at(0x14)==address(1));again[0x14]=plain.at(0x14);assert(again==plain);
        at=writes.size();assert(show(0) && since(at)==flip() && show(1));
        assert(stats.resizes.get()==2 && stats.shrunk.get()==4 && !stats.refused.get() && !stats.blocked.get());
        // from one larger size to another
        const auto &e=desks[(&d-desks+1)%3];
        assert(large(2,d) && large(4,e) && word(0)==sizeOf(e.w,e.h) && word(4)==sizeOf(e.w,e.h) && word(0xa10)==phaseStep(e.w,1080) && word(0x24)==e.row);
        step(0);back();assert(words()==firmware && stats.restore.get()==1 && drawn.blits==1 && drawn.w==e.w && drawn.h==e.h && drawn.row==e.row && !drawn.fills);
    }
    char b[320];const int n=pong_dpu_scale_format(b,sizeof b);assert(n>0 && n<int(sizeof b) && strstr(b,"on=1 now=0 src=1280x2858 "));printf("     %s\n",b);
    puts("PASS 1:1 to scaled to 1:1 in one latch each, words in order and by value, flips are four stores, full restore, mirror");
}
static void faulty() {
    const auto &d=desks[0];
    // Every store of the way there and of the way back fails once.
    std::vector<unsigned> stores;
    for(const auto &f:Scale)stores.push_back(P+f.offset);
    for(unsigned o:{0x04,0x30,0x34,0x24,0x28,0x44,0x48,0x138,0x1c,0x14})stores.push_back(P+o);
    for(unsigned a:stores)for(bool there:{true,false}) {
        fresh();const auto firmware=words();assert(show(0));
        if(!there)assert(large(1,d));
        stall=a;assert(!(there?large(1,d):show(0)));
        back();auto now=words();assert(now==firmware);
        assert(stats.error.get()==Store && stats.restore.get()==1 && unsigned(pong_dpu_scale(-1))==(there?0u:1u) && stats.shrinkFaults.get()==there);
        assert(there==(shape(1280,2858)==0) && shape(1080,2412)==Full);
    }
    // It latches, but SRC_SIZE or the operation reads back wrong.
    for(unsigned off:{0x00u,0xa04u,0x24u,0x14u}) {
        fresh();const auto firmware=words();assert(show(0));inject=P+off;flipMask=2;assert(!large(1,d));
        assert(stats.error.get()==Latch && !pong_dpu_scale(-1));back();assert(words()==firmware);
    }
    // Any other word: a note, no stop. Bit 31 of the operation is known.
    fresh();inject=P+0xa10;flipMask=4;assert(large(0,d) && stats.differ.get()==1 && stats.differOff.get()==0xa10 &&
        stats.differWant.get()==0x25ed09 && stats.differGot.get()==(0x25ed09^4) && pong_dpu_scale(-1)==1);step(0);back();
    // The display runs dry, or the link reports a fault: scaler off, and nothing else is.
    for(auto [at,bit]:std::map<unsigned,unsigned>{{PP,1u<<26},{D+0xc,1},{C+0x58,2}}) {
        fresh();const auto firmware=words();assert(large(0,d));r[at]|=bit;device.tick(&boot,true);
        assert(stats.error.get()==Fault && !pong_dpu_scale(-1) && stats.shrinkFaults.get()==1);back();assert(words()==firmware);
        step(0);r[at]&=~uint64_t(bit);writes.clear();setTime(0);through(4);
        assert(show(0) && !large(1,d) && stats.reason.get()==Input && !stats.blocked.get());back();        // as with kern.pong_dpu_scale=0
    }
    // The same at 1:1 says nothing about the scaler.
    fresh();assert(show(0));r[PP]|=1u<<26;device.tick(&boot,true);assert(stats.error.get()==Fault && pong_dpu_scale(-1)==1 && !stats.shrinkFaults.get());back();
    // No latch at all: the pins stay.
    fresh();assert(show(0));stuck=true;assert(!large(1,d) && device.quarantine() && stats.restore.get()==2 && mem[0].wired && mem[1].wired);
    for(auto &m:mem){m.refs=1;m.wired=0;}
    printf("PASS %zu stores that fail, there and back, wrong readbacks, underrun, link and bank faults, stuck flush: the firmware's words again, scaler off\n",stores.size());
}
static void inputs() {
    const auto &d=desks[0];const unsigned size=sizeOf(d.w,d.h);
    const auto refused=[&](auto f) {
        fresh();const auto firmware=words();assert(show(0) && large(1,d));assert(!f());
        assert(stats.reason.get()==Input && !stats.blocked.get() && !stats.error.get());back();assert(words()==firmware && pong_dpu_scale(-1)==1);
    };
    const auto call=[&](uint64_t pitch,uint64_t length,uint64_t allocation,uint64_t w,uint64_t h,unsigned format=Bgra,int pid=59) {
        mem[2].pa=0x808000000+2*0x2000000ull;mem[2].view.length=length;
        return device.present(&boot,&mem[2],&mem[2],pitch,allocation,format,pid,true,w,h);
    };
    const uint64_t n=whole(5120*2858);
    refused([&]{return call(8640,whole(8640*4824),whole(8640*4824),2160,4824);});     // too large
    refused([&]{return call(6400,whole(6400*3575),whole(6400*3575),1600,3575);});
    refused([&]{return call(6404,whole(6404*3574),whole(6404*3574),1601,3574);});
    refused([&]{return call(7168,whole(7168*3574),whole(7168*3574),1600,3574);});     // fits the size, not the slot
    refused([&]{return call(5120,SlotBytes,SlotBytes,1280,2858);});
    refused([&]{return call(5116,n,n,1280,2858);});                                   // row shorter than the picture, crooked, too long
    refused([&]{return call(5122,n+16384,n+16384,1280,2858);});
    refused([&]{return call(5924,whole(5924*2858),whole(5924*2858),1280,2858);});
    refused([&]{return call(5120,n,5120*2858-1,1280,2858);});                         // allocation too short, or longer than its memory
    refused([&]{return call(5120,n,n+1,1280,2858);});
    refused([&]{return call(5120,n,n,0,0);});
    refused([&]{return call(5120,n,n,(1ull<<32)|1280,2858);});
    refused([&]{return call(5120,n,n,1280,(1ull<<32)|2858);});
    refused([&]{return call(5120,n,n,2858,1280);});
    refused([&]{return call(5120,n,n,1280,2858,0x52476841);});                        // half floats
    refused([&]{return call(5120,n,n,1280,2858,Bgra,0);});
    refused([&]{return call(5184,whole(5184*2858),whole(5184*2858),1280,2858);});     // the same size with another row
    // One surface cannot have two sizes.
    fresh();assert(show(0) && large(1,d));mem[0].view.length=n;assert(!device.present(&boot,&mem[0],&mem[0],4352,n,Bgra,59,true,1088,3000));
    assert(stats.error.get()==Wire && stats.wireCheck.get()==Pitch);back();
    // The switch: 0 is the driver without the scaler, also while such a picture is on screen.
    fresh();assert(show(0) && large(1,d) && pong_dpu_scale(2)==EINVAL && !pong_dpu_scale(0) && !shape(1280,2858));
    assert(!large(2,d) && stats.reason.get()==Input && !stats.blocked.get());back();assert(!pong_dpu_scale(1) && shape(1280,2858)==size);
    // Screenshots: the scaled picture in the packet of the panel's size.
    fresh();assert(show(0) && large(1,d));PongSnap::state=2;PongSnap::Presented data;drawn={};
    device.snapshot(data);assert(PongSnap::state==3 && staged==&mem[1] && drawn.shrunk==1 && drawn.w==1280 && drawn.h==2858 && drawn.row==5120);
    PongSnap::state=0;step(0);back();
    // The bank and the table hold the whole surface and the guards behind it, at the largest size too.
    fresh();assert(large(0,desks[2]));
    const unsigned pages=(6400*3574+4095)/4096;auto t=device.table;
    for(unsigned i=0;i<pages;i++)assert(t.slot(0)[i]==((mem[0].pa+i*Page)|ScanPte));
    for(unsigned i=0;i<4;i++)assert(t.slot(0)[pages+i]==(t.pa(Scratch+i)|Pte));
    for(unsigned i=pages+4;i<SlotTables*Entries;i++)assert(!t.slot(0)[i]);
    assert(!(t.slot(1)[0]&1));step(0);back();
    puts("PASS too large, crooked, short and foreign surfaces are refused without a fault, switch, screenshot, 23 MB mapped with guards");
}
// The compressed companion of a larger picture. The model shows its row, not its tiles.
static void compressed() {
    static IOMemoryDescriptor comp[3];
    for(const auto &d:desks) {
        fresh();const auto firmware=words();const unsigned size=sizeOf(d.w,d.h);Pairs::mode=2;stats.decoder.set(1);
        assert(show(0) && large(1,d));
        for(auto &c:comp){c=IOMemoryDescriptor{};c.pa=0x880000000+(&c-comp)*0x2000000ull;c.view.length=whole(d.packed.bytes);}
        const auto note=[&](Packed l){return native_adreno_note_ubwc_companion(mem[1].pa,&comp[0],l.bytes,l.pixels,l.pitch,l.flags);};
        assert(native_adreno_is_dpu_scanout_surface(mem[1].pa));
        Packed l=d.packed;l.pitch-=256;assert(!note(l));l=d.packed;l.flags=64;assert(!note(l));l=d.packed;l.bytes=l.pixels+l.pitch*(d.h-4);assert(!note(l));
        l=d.packed;l.pitch=d.w*4+1024;assert(!note(l));l=d.packed;l.bytes=SlotBytes;assert(!note(l));
        assert(!native_adreno_note_ubwc_companion(mem[0].pa,&comp[0],16269312,98304,5376,128)); // on screen at 1:1: not such a row
        assert(stats.unfit.get()==6 && note(d.packed));
        // the model's surface list has no companions: tell its page checks about this one
        auto &m=mem[2];m=IOMemoryDescriptor{};
        assert(stats.paired.get()==1);
        const auto &s=device.slots[1];assert(s.size==size && !s.packed.bytes);
        Pairs::mode=0;Pairs::drop(&comp[0]);assert(!stats.paired.get() && comp[0].refs==1);
        // what the pipe is told
        device.slots[2]=device.slots[1];device.slots[2].packed=d.packed;const Look look=device.look(2);
        assert(look.addr==address(2)+d.packed.pixels && look.row==d.packed.pitch && look.meta==address(2) && look.metaRow==128 && look.size==size &&
               look.op==((1u<<31)|1) && look.fmt==(0x236ffu|Tiled) && look.unpack==UnpackRgba && look.ubwc==1u<<30);
        device.slots[2]={};
        // a companion for another size than the picture's
        Packed other=desks[(&d-desks+1)%3].packed;
        assert(!other.ok(size) || other.pitch>=d.packed.pitch);assert(!d.packed.ok(sizeOf(1600,3574)) || d.w==1600);
        // no reader can unpack it, and no copy may read the stale surface
        const unsigned on=device.shown-1;device.slots[on].packed=d.packed;device.source=device.look(on).addr;PongSnap::state=2;PongSnap::Presented data;
        for(bool raw:{false,true}){PongSnap::packed=raw;const auto a=device.snapshot(data);assert(a.rc==EIO && !strcmp(a.why,"scaled") && PongSnap::state==2);}
        PongSnap::packed=false;PongSnap::state=0;drawn={};device.mirror(&boot);assert(drawn.fills==1 && !drawn.blits);
        // a fault with a compressed picture: that goes first, the scaler gets another try
        r[PP]|=1u<<26;device.tick(&boot,true);assert(stats.error.get()==Fault && stats.shrinkFaults.get()==1 && pong_dpu_scale(-1)==1);
        back();assert(words()==firmware);
    }
    puts("PASS compressed companions of the three sizes: exact layout, words, refused snapshot, black mirror, compressed is the first suspect");
}
// The climb: a table full of two sizes, and a dark panel. As climb.cpp, one swap a period.
static int wanted=-1;static unsigned turn,kind;
static void period() {
    setTime(us+8696);device.tick(&boot,true);
    const unsigned k=turn++%3+3*kind;
    if(device.live() && (wanted<0?show(k):large(k,desks[wanted])))return;
    device.copied(wanted<0 || shape(desks[wanted].w,desks[wanted].h));
}
static bool reach(unsigned ms,auto done) {for(uint64_t end=us+ms*1000ull;us<end;){if(done())return true;period();}return done();}
static void climbing() {
    bootAuto=2;handoff();odd();ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;scaling=1;Pairs::mode=0;wanted=-1;turn=kind=0;
    const auto firmware=words();
    assert(reach(9000,[]{return stats.flips.get()>20;}) && stats.maps.get()==3);
    kind=1;assert(reach(100,[]{return stats.maps.get()==6;}));          // six slots of the first size, as linear and compressed ones would be
    wanted=0;kind=2;unsigned flips=stats.flips.get();period();
    assert(stats.flips.get()==flips+1 && stats.resizes.get()==1 && device.live() && activeWidth==sizeOf(1280,2858)); // at once
    period();assert(device.live() && stats.maps.get()==8);
    period();assert(stats.refills.get()==1 && stats.drops.get()==1 && !stats.blocked.get() && !stats.tries.get());   // the third finds no slot
    back();assert(words()==firmware && drawn.blits>=1);
    const uint64_t t=us;flips=stats.flips.get();
    assert(reach(4000,[&]{return stats.flips.get()>flips+10;}));
    printf("     table full after a change of size: copied for %llu ms, then %u slots\n",(unsigned long long)(us-t)/1000,3);
    assert(activeWidth==sizeOf(1280,2858) && !stats.falls.get() && stats.climbs.get()==2 && !stats.tries.get());
    assert(reach(15000,[&]{return stats.flips.get()>flips+400;}) && stats.refills.get()==1);
    // The panel goes dark with the large picture on it.
    drawn={};assert(!pong_dpu_hold(true));period();assert(pong_dpu_hold(true));back();
    assert(words()==firmware && drawn.blits==1 && drawn.w==1280 && !stats.blocked.get());
    const auto n=writes.size();granted=true;panelDark=true;for(int i=0;i<500;i++){setTime(us+8696);device.tick(&boot,true);}
    assert(writes.size()==n);granted=false;panelDark=false;pong_dpu_hold(false);
    flips=stats.flips.get();assert(reach(8000,[&]{return stats.flips.get()>flips+3;}) && activeWidth==sizeOf(1280,2858) && stats.resumes.get()==2);
    // The small mode again while it runs, and a size that nobody can show: copied, no climb is tried.
    wanted=-1;kind=0;period();assert(device.live() && activeWidth==Full && activePitch==FrameRow && word(4)==0x5a000004);
    wanted=2;kind=2;scaling=0;period();assert(!device.live());back();
    const unsigned climbs=stats.climbs.get();for(int i=0;i<6000;i++)period();
    assert(stats.climbs.get()==climbs && !stats.blocked.get() && stats.phase.get()==unsigned(Phase::Frames) && stats.tries.get()==0);
    scaling=1;flips=stats.flips.get();assert(reach(8000,[&]{return stats.flips.get()>flips;}) && activeWidth==sizeOf(1600,3574));
    assert(clockNow()==500000000);
    // The scaler fails: one fall, then copies without another try, and 1:1 comes back by itself.
    r[PP]|=1u<<26;period();assert(!device.level && !scaling && stats.error.get()==Fault);r[PP]&=~uint64_t(1u<<26);
    for(int i=0;i<12000;i++)period();
    assert(!device.level && stats.falls.get()>=1 && stats.phase.get()!=unsigned(Phase::GaveUp));
    wanted=-1;kind=0;assert(reach(20000,[]{return device.live() && activeWidth==Full && device.shown;}));
    bootAuto=0;puts("PASS a full table is emptied once and refilled, sleep and wake at 1280x2858, switch off and on, a fault leaves copies and 1:1");
}
int main() {
    setbuf(stdout,nullptr);assert(!pong_dpu_request(8));
    arithmetic();
    if(ZOOM==2) {
        handoff();through(4);for(const auto &d:desks){assert(!large(0,d) && stats.reason.get()==Input && activeAddress==Gop);}
        assert(show(0) && !large(1,desks[0]));back();puts("PASS no other size in the enlarged raster");return 0;
    }
    clocked();switching();faulty();inputs();compressed();climbing();
    memset(&stats,255,sizeof(stats));char b[320];const int n=pong_dpu_scale_format(b,sizeof b);assert(n>0 && n<int(sizeof b));
    printf("PASS longest counters %d bytes of %zu\n",n,sizeof b);
}
