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
// it: 2412*4352 = 2563 pages. 12 MiB a slot also hold the longest row, 5120.
constexpr unsigned Slots=8, SlotTables=6, SlotBytes=SlotTables*Block;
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
// UBWC 4.0, 32-bit pixels: a byte of flags for each tile of 16x4 pixels, then the tiles in rows of 4 lines.
// Linux dpu_hw_sspp.c: tiles in plane 0, flags in plane 2, channels always in the order of RGBA.
struct Packed {
    unsigned bytes,pixels,pitch,flags; // all of it, where the tiles start, bytes in a line of pixels and in a row of flags
    bool ok() const {
        const unsigned w=1080/PongMode::zoom(), h=2412/PongMode::zoom();
        return pitch>=(w+15)/16*64 && pitch<=5120 && !(pitch&255) && flags>=(w+15)/16 && flags<=1024 && !(flags&63) &&
            pixels<=SlotBytes && !(pixels&(Page-1)) && pixels>=flags*((h+3)/4) &&
            bytes<=SlotBytes-4*Page && bytes>=pixels+pitch*((h+3)/4*4);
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
static inline unsigned surfaceRows() {return 2412/PongMode::zoom();}
static inline bool allowedSurface(uint64_t pitch,uint64_t bytes,uint64_t allocation) {
    const bool sharp=PongMode::zoom()==1;
    return pitch>=(sharp?4320:2160) && pitch<=(sharp?5120:3072) && !(pitch&3) && pitch*surfaceRows()<=allocation &&
           allocation<=bytes && bytes<=SlotBytes-4*Page;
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
constexpr unsigned Bgra=0x42475241, Unpack=0x03020001, Bgrx=0x236ff;
inline bool formatOK(unsigned fmt,unsigned unpack,unsigned op) {
    return (fmt==Bgrx || fmt==(Bgrx|0x100)) && unpack==Unpack && !(op&0x7fffffff);
}
inline bool pipeWord(unsigned off) {
    constexpr unsigned words[]={0x14,0x1c,0x24,0x28,0x30,0x34,0x38,0x44,0x48,0x138};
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
