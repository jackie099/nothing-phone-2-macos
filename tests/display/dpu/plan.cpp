// The display controller's words for a frame of macOS, on the register model of test.cpp with the values the phone's
// firmware left (survey.inc). -DZOOM=1: the sharp raster has to scan out exactly as the firmware scans out its own 1080x2412 framebuffer.
#define main regression
#include "test.cpp"
#undef main
static unsigned pipe(unsigned off){return unsigned(r[P+off]);}
int main() {
    assert(!pong_dpu_request(9));
    handoff();ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;
    std::vector<unsigned> words={0x14,0x24,0x30,0x34,0xc,8,0x10,0x170,0xb4};
    for(const auto &f:Scale)words.push_back(f.offset);
    std::map<unsigned,unsigned> gop,now;
    through(4);
    for(unsigned o:words)gop[o]=pipe(o);
    assert(gop[0]==Full && gop[0xc]==Full && gop[0x24]==4320 && gop[0x30]==0x237ff && gop[0x38]==0x80000000 && !(gop[0xa04]&1));
    const unsigned at=writes.size();
    assert(show(0) && activeAddress==address(0));
    const unsigned first=writes.size()-at;
    unsigned differs=0;
    printf("     word  firmware  macOS frame (%ux%u, row %u)\n",Wide,Rows,FrameRow);
    for(unsigned o:words) {
        now[o]=pipe(o);
        if(o==0x14)assert(now[o]==address(0));
        else if(o==0x24)assert(now[o]==FrameRow);
        else if(o==0x30)assert(now[o]==0x236ff);            // the same pixels, alpha ignored
        else if(ZOOM==1)assert(now[o]==gop[o]);
        if(now[o]==gop[o])continue;
        differs++;printf("     %4x  %8x  %8x\n",o,gop[o],now[o]);
    }
    if(ZOOM==1)assert(differs==3);
    else assert(now[0]==Half && (now[0xa04]&1) && now[0xa10]==1u<<20);
    // Later flips: acknowledge, address, flush, start. Nothing else is written, 360 frames over three buffers.
    for(unsigned i=1;i<=360;i++) {
        const unsigned from=writes.size();
        assert(show(i%3) && activeAddress==address(i%3));
        const unsigned go=writes.size()-4;                  // a new buffer first invalidates the TLB, once
        assert(go==from+(i<3?2:0) && writes[go]==Ack && writes[go+1]==P+0x14 && writes[go+2]==FlushPort && writes[go+3]==GoPort);
        if(i%60==0)device.tick(&boot,true);
        assert(device.live());
    }
    for(unsigned o:words)if(o!=0x14)assert(pipe(o)==now[o]);
    assert(stats.maps.get()==3 && stats.flips.get()==361 && lookups==3*(SpanOf/Page)+358*(LengthOf/CpuPage));
    // back to the firmware's framebuffer with its own words
    const unsigned down=writes.size();
    step(0);back();
    for(unsigned o:words)assert(pipe(o)==gop[o]);
    printf("PASS %ux%u: %u words differ from the firmware's scanout, first frame %u stores, later ones 4, way back %u; %u page checks a frame\n",
           Wide,Rows,differs,first,unsigned(writes.size()-down),LengthOf/CpuPage);
    // The other raster's surface is refused and the copy goes on.
    handoff();ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;through(4);
    const unsigned odd=ZOOM==1?2304:4352;
    assert(!device.present(&boot,&mem[0],&mem[0],odd,mem[0].view.length,Bgra,59,true) && stats.reason.get()==Input && activeAddress==Gop);
    puts("PASS a frame of the other raster is refused, the firmware's framebuffer stays");
}
