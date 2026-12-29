// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM8450 hardware facts from Linux msm/dpu1 v6.18, sm8450.dtsi and
// stock-cape.dts. Keep the allowlists independent of the kernel glue.
#pragma once
#include <stdint.h>
#include "PongMode.h"
namespace PongDpu {
constexpr unsigned Gop=0xb8000000, Alias=0x20000000, Window=0x10000000;
constexpr unsigned Full=2412u<<16|1080, Half=1206u<<16|540;
constexpr unsigned Page=4096, Block=2u<<20, Entries=512;
// A frame of the sharp raster is 1080*4 bytes a row, 4352 as macOS allocates
// it: 2412*4352 = 2563 pages. 12 MiB also hold the longest row, 5120. The
// largest desktop, 1600x3574, needs 6400*3574 = 5585 pages: 24 MiB a slot.
constexpr unsigned Slots=8, SlotTables=12, SlotBytes=SlotTables*Block, PlainBytes=6*Block;
constexpr unsigned GopBlocks=22, FirstSlot=4, Scratch=FirstSlot+Slots*SlotTables;
constexpr unsigned Bytes=(Scratch+4)*Page;
static_assert(!(Bytes%16384) && !(Gop%(2u<<20)) && !(Alias%Block) && Window+Slots*SlotBytes<=Alias);
constexpr unsigned Ctl=0x15000, Intf=0x35000, Faults=0xc00001fe;
// sde_hw_catalog.h SDE_HW_VER_850 (Cape), _810 (Waipio).
constexpr unsigned Cape=0x80050000, Waipio=0x80010000;
constexpr unsigned SampleUs=400000;
constexpr unsigned Vig[4]={0x4000,0x6000,0x8000,0xa000};
constexpr unsigned Flush[4]={1,2,4,1u<<18};
constexpr unsigned Sid=0x2800, Mask=0x402, Groups=113, Banks=75;
constexpr unsigned Tcr=0x809c351c, Tcr2=0x38011, Enable=0x1027;
constexpr unsigned cbPage(unsigned bank) { return (128+bank)*Page; }
constexpr bool validBank(unsigned bank) { return bank>0 && bank<72; }
constexpr unsigned address(unsigned slot) { return Window+slot*SlotBytes; }
constexpr uint64_t MaxPa=1ull<<36, Leaf=(3ull<<53)|0xfc0; // nG AF IS AP=11 Attr0 NC
constexpr uint64_t Table=3, Pte=Leaf|3, Section=Leaf|1;
// Linux arm_lpae_prot_to_pte without IOMMU_CACHE: Normal NC, Outer
// Shareable. Only WS data uses these leaves. Keep both GOP paths intact.
constexpr unsigned CpuPage=16384, Mair0=0xff44;
constexpr uint64_t ScanPte=(Pte & ~(3ull<<8)) | (2ull<<8);
static_assert((ScanPte & 0xfff)==0xec3 && (Mair0 & 255)==0x44);
constexpr uint64_t Asid=uint64_t(Sid)<<48;
// The size of a picture as the pipe's registers have it.
constexpr unsigned sizeOf(unsigned w,unsigned h) {return h<<16|w;}
constexpr unsigned wide(unsigned size) {return size&65535;}
constexpr unsigned high(unsigned size) {return size>>16;}
static inline unsigned raster() {return PongMode::zoom()==1?Full:Half;}
// macOS draws a larger desktop into a larger surface and leaves the size of the display alone; the pipe's scaler shrinks it.
// Linux dpu_plane.c, _dpu_plane_calc_clk and _dpu_plane_calc_bw, with the factors of dpu_8_1_sm8450.h (105 and 120 %). Our
// panel has 2412+38 lines and 120 Hz at most. It is a command mode panel: a picture must be written no slower than the panel
// scans it out, and that is the same number. Linux rounds the ratio of the heights down to 1 in the bandwidth, this does not.
constexpr unsigned Lines=2450, Hz=120, Largest=sizeOf(1600,3574);
constexpr uint64_t PipeRate=4500000000;     // stock-cape.dts qcom,sde-max-per-pipe-bw-kbps
constexpr uint64_t mdpClock(unsigned size) {
    const uint64_t plain=uint64_t(1080)*Lines*Hz;
    return (high(size)>2412?plain*high(size)/2412:plain)*105/100;
}
constexpr uint64_t mdpRate(unsigned size) {return uint64_t(wide(size))*4*Lines*Hz*high(size)/2412*120/100;}
constexpr bool within(unsigned size) {
    return size!=Full && wide(size)>=1080 && high(size)>=2412 && wide(size)<=wide(Largest) && high(size)<=high(Largest) &&
        mdpRate(size)<=PipeRate;
}
constexpr bool shrinks(unsigned size,unsigned mdpHz) {return within(size) && mdpClock(size)<=mdpHz;}
// What the pipe's clock runs at, from the words of its root clock (dispcc-sm8450.c, disp_cc_mdss_mdp_clk_src) and of
// DISP_CC_PLL0. Linux clk-rcg2.c: divider in half steps, sources of disp_cc_parent_map_5. clk-alpha-pll.c: L in the low 16
// bits, 16 bits of fraction. Zero: unknown. That is another source, a clock that is off or has a setting which it doesn't
// use yet (update, dirty), words of zeros or ones, and more than the 600 MHz that no display clock of this chip reaches.
constexpr unsigned Xo=19200000, MdpMost=600000000;
constexpr bool answers(unsigned v) {return v && v!=~0u;}
constexpr unsigned mdpSource(unsigned cfg) {return cfg>>8&7;}
constexpr unsigned mdpRunsAt(unsigned cmd,unsigned cfg,unsigned l,unsigned alpha) {
    const unsigned halves=cfg&31?(cfg&31)+1:2;
    if((cmd&(1u<<31|1u<<4|1)) || !answers(cfg) || mdpSource(cfg)>1)return 0;
    if(mdpSource(cfg) && (!answers(l) || !answers(alpha) || !(l&65535)))return 0;
    const uint64_t from=mdpSource(cfg)?(uint64_t(Xo)*((l&65535)<<16|(alpha&65535)))>>16:Xo, hz=from*2/halves;
    return hz<=MdpMost?unsigned(hz):0;
}
static_assert(mdpRunsAt(0,0x105,0x4e,0x2000)==500000000);
// How much of a slot a picture may take. For the mode's own raster it stays what it was before the slots grew.
static inline unsigned room(unsigned size) {return (size==raster()?PlainBytes:SlotBytes)-4*Page;}
// UBWC 4.0, 32-bit pixels: a byte of flags for each tile of 16x4 pixels, then the tiles in rows of 4 lines.
// Linux dpu_hw_sspp.c: tiles in plane 0, flags in plane 2, channels always in the order of RGBA.
struct Packed {
    unsigned bytes,pixels,pitch,flags; // all of it, where the tiles start, bytes in a line of pixels and in a row of flags
    bool ok(unsigned size) const {
        const unsigned w=wide(size), h=high(size), most=size==raster()?5120:w*4+800;
        return pitch>=(w+15)/16*64 && pitch<=most && !(pitch&255) && flags>=(w+15)/16 && flags<=1024 && !(flags&63) &&
            pixels<=room(size) && !(pixels&(Page-1)) && pixels>=flags*((h+3)/4) &&
            bytes<=room(size) && bytes>=pixels+pitch*((h+3)/4*4);
    }
};
constexpr unsigned Tiled=2u<<30, UnpackRgba=0x03010002, Bwc=1, PixelExt=1u<<31, Rgb40=1u<<30, FetchReset=0x87;
// The decoder as pong's firmware leaves it: version 4.0, and level 2 and 3 swizzle, bank spread, highest bank bit 16 and
// macrotiles, which is what the GPU writes (PongAdrenoCp.cpp, bank and the NC_MODE words).
constexpr unsigned Decoder[][2]={{0x58,0x40000000},{0x144,0x103e},{0x150,2},{0x154,1}};
constexpr unsigned BankBit=16-13;
struct Route {
    unsigned group, bank, match;
    bool conflict, shared[Banks];
    bool add(unsigned i,unsigned m,unsigned r) {
        if (!(m>>31)) return true;
        if (m==~0u || (r&0x30000)==0x30000) return false;
        const unsigned mask=(m>>16)&0x7fff, cb=r&255;
        bool intersects= !((m^Sid)&0xffff&~(mask|Mask));
        if(intersects) {
            if(match || mask!=Mask || (m&0xffff)!=Sid || r!=cb || !validBank(cb)) conflict=true;
            group=i;bank=cb;match=m;
        } else if(!(r&0x30000) && cb<Banks) shared[cb]=true;
        return true;
    }
    bool ok() const {return !conflict && match && group && group<112 && validBank(bank) && !shared[bank];}
};
static inline bool allowedSurface(uint64_t pitch,uint64_t bytes,uint64_t allocation,unsigned size=raster()) {
    const unsigned row=wide(size)*4, most=size==Half?3072:row+800;
    return (size==raster() || (raster()==Full && within(size))) && pitch>=row && pitch<=most && !(pitch&3) &&
           pitch*high(size)<=allocation && allocation<=bytes && bytes<=room(size);
}
inline bool validRun(uint64_t pa,uint64_t n) {
    return pa>=0x80000000 && pa<MaxPa && n && n<=MaxPa-pa && !((n|pa)&(Page-1));
}
struct Tables {
    uint64_t *base,phys;
    uint64_t *page(unsigned n) const { return base+Entries*n; }
    uint64_t pa(unsigned n) const { return phys+n*Page; }
    uint64_t *slot(unsigned n) const { return page(FirstSlot+SlotTables*n); }
    void init() {
        for(unsigned i=0;i<Bytes/8;i++) base[i]=0;
        base[0]=pa(1)|Table;
        base[Gop>>30]=pa(2)|Table;
        // Reserve a whole scratch page group at the end. No identity map
        // for XNU RAM. Cover only 42 MiB of the reserved 43 MiB GOP via
        // blocks, and its final MiB via pages. Alias only the scanout span.
        for(unsigned i=0;i<GopBlocks-1;i++)
            page(2)[((Gop>>21)&511)+i]=(Gop+i*Block)|Section;
        page(2)[((Gop>>21)&511)+GopBlocks-1]=pa(3)|Table;
        for(unsigned i=0;i<256;i++) page(3)[i]=(Gop+21*Block+i*Page)|Pte;
        for(unsigned i=0;i<6;i++) page(1)[(Alias>>21)+i]=(Gop+i*Block)|Section;
        for(unsigned i=0;i<Slots*SlotTables;i++) page(1)[(Window>>21)+i]=pa(FirstSlot+i)|Table;
    }
    void guard(unsigned index,unsigned count) {
        for(unsigned i=0;i<4;i++) slot(index)[count+i]=pa(Scratch+i)|Pte;
    }
};
// For the 540x1206 raster. The sharp one keeps the words of the firmware's
// own 1:1 scanout, all of them read back and saved by the survey.
// Single full-panel VIG only. Never infer scaling support on a DMA SSPP.
// VIG QSEED3 v3.1. RGB bilinear, blend, 8-bit, phase increment 1/2.
// Save and restore every modified word. Never touch coefficient RAM.
struct Field {unsigned offset,value;};
constexpr Field Scale[]={
    {0x000,Half},{0x038,1u<<31},
    {0x100,0},{0x104,0},{0x108,Half},{0x110,0},{0x114,0},{0x118,Half},
    {0x120,0},{0x124,0},{0x128,Half},
    {0xa90,0},{0xa94,0},{0xa98,0},{0xa9c,0},
    {0xa10,1<<20},{0xa14,1<<20},{0xa18,1<<20},{0xa1c,1<<20},
    {0xa20,0x02040204},{0xa40,Half},{0xa44,Half},{0xa48,Full},{0xa04,0x80034001}
};
constexpr unsigned Fields=sizeof(Scale)/sizeof(*Scale);
// The same words for a source of any size on the whole panel, as Linux works them out for v3.1 (dpu_plane.c,
// _dpu_plane_setup_scaler3 and _setup_pixel_ext): bilinear, phase 0, preload 4 and 2, no repeated pixels, no coefficients.
// It has no filter tables for this scaler, and the coefficient RAM cannot be read back to prove what the firmware left there.
constexpr unsigned phaseStep(unsigned from,unsigned to) {return unsigned((uint64_t(1)<<21)*from/to);}
constexpr unsigned scaler(unsigned i,unsigned size) {
    switch(Scale[i].offset) {
    case 0x000: case 0x108: case 0x118: case 0x128: case 0xa40: case 0xa44: return size;
    case 0xa10: case 0xa18: return phaseStep(wide(size),1080);
    case 0xa14: case 0xa1c: return phaseStep(high(size),2412);
    }
    return Scale[i].value;
}
constexpr bool sameWords() {
    for(unsigned i=0;i<Fields;i++)if(scaler(i,Half)!=Scale[i].value)return false;
    return true;
}
static_assert(sameWords() && within(sizeOf(1280,2858)) && within(sizeOf(1344,3002)) && within(Largest));
// SRC_IMG_SIZE. Linux never writes it, UniXNU does on DPU 9 (ShengDpu9Backend.cpp), next to SRC_SIZE. Ours holds what the
// firmware left for its own picture, so it goes along with a larger one, and back with it. Nothing else touches it.
constexpr unsigned ImageSize=0x004;
constexpr unsigned Bgra=0x42475241, Unpack=0x03020001, Bgrx=0x236ff;
inline bool formatOK(unsigned fmt,unsigned unpack,unsigned op) {
    return (fmt==Bgrx || fmt==(Bgrx|0x100)) && unpack==Unpack && !(op&0x7fffffff);
}
inline bool pipeWord(unsigned off) {
    constexpr unsigned words[]={ImageSize,0x14,0x1c,0x24,0x28,0x30,0x34,0x38,0x44,0x48,0x138};
    for(unsigned at:words) if(off==at) return true;
    for(const auto &field:Scale) if(off==field.offset) return true;
    return false;
}
inline bool bankWord(unsigned off) {
    return off==0 || off==0x10 || off==0x30 || off==0x38 || off==0x610 || off==0x7f0;
}
inline unsigned milliHz(unsigned delta,uint64_t us) {
    return us && delta<1000 ? unsigned(delta*1000000000ull/us) : 0;
}
inline bool saneRate(unsigned rev,unsigned n) {
    // Transport liveness, never a panel mode selection. The Cape
    // handoff measured 115095 mHz. Allow phase error (<=2.5 Hz at
    // 400 ms) and modest drift around that and nominal 120 Hz.
    if(rev==Cape)return n>=110000 && n<=125000;
    return rev==Waipio && ((n>=57500 && n<=62500) || (n>=117000 && n<=123000));
}
inline unsigned elapsedFrames(unsigned before,unsigned now) {
    // Linux reads the full INTF word. Also tolerate a 16-bit rollover
    // if both high halves are zero. A backwards jump still fails bounds.
    return (before|now)<=65535 ? (now-before)&65535 : now-before;
}
inline bool passed(unsigned before,unsigned now) {
    unsigned frames=elapsedFrames(before,now);
    return frames>0 && frames<=6;
}
}
