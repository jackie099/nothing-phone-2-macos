// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a program says about its video, checked and turned into what the firmware takes: the format (avcC, hvcC, vpcC), access units
// with lengths in front of each unit into units with start codes, and which units can be decoded without the ones before them.
// All bytes come from a program. The formats: ISO 14496-15 for avcC and hvcC, the VP9 bitstream guide, H.264 7.3.2.1.
#pragma once
#include "PongVtWire.h"

namespace vtstream {
using vtwire::Bytes; using vtwire::be16; using vtwire::cc;
enum Codec : uint32_t {H264=0, Hevc=1, Vp9=2};                          // as qcom_iris_codec
constexpr uint32_t MostSets=16384;                                      // parameter sets with start codes
struct Format {
    Codec codec=H264; uint32_t width=0,height=0; bool ten=false,full=false;     // full: the whole range of values, not 16 to 235
    uint8_t length=0;                                                   // bytes in front of each unit, 0 for VP9
    uint32_t sets_bytes=0;
    uint8_t sets[MostSets];
};
class Bits {                                                            // of an H.264 unit, without its emulation bytes
public:
    explicit Bits(Bytes b) : in(b) {}
    uint32_t bit()
    {
        if (!(at&7)) {
            if (byte<in.n && zeros>=2 && in.p[byte]==3) {byte++;zeros=0;}
            if (byte>=in.n) {bad=true;return 0;}
            zeros=in.p[byte] ? 0 : zeros+1;
            now=in.p[byte++];
        }
        return now>>(7-(at++&7))&1;
    }
    uint32_t bits(unsigned n) {uint32_t v=0;while (n--) v=v<<1|bit();return v;}
    uint32_t ue()
    {
        unsigned n=0;
        while (!bad && !bit()) if (++n>31) {bad=true;return 0;}
        return bad ? 0 : (1u<<n)-1+bits(n);
    }
    bool bad=false;
private:
    Bytes in; uint32_t byte=0,at=0; unsigned zeros=0; uint8_t now=0;
};
// The parts of a sequence parameter set that decide whether this block can do it: 8 bits 4:2:0, pictures without fields.
inline bool h264_ok(Bytes nal)
{
    if (nal.n<5 || (nal.p[0]&31)!=7) return false;
    Bits b({nal.p+1,nal.n-1});
    const uint32_t profile=b.bits(8);
    b.bits(16);
    b.ue();
    if (profile!=66 && profile!=77 && profile!=100) return false;       // Baseline, Main, High
    if (profile==100) {
        if (b.ue()!=1 || b.ue() || b.ue()) return false;                // 4:2:0, 8 bits, 8 bits
        b.bit();
        if (b.bit()) for (unsigned i=0;i<8;i++) if (b.bit()) {          // scaling lists
            int last=8,next=8;
            for (unsigned k=0;k<(i<6 ? 16u : 64u) && !b.bad;k++) {
                if (next) {const uint32_t v=b.ue();next=(last+(v&1 ? int(v/2+1) : -int(v/2)))&255;}
                last=next ? next : last;
            }
        }
    }
    b.ue();
    const uint32_t order=b.ue();
    if (order==0) b.ue();
    else if (order==1) {
        b.bit();b.ue();b.ue();
        const uint32_t n=b.ue();
        if (n>255) return false;
        for (uint32_t i=0;i<n;i++) b.ue();
    } else if (order!=2) return false;
    if (b.ue()>16) return false;
    b.bit();
    b.ue();b.ue();
    return b.bit() && !b.bad;                                           // frame_mbs_only_flag
}
inline bool add_set(Format &f,const uint8_t *p,uint32_t n)
{
    static const uint8_t start[4]={0,0,0,1};
    if (!n || n>MostSets-4 || f.sets_bytes>MostSets-4-n) return false;
    memcpy(f.sets+f.sets_bytes,start,4);
    memcpy(f.sets+f.sets_bytes+4,p,n);
    f.sets_bytes+=4+n;
    return true;
}
inline bool take_sets(Format &f,Bytes &b,unsigned count,bool sps)        // `count` units, each behind its length
{
    for (unsigned i=0;i<count;i++) {
        if (b.n<2) return false;
        const uint32_t n=be16(b.p);
        if (n>b.n-2 || !add_set(f,b.p+2,n) || (sps && !h264_ok({b.p+2,n}))) return false;
        b={b.p+2+n,b.n-2-n};
    }
    return true;
}
// 0, or what VideoToolbox is told: it takes its own decoder then.
enum : int {Ok=0, BadParameter=-12902, BadSession=-12903, NoMemory=-12904, NoDecoder=-12906, BadData=-12909, Unsupported=-12910, Malfunction=-12911, Busy=-12913, NoProperty=-12900};
inline int format(Bytes fds,Format &f)
{
    vtwire::Description d;
    Bytes e;
    if (!vtwire::description(fds,d)) return BadParameter;
    f.width=d.width;f.height=d.height;f.sets_bytes=0;f.length=0;f.ten=f.full=false;
    if (vtwire::find(d.extensions,cc("colr"),e) && e.n>=11 && vtwire::be32(e.p)==cc("nclx")) f.full=e.p[10]>>7;
    if (d.codec==cc("avc1")) {
        f.codec=H264;
        if (!vtwire::find(d.extensions,cc("avcC"),e) || e.n<7) return Unsupported;
        f.length=(e.p[4]&3)+1;
        const unsigned sps=e.p[5]&31;
        Bytes rest={e.p+6,e.n-6};
        if (!sps || !take_sets(f,rest,sps,true) || !rest.n) return Unsupported;
        const unsigned pps=rest.p[0];
        rest={rest.p+1,rest.n-1};
        if (!pps || !take_sets(f,rest,pps,false)) return BadData;
    } else if (d.codec==cc("hvc1") || d.codec==cc("hev1")) {
        f.codec=Hevc;
        if (!vtwire::find(d.extensions,cc("hvcC"),e) || e.n<23) return Unsupported;
        const unsigned luma=(e.p[17]&7)+8,chroma=(e.p[18]&7)+8;
        if ((e.p[16]&3)!=1 || luma!=chroma || (luma!=8 && luma!=10)) return Unsupported;
        f.ten=luma==10;
        f.length=(e.p[21]&3)+1;
        Bytes rest={e.p+23,e.n-23};
        for (unsigned a=e.p[22];a;a--) {
            if (rest.n<3) return BadData;
            const unsigned type=rest.p[0]&63,count=be16(rest.p+1);
            rest={rest.p+3,rest.n-3};
            // Its other arrays are messages to the player (SEI), which may be large.
            if (type>=32 && type<=34) {if (!take_sets(f,rest,count,false)) return BadData;continue;}
            for (unsigned i=0;i<count;i++) {
                if (rest.n<2 || be16(rest.p)>rest.n-2) return BadData;
                const uint32_t n=2+be16(rest.p);
                rest={rest.p+n,rest.n-n};
            }
        }
        if (!f.sets_bytes && d.codec==cc("hvc1")) return BadData;
    } else if (d.codec==cc("vp09")) {
        f.codec=Vp9;
        if (!vtwire::find(d.extensions,cc("vpcC"),e) || e.n<12 || e.p[0]!=1) return Unsupported;
        const unsigned profile=e.p[4],depth=e.p[6]>>4,sampling=e.p[6]>>1&7;
        if (sampling>1 || !((profile==0 && depth==8) || (profile==2 && depth==10))) return Unsupported;
        f.ten=depth==10;
        f.full=e.p[6]&1;
    } else return NoDecoder;
    return Ok;
}

// ---- Access units ----
struct Unit {uint32_t bytes=0; bool sync=false,hidden=false;};           // hidden: no picture will come of it (VP9)
inline bool vp9_frame(Bytes b,bool &key,bool &shown)
{
    if (!b.n || b.p[0]>>6!=2) return false;
    const unsigned profile=(b.p[0]>>5&1)|(b.p[0]>>4&1)<<1,at=profile==3 ? 2 : 3;        // bit of show_existing_frame
    if (b.p[0]>>at&1) {key=false;shown=true;return true;}
    if (at<2) return false;
    key=!(b.p[0]>>(at-1)&1);
    shown=b.p[0]>>(at-2)&1;
    return true;
}
inline bool vp9_unit(Bytes b,Unit &u)                                    // one frame, or several with an index at the end
{
    bool key=false,shown=false,any=false,first=true;
    if (!b.n) return false;
    const uint8_t last=b.p[b.n-1];
    const uint32_t count=(last&7)+1,width=(last>>3&3)+1,index=2+count*width;
    u={b.n,false,false};
    if (last>>5!=6 || b.n<index || b.p[b.n-index]!=last) {
        if (!vp9_frame(b,key,shown)) return false;
        u.sync=key;u.hidden=!shown;
        return true;
    }
    Bytes rest={b.p,b.n-index};
    for (uint32_t i=0;i<count;i++) {
        uint32_t n=0;
        for (uint32_t k=0;k<width;k++) n|=uint32_t(b.p[b.n-index+1+i*width+k])<<(8*k);
        if (n>rest.n) return false;
        if (n) {
            if (!vp9_frame({rest.p,n},key,shown)) return false;
            if (first) u.sync=key;
            first=false;
            any|=shown;
        }
        rest={rest.p+n,rest.n-n};
    }
    u.hidden=!any;
    return !first;
}
// The most that `annexb` writes. 0: too much.
inline uint32_t annexb_room(const Format &f,uint32_t bytes)
{
    // A unit of its own takes at least f.length+1 bytes and grows by 4-f.length.
    const uint64_t n=f.length && f.length<4 ? uint64_t(bytes)+uint64_t(bytes/(f.length+1)+1)*(4-f.length) : bytes;
    return n<=0x7fffffff ? uint32_t(n) : 0;
}
// The program's access unit as the firmware wants it. False: its lengths are wrong.
inline bool unit(const Format &f,Bytes b,uint8_t *to,uint32_t room,Unit &u)
{
    u={};
    if (f.codec==Vp9) {
        if (b.n>room || !vp9_unit(b,u)) return false;
        memcpy(to,b.p,b.n);
        return true;
    }
    bool seen=false;
    if (!f.length) return false;                                         // no format yet
    while (b.n) {
        uint32_t n=0;
        if (b.n<=f.length) return false;
        for (unsigned i=0;i<f.length;i++) n=n<<8|b.p[i];
        b={b.p+f.length,b.n-f.length};
        if (n>b.n || u.bytes>room || room-u.bytes<4 || n>room-u.bytes-4) return false;
        if (n) {
            const unsigned type=f.codec==Hevc ? b.p[0]>>1&63 : b.p[0]&31;
            const bool slice=f.codec==Hevc ? type<32 : type>=1 && type<=5;
            if (slice && !seen) {seen=true;u.sync=f.codec==Hevc ? type>=16 && type<=23 : type==5;}
            vtwire::put32(to+u.bytes,1);
            memcpy(to+u.bytes+4,b.p,n);
            u.bytes+=4+n;
        }
        b={b.p+n,b.n-n};
    }
    return seen;
}
}  // namespace vtstream
